/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include "jit.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <limits>

#include "kpp/ffi/abi.hpp"
#include "kpp/interpreter.hpp"

#if !defined(KPP_NO_JIT) && (defined(KPP_ABI_X86_64) || defined(KPP_ABI_AARCH64))
#    define KPP_JIT 1
#    if defined(KPP_ABI_X86_64)
#        include "x86_64.hpp"
#    else
#        include "arm64.hpp"
#    endif
#    include <sys/mman.h>
#    include <unistd.h>
#    if defined(__APPLE__)
#        include <libkern/OSCacheControl.h>
#    endif
#endif

namespace kpp::jit
{

#if KPP_JIT

using namespace bytecode;
using obj::array_object;
using obj::function_object;
using obj::struct_object;

/**** where everything is ****/

#    if defined(__GNUC__)
/** it works with the classes that we have, and it's checked when the program starts */
#        pragma GCC diagnostic ignored "-Winvalid-offsetof"
#    endif

struct layout
{
    using frame = interpreter::frame;
    using machine = interpreter::state;
    using slots = symbol_map<object_ref>;
    using slot = std::pair<symbol, object_ref>;

    static constexpr int value_size = sizeof(object_ref);
    static constexpr int kind = offsetof(object_ref, m_kind);
    static constexpr int refs = offsetof(object_base, m_refs);
    static constexpr int object_type = offsetof(object, m_type);
    static constexpr int object_slots = offsetof(object, slots);
    static constexpr int slot_items = offsetof(slots, m_items);
    static constexpr int struct_layout = offsetof(struct_object, layout);
    static constexpr int array_values = offsetof(array_object, values);
    static constexpr int cell_value = offsetof(cell, value);
    static constexpr int function = offsetof(function_object, fn);
    static constexpr int frame_size = sizeof(frame);
    static constexpr int last_frame =
        offsetof(machine, frames) + offsetof(interpreter::frame_stack, last);
    static constexpr int frame_limit =
        offsetof(machine, frames) + offsetof(interpreter::frame_stack, limit);
    static constexpr int returned = offsetof(machine, returned);
    static_assert(offsetof(object_ref, m_data) == 0 && value_size == 16);
    static_assert(offsetof(frame, entry) == offsetof(frame, result) + 2);

    static void destroy(object_base *o)
    {
        o->destroy();
    }
    /** the field of a struct, and its position for the next time */
    static object_ref *find_slot(object *o, std::string const *name, std::int32_t *position)
    {
        for (auto &item : o->slots->m_items)
            if (&item.first.str() == name)
            {
                *position =
                    static_cast<std::int32_t>(reinterpret_cast<char *>(&item) -
                                              reinterpret_cast<char *>(o->slots->m_items.data()));
                return &item.second;
            }
        return nullptr;
    }
    static std::uint64_t is_true(object_ref const *v)
    {
        return obj::is_true(*v);
    }
    /** the standard libraries that we know start vectors and pointers with the address */
    static bool is_right()
    {
        auto first_word = [](auto const &v)
        {
            void const *p;
            std::memcpy(&p, &v, sizeof p);
            return p;
        };
        auto second_word = [](auto const &v)
        {
            void const *p[2];
            std::memcpy(p, &v, sizeof p);
            return p[1];
        };
        args_t const list(3);
        auto const shared = std::make_shared<int>(1);
        auto const unique = std::make_unique<int>(1);
        std::vector<instruction> const body(2);
        return first_word(list) == list.data() && second_word(list) == list.data() + 3 &&
               first_word(shared) == shared.get() && first_word(unique) == unique.get() &&
               first_word(body) == body.data() && sizeof(slot) == 24 &&
               sizeof(std::atomic<std::uint64_t>) == 8;
    }
};
using at = layout;

/**** memory ****/

struct memory
{
    void *address = nullptr;
    std::size_t size = 0;
};

/** it can't be changed after this */
static memory make_executable(std::vector<std::uint8_t> const &bytes)
{
    auto const page = static_cast<std::size_t>(sysconf(_SC_PAGESIZE));
    auto const size = (bytes.size() + page - 1) / page * page;
    auto *p = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED)
        return {};
    std::memcpy(p, bytes.data(), bytes.size());
    if (mprotect(p, size, PROT_READ | PROT_EXEC) != 0)
    {
        munmap(p, size);
        return {};
    }
#    if defined(__APPLE__)
    sys_icache_invalidate(p, bytes.size());
#    else
    __builtin___clear_cache(static_cast<char *>(p), static_cast<char *>(p) + bytes.size());
#    endif
    return {p, size};
}

/** what all the machine code uses. It's created once, and never freed */
struct common
{
    int (*enter)(void *target, void *state, object_ref *registers) = nullptr;
    char *leave = nullptr;
    char *destroy = nullptr;
    char *find_slot = nullptr;
    char *is_true = nullptr;
    bool always = false;
};

/** the same as shared().enter, without waiting for its creation */
static decltype(common::enter) s_enter = nullptr;

static common const &shared()
{
    static common const all = []() -> common
    {
        common c;
        char const *option = std::getenv("KPP_JIT");
        if ((option && std::strcmp(option, "0") == 0) || !layout::is_right())
            return c;
        assembler a;
        a.enter();
        auto const leave = a.bytes.size();
        a.leave();
        auto const destroy = a.bytes.size();
        a.helper(reinterpret_cast<void const *>(&layout::destroy));
        auto const find_slot = a.bytes.size();
        a.helper(reinterpret_cast<void const *>(&layout::find_slot));
        auto const is_true = a.bytes.size();
        a.helper(reinterpret_cast<void const *>(&layout::is_true));
        a.finish();
        /** some systems don't allow it, and then there's only the virtual machine */
        auto const code = make_executable(a.bytes);
        if (!code.address)
            return c;
        auto *const p = static_cast<char *>(code.address);
        c.enter = reinterpret_cast<decltype(c.enter)>(p);
        c.leave = p + leave;
        c.destroy = p + destroy;
        c.find_slot = p + find_slot;
        c.is_true = p + is_true;
        s_enter = c.enter;
        c.always = option && std::strcmp(option, "1") == 0;
        return c;
    }();
    return all;
}

/**** types ****/

/** the kinds that a value can have, one bit for each */
using kinds = std::uint32_t;

static constexpr kinds bit(object_kind k)
{
    return 1u << static_cast<unsigned>(k);
}
static constexpr kinds k_none = bit(object_kind::none), k_null = bit(object_kind::null),
                       k_bool = bit(object_kind::boolean), k_int = bit(object_kind::int_),
                       k_long = bit(object_kind::long_), k_double = bit(object_kind::double_),
                       k_numbers = k_int | k_long | k_double,
                       k_simple = k_none | k_null | k_bool | k_numbers,
                       k_any = (bit(object_kind::cell) << 1) - 1, k_objects = k_any & ~k_simple;
static constexpr int first_object = static_cast<int>(object_kind::string);

static bool is_single(kinds k)
{
    return std::has_single_bit(k);
}
/** the number of the only kind */
static int kind_of(kinds k)
{
    return std::countr_zero(k);
}

/** the types that an operator has already received */
struct feedback
{
    kinds b = 0, c = 0;
    /** an int became a long, or it was something like a division by zero */
    bool overflow = false;
};

struct start_types
{
    std::vector<kinds> values;
    unsigned changes = 0;
};

struct unit
{
    explicit unit(code const &c)
        : loops(c.body.size()),
          counters(c.body.size()),
          seen(c.body.size()),
          positions(c.body.size(), std::numeric_limits<std::int32_t>::max()),
          starts(c.body.size())
    {
    }
    ~unit()
    {
        for (auto const &m : pieces)
            munmap(m.address, m.size);
    }

    std::vector<void *> loops;
    std::vector<std::uint32_t> counters;
    std::vector<feedback> seen;
    /** where a field was found in the last time */
    std::vector<std::int32_t> positions;
    std::vector<start_types> starts;
    /** never freed while the code exists, since a frame may return to an old version */
    std::vector<memory> pieces;
    unsigned compilations = 0;
    /** it has changed too much, so it only uses types that are certain */
    bool careful = false;

    /** the registers used after each instruction or by it, one bit for each */
    std::vector<std::uint64_t> live;
    std::size_t live_words = 0;
};

/** a program changes its types a few times in the beginning. More than this is a waste */
static constexpr unsigned careful_after = 20, max_compilations = 40;
static constexpr std::size_t max_registers = 200, max_types = 400'000;

/**** the compiler ****/

struct compiler
{
    code const &c;
    unit &u;
    /** where it starts, and the end of the loop. A function has everything */
    std::uint32_t const first;
    std::uint32_t last;
    bool const is_function;

    std::size_t const count = c.registers;
    assembler a{};
    std::vector<kinds> types;
    std::vector<bool> reached;

    compiler(code const &c_, unit &u_, std::uint32_t first_, bool is_function_)
        : c{c_},
          u{u_},
          first{first_},
          last{static_cast<std::uint32_t>(c_.body.size())},
          is_function{is_function_}
    {
    }

    instruction const &body(std::uint32_t pc) const
    {
        return c.body[pc];
    }
    static bool is_constant(std::uint16_t i)
    {
        return i & constant_bit;
    }
    object_ref const &constant(std::uint16_t i) const
    {
        return c.constants[i & ~constant_bit];
    }

    /**** control flow ****/

    static bool is_compare_jump(op o)
    {
        return o >= op::jump_equals && o <= op::jump_less_equal;
    }
    /** another place where it can go. Otherwise -1 */
    std::int64_t target(std::uint32_t pc) const
    {
        auto const &in = body(pc);
        switch (in.code)
        {
        case op::jump:
        case op::jump_if:
        case op::jump_unless:
        case op::jump_if_some:
        case op::range_next:
        case op::iter_next:
            return in.wide;
        default:
            return is_compare_jump(in.code) ? std::int64_t{body(pc + 1).wide} : -1;
        }
    }
    /** the instruction after this one. Otherwise -1 */
    std::int64_t next(std::uint32_t pc) const
    {
        switch (body(pc).code)
        {
        case op::jump:
        case op::ret:
        case op::block_ret:
        case op::leave:
        case op::throw_:
            return -1;
        case op::range_next:
        case op::iter_next:
        case op::call_member:
            return pc + 2;
        default:
            return is_compare_jump(body(pc).code) ? pc + 2 : pc + 1;
        }
    }
    bool is_inside(std::int64_t pc) const
    {
        return pc >= first && pc < last;
    }

    /**** the registers that are still needed ****/

    bool is_live(std::uint32_t pc, std::size_t r) const
    {
        return u.live[pc * u.live_words + r / 64] >> (r % 64) & 1;
    }

    /** a register in a field of the instruction that may be another thing */
    template <typename F>
    void each_mentioned(std::uint32_t pc, F const &f) const
    {
        auto use = [&](std::size_t r)
        {
            if (r < count)
                f(r);
        };
        auto const &in = body(pc);
        for (std::size_t r = in.b; r <= std::size_t{in.b} + in.c && r < count; ++r)
            use(r);
        for (std::size_t i = 0; i < 3; ++i)
            use(in.a + i);
        use(in.c);
        if (pc + 1 < c.body.size() && body(pc + 1).code == op::ext)
        {
            use(body(pc + 1).a);
            use(body(pc + 1).b);
        }
    }
    template <typename F>
    static void each_captured(code const &child, F const &f)
    {
        for (auto const &i : child.captures)
            if (i.from_register)
                f(i.index);
        for (auto const &[_, type] : child.types)
            each_captured(*type, f);
    }

    /** calls `use` and `set` for what the instruction reads, and what it always writes */
    template <typename U, typename S>
    void describe(std::uint32_t pc, U const &use_register, S const &set) const
    {
        auto use = [&](std::uint16_t i)
        {
            if (!is_constant(i))
                use_register(i);
        };
        auto const &in = body(pc);
        switch (in.code)
        {
        case op::ext:
        case op::jump:
            break;
        case op::move:
        case op::get_cell:
        case op::logical_not:
        case op::negate:
        case op::bit_not:
        case op::to_text:
        case op::get_member:
        case op::get_static:
            use(in.b);
            set(in.a);
            break;
        case op::load_const:
        case op::load_string:
        case op::get_capture:
        case op::get_global:
        case op::find_global:
        case op::map:
            set(in.a);
            break;
        case op::clear:
            for (std::size_t i = 0; i < in.b; ++i)
                set(in.a + i);
            break;
        case op::set_capture:
        case op::set_global:
        case op::set_inner:
        case op::define_global:
        case op::ret:
            use(in.b);
            break;
        case op::jump_if:
        case op::jump_unless:
        case op::jump_if_some:
            use(in.a);
            break;
        case op::add:
        case op::sub:
        case op::mul:
        case op::div:
        case op::mod:
        case op::bit_and:
        case op::bit_or:
        case op::bit_xor:
        case op::shift_left:
        case op::shift_right:
        case op::equals:
        case op::not_equals:
        case op::greater:
        case op::less:
        case op::greater_equal:
        case op::less_equal:
        case op::range:
        case op::get_index:
            use(in.b);
            use(in.c);
            set(in.a);
            break;
        case op::array_push:
        case op::set_member:
            use(in.a);
            use(in.b);
            break;
        case op::range_next:
            for (std::size_t i = 0; i < 3; ++i)
                use_register(in.a + i);
            break;
        case op::call:
        case op::call_member:
            for (std::size_t i = 0; i <= in.c; ++i)
                use_register(in.b + i);
            if (in.a != no_register)
                set(in.a);
            break;
        case op::closure:
            each_captured(*c.children[in.wide], use_register);
            set(in.a);
            break;
        default:
            if (is_compare_jump(in.code))
            {
                use(in.b);
                use(in.c);
            }
            else
                each_mentioned(pc, use_register);
        }
    }

    void find_live()
    {
        if (!u.live.empty())
            return;
        auto const words = u.live_words = count / 64 + 1;
        auto const size = c.body.size();
        u.live.assign((size + 1) * words, 0);
        std::vector<std::uint64_t> now(words);
        auto add = [&](std::int64_t pc)
        {
            if (pc >= 0)
                for (std::size_t w = 0; w < words; ++w)
                    now[w] |= u.live[static_cast<std::size_t>(pc) * words + w];
        };
        for (bool changed = true; changed;)
        {
            changed = false;
            for (auto pc = static_cast<std::uint32_t>(size); pc-- > 0;)
            {
                std::fill(now.begin(), now.end(), 0);
                add(next(pc));
                add(target(pc));
                describe(
                    pc,
                    [](std::size_t)
                    {
                    },
                    [&](std::size_t r)
                    {
                        now[r / 64] &= ~(std::uint64_t{1} << (r % 64));
                    });
                /** errors, and blocks with a `break`, can go to these places from anywhere */
                for (auto const &h : c.handlers)
                    if (pc >= h.start && pc < h.end)
                        add(h.target);
                for (auto const &l : c.loops)
                    if (pc >= l.start && pc < l.end)
                    {
                        add(l.break_target);
                        add(l.continue_target);
                    }
                describe(
                    pc,
                    [&](std::size_t r)
                    {
                        now[r / 64] |= std::uint64_t{1} << (r % 64);
                    },
                    [](std::size_t)
                    {
                    });
                auto *const old = &u.live[pc * words];
                if (!std::equal(now.begin(), now.end(), old))
                {
                    std::copy(now.begin(), now.end(), old);
                    changed = true;
                }
            }
        }
    }

    /**** the types of each register ****/

    using row_t = std::vector<kinds>;

    kinds *row(std::uint32_t pc)
    {
        return &types[pc * count];
    }
    kinds operand(row_t const &r, std::uint16_t i) const
    {
        return is_constant(i) ? bit(constant(i).kind()) : r[i];
    }

    /** how an operator is done */
    struct plan
    {
        enum
        {
            ints,
            longs,
            doubles,
            /** whatever they are, looking at them in that moment */
            dynamic
        } type = dynamic;
        kinds b = 0, c = 0;
        /** the result of two ints may be a long */
        bool grows = false;
    };

    /** the type that an operand should have, 0 if it can be more than one */
    kinds expect(kinds possible, kinds seen, kinds other) const
    {
        if (is_single(possible))
            return possible & k_numbers;
        if (u.careful)
            return 0;
        if (seen)
            return is_single(seen) ? seen & possible & k_numbers : 0;
        if (is_single(other) && other & possible & k_numbers)
            return other;
        return possible & k_int ? k_int : 0;
    }

    plan plan_for(std::uint32_t pc, row_t const &r) const
    {
        auto const &in = body(pc);
        auto const &seen = u.seen[pc];
        auto const b = operand(r, in.b), k = operand(r, in.c);
        plan p;
        p.b = expect(b, seen.b, k);
        p.c = expect(k, seen.c, b);
        if (!p.b || !p.c)
            return {};
        p.type = (p.b | p.c) & k_double ? plan::doubles
                 : (p.b | p.c) & k_long ? plan::longs
                                        : plan::ints;
        switch (in.code)
        {
        case op::add:
        case op::sub:
        case op::mul:
            p.grows = p.type == plan::ints && (seen.overflow || u.careful);
            break;
        case op::div:
            if (p.type == plan::doubles)
                break;
            [[fallthrough]];
        case op::mod:
            if (p.type == plan::doubles || seen.overflow || u.careful)
                return {};
            break;
        case op::shift_left:
        case op::shift_right:
        {
            bool const known = is_constant(in.c) && constant(in.c).is(object_kind::int_) &&
                               constant(in.c).as_int() >= 0 && constant(in.c).as_int() < 64;
            if (p.type == plan::doubles || !known)
                return {};
            p.grows = in.code == op::shift_left && p.type == plan::ints;
            break;
        }
        case op::bit_and:
        case op::bit_or:
        case op::bit_xor:
            if (p.type == plan::doubles)
                return {};
            break;
        default:
            break;
        }
        return p;
    }
    static kinds result_of(plan const &p)
    {
        return p.type == plan::ints      ? (p.grows ? k_int | k_long : k_int)
               : p.type == plan::longs   ? k_long
               : p.type == plan::doubles ? k_double
                                         : k_any;
    }

    /** changes `r` to what it is after the instruction. False when it isn't supported, so it's the
     *  end for the machine code */
    bool apply(std::uint32_t pc, row_t &r) const
    {
        auto const &in = body(pc);
        auto free_if = [&](int flag, std::uint16_t i)
        {
            if (in.flags & flag && !is_constant(i) && i < count)
                r[i] = k_simple;
        };
        auto free_operands = [&]
        {
            free_if(temporary_a, in.a);
            free_if(temporary_b, in.b);
            free_if(temporary_c, in.c);
        };
        /** the types of the operands are checked, so now they're known */
        auto check = [&](plan const &p)
        {
            if (p.type == plan::dynamic)
                return;
            if (!is_constant(in.b))
                r[in.b] = p.b;
            if (!is_constant(in.c))
                r[in.c] = p.c;
        };
        switch (in.code)
        {
        case op::ext:
        case op::jump:
        case op::jump_if_some:
        case op::define_global:
        case op::set_global:
        case op::set_inner:
        case op::set_capture:
            return true;
        case op::move:
        {
            auto const k = operand(r, in.b);
            free_if(temporary_b, in.b);
            r[in.a] = k;
            return true;
        }
        case op::load_const:
            r[in.a] = bit(c.constants[in.wide].kind());
            return true;
        case op::load_string:
        case op::map:
            r[in.a] = k_objects;
            return true;
        case op::clear:
            std::fill_n(&r[in.a], in.b, k_none);
            return true;
        case op::set_cell:
        case op::box:
            r[in.a] = k_any;
            return true;
        case op::get_cell:
        case op::get_capture:
        case op::get_global:
        case op::find_global:
            r[in.a] = k_any;
            return true;
        case op::jump_if:
        case op::jump_unless:
            free_if(temporary_a, in.a);
            return true;
        case op::equals:
        case op::not_equals:
        case op::greater:
        case op::less:
        case op::greater_equal:
        case op::less_equal:
            check(plan_for(pc, r));
            free_operands();
            r[in.a] = k_bool;
            return true;
        case op::add:
        case op::sub:
        case op::mul:
        case op::div:
        case op::mod:
        case op::bit_and:
        case op::bit_or:
        case op::bit_xor:
        case op::shift_left:
        case op::shift_right:
        {
            auto const p = plan_for(pc, r);
            check(p);
            free_operands();
            r[in.a] = result_of(p);
            return true;
        }
        case op::logical_not:
            free_operands();
            r[in.a] = k_bool;
            return true;
        case op::to_text:
        case op::range:
            free_operands();
            r[in.a] = k_objects;
            return true;
        case op::negate:
        case op::bit_not:
        case op::get_member:
        case op::get_static:
        case op::get_index:
            free_operands();
            r[in.a] = k_any;
            return true;
        case op::set_member:
        case op::set_static:
        case op::array_push:
            free_if(temporary_a, in.a);
            free_if(temporary_b, in.b);
            return true;
        case op::set_index:
        case op::map_set:
            free_operands();
            return true;
        case op::array:
            std::fill_n(&r[in.b], in.c, k_simple);
            r[in.a] = k_objects;
            return true;
        case op::call:
        case op::call_member:
            /** the function that is called also uses what comes after */
            std::fill(r.begin() + in.b, r.end(), k_simple);
            if (in.a != no_register)
                r[in.a] = k_any;
            return true;
        case op::range_begin:
            free_if(temporary_b, in.b);
            free_if(temporary_c, in.c);
            std::fill_n(&r[in.a], 3, k_long);
            return true;
        case op::iter_begin:
            free_if(temporary_b, in.b);
            r[in.a] = k_any;
            return true;
        case op::range_next:
        {
            if (r[in.a] != k_long || r[in.a + 1] != k_long || r[in.a + 2] != k_long)
                return false;
            auto const &to = body(pc + 1);
            auto const k = u.seen[pc].overflow || u.careful ? k_int | k_long : k_int;
            r[to.a] = k;
            if (to.b != no_register)
                r[to.b] = k;
            return true;
        }
        case op::iter_next:
        {
            auto const &to = body(pc + 1);
            r[to.a] = k_any;
            if (to.b != no_register)
                r[to.b] = k_any;
            return true;
        }
        case op::closure:
            each_captured(*c.children[in.wide],
                          [&](std::size_t i)
                          {
                              r[i] = k_any;
                          });
            r[in.a] = k_any;
            return true;
        default:
            return is_compare_jump(in.code) && (check(plan_for(pc, r)), free_operands(), true);
        }
    }

    /** the last instruction that goes back to the beginning */
    bool find_end()
    {
        if (is_function)
            return true;
        last = 0;
        for (auto pc = first; pc < c.body.size(); ++pc)
            if (body(pc).code != op::ext && target(pc) == first)
                last = pc + (is_compare_jump(body(pc).code) ? 2 : 1);
        return last > first;
    }

    void find_types(row_t const &start)
    {
        types.assign(c.body.size() * count, 0);
        reached.assign(c.body.size(), false);
        std::vector<std::uint32_t> pending;
        auto join = [&](std::int64_t pc, row_t const &r)
        {
            if (!is_inside(pc))
                return;
            auto const i = static_cast<std::uint32_t>(pc);
            auto *const to = row(i);
            bool changed = !reached[i];
            reached[i] = true;
            for (std::size_t n = 0; n < count; ++n)
                if (r[n] & ~to[n])
                {
                    to[n] |= r[n];
                    changed = true;
                }
            if (changed)
                pending.push_back(i);
        };
        join(first, start);
        while (!pending.empty())
        {
            auto const pc = pending.back();
            pending.pop_back();
            row_t r(row(pc), row(pc) + count);
            auto const before = r;
            if (!apply(pc, r))
                continue;
            auto const code = body(pc).code;
            if (code == op::jump_if_some)
            {
                /** each way knows if there is something */
                auto const a_ = body(pc).a;
                if (r[a_] & ~k_none)
                {
                    r[a_] &= ~k_none;
                    join(target(pc), r);
                }
                if (before[a_] & k_none)
                {
                    r[a_] = k_none;
                    join(next(pc), r);
                }
                continue;
            }
            join(next(pc), r);
            join(target(pc), code == op::range_next || code == op::iter_next ? before : r);
        }
    }

    /**** registers of the processor ****/

    struct place
    {
        enum
        {
            memory,
            /** an int, long or boolean */
            general,
            real
        } type = memory;
        std::size_t index = 0;
    };
    /** variables that are always in the same register */
    std::vector<place> pinned;
    /** if something changes them. Otherwise the memory has the same value */
    std::vector<bool> modified;
    /** temporary values that aren't in the memory yet */
    std::vector<place> pending;
    row_t now;

    bool uses_step(std::uint32_t pc) const
    {
        switch (body(pc).code)
        {
        case op::load_string:
        case op::call:
        case op::call_member:
        case op::closure:
        case op::array:
        case op::array_push:
        case op::iter_next:
        case op::to_text:
        case op::get_static:
            return true;
        default:
            return false;
        }
    }

    void choose_pinned()
    {
        pinned.assign(count, {});
        modified.assign(count, false);
        std::vector<double> weight(c.body.size(), 1);
        for (auto pc = first; pc < last; ++pc)
            if (auto const t = target(pc); reached[pc] && is_inside(t) && t <= pc)
                for (auto i = static_cast<std::uint32_t>(t); i <= pc; ++i)
                    weight[i] *= 8;
        std::vector<double> score(count);
        std::vector<kinds> used(count);
        std::vector<bool> wrong(count);
        double calls = 0;
        for (auto pc = first; pc < last; ++pc)
        {
            if (!reached[pc])
                continue;
            if (uses_step(pc))
                calls += weight[pc];
            auto const *r = row(pc);
            for (std::size_t i = 0; i < count; ++i)
            {
                used[i] |= r[i] != k_simple ? r[i] : 0;
                if (r[i] & k_objects || (is_live(pc, i) && !is_single(r[i])))
                    wrong[i] = true;
            }
            auto touch = [&](std::size_t i)
            {
                score[i] += weight[pc];
            };
            auto change = [&](std::size_t i)
            {
                score[i] += weight[pc];
                modified[i] = true;
            };
            describe(pc, touch, change);
            row_t after(r, r + count);
            if (apply(pc, after))
                for (std::size_t i = 0; i < count; ++i)
                {
                    used[i] |= after[i] != k_simple ? after[i] : 0;
                    wrong[i] = wrong[i] || after[i] & k_objects;
                }
            if (body(pc).code == op::range_next)
            {
                change(body(pc).a);
                change(body(pc + 1).a);
                if (body(pc + 1).b != no_register)
                    change(body(pc + 1).b);
            }
        }
        std::vector<std::size_t> order;
        for (std::size_t i = 0; i < count; ++i)
            if (!wrong[i] && score[i] - calls * 2 > 1 && score[i] > 1)
                order.push_back(i);
        std::stable_sort(order.begin(),
                         order.end(),
                         [&](auto x, auto y)
                         {
                             return score[x] > score[y];
                         });
        std::size_t general = 0, real = 0;
        for (auto i : order)
        {
            auto const k = used[i] & ~(k_none | k_null);
            if (k && !(k & ~(k_bool | k_int | k_long)) && general < std::size(pins))
                pinned[i] = {place::general, general++};
            else if (k == k_double && real < std::size(fpins))
                pinned[i] = {place::real, real++};
        }
    }

    static int offset(std::size_t r)
    {
        return static_cast<int>(r) * at::value_size;
    }

    void write_value(reg base, int off, int kind, place p, bool is_pin)
    {
        if (p.type == place::real)
            a.fstore(base, off, is_pin ? fpins[p.index] : fpool[p.index]);
        else if (kind == static_cast<int>(object_kind::int_))
            a.store32(base, off, is_pin ? pins[p.index] : pool[p.index]);
        else
            a.store64(base, off, is_pin ? pins[p.index] : pool[p.index]);
        a.store8(base, off + at::kind, kind);
    }
    /** writes the pinned variables in the memory, with the types of `r` */
    void write_pinned(row_t const &r)
    {
        for (std::size_t i = 0; i < count; ++i)
        {
            if (pinned[i].type == place::memory || !modified[i] || !is_single(r[i]))
                continue;
            if (r[i] & (k_none | k_null))
                a.store8(values, offset(i) + at::kind, kind_of(r[i]));
            else
                write_value(values, offset(i), kind_of(r[i]), pinned[i], true);
        }
    }
    void load_to(place p, std::size_t i, kinds k)
    {
        if (p.type == place::real)
            a.fload(fpins[p.index], values, offset(i));
        else
            load_payload(pins[p.index], i, k);
    }
    void load_payload(reg to, std::size_t i, kinds k)
    {
        if (k == k_int)
            a.load32(to, values, offset(i));
        else if (k == k_bool)
            a.load8(to, values, offset(i));
        else
            a.load64(to, values, offset(i));
    }
    void read_pinned(kinds const *r)
    {
        for (std::size_t i = 0; i < count; ++i)
            if (pinned[i].type != place::memory && is_single(r[i]) && !(r[i] & (k_none | k_null)))
                load_to(pinned[i], i, r[i]);
    }

    /** writes a temporary value in the memory */
    void spill(std::size_t i)
    {
        if (pending[i].type == place::memory)
            return;
        write_value(values, offset(i), kind_of(now[i]), pending[i], false);
        pending[i] = {};
    }
    void spill_all()
    {
        for (std::size_t i = 0; i < count; ++i)
            spill(i);
    }
    /** the same, but only what these places need */
    void end_block(std::int64_t x, std::int64_t y = -1)
    {
        for (std::size_t i = 0; i < count; ++i)
        {
            if (pending[i].type == place::memory)
                continue;
            bool const live = (x >= 0 && is_live(static_cast<std::uint32_t>(x), i)) ||
                              (y >= 0 && is_live(static_cast<std::uint32_t>(y), i));
            if (live)
                spill(i);
            pending[i] = {};
        }
    }
    std::size_t free_place(bool real)
    {
        auto const size = real ? std::size(fpool) : std::size(pool);
        auto const type = real ? place::real : place::general;
        std::vector<std::size_t> owner(size, count);
        for (std::size_t i = 0; i < count; ++i)
            if (pending[i].type == type)
                owner[pending[i].index] = i;
        for (std::size_t i = 0; i < size; ++i)
            if (owner[i] == count)
                return i;
        auto const chosen = m_oldest++ % size;
        spill(owner[chosen]);
        return chosen;
    }
    std::size_t m_oldest = 0;

    /**** ways out ****/

    struct way_out
    {
        label from;
        status why;
        std::uint32_t pc;
        row_t types;
        std::vector<place> pending;
        /** where it continues after `step`, if it does */
        bool resumes = false;
        label resume{};
    };
    std::vector<way_out> ways_out;
    std::vector<label> labels;
    /** of the instruction being compiled: its types, and where its operands are */
    row_t m_types;
    std::vector<place> m_pending;
    label m_unexpected{};
    std::uint32_t m_pc = 0;

    label leave_at(std::uint32_t pc, row_t const &r, status why = status::leave)
    {
        ways_out.push_back({a.new_label(), why, pc, r, std::vector<place>(count)});
        return ways_out.back().from;
    }
    /** the operands have other types. Nothing was changed yet */
    label unexpected()
    {
        if (m_unexpected.id < 0)
        {
            ways_out.push_back({a.new_label(), status::unexpected, m_pc, m_types, m_pending});
            m_unexpected = ways_out.back().from;
        }
        return m_unexpected;
    }
    /** the virtual machine runs this instruction, and comes back to the next one. Everything must
     *  be in the memory, except the pinned variables */
    label step()
    {
        if (m_step.id < 0)
        {
            ways_out.push_back(
                {a.new_label(), status::step, m_pc, m_types, std::vector<place>(count)});
            ways_out.back().resumes = true;
            m_step = ways_out.back().from;
        }
        return m_step;
    }
    label m_step{};

    void write_way_out(way_out const &w)
    {
        a.bind(w.from);
        pending = w.pending;
        now = w.types;
        spill_all();
        write_pinned(w.types);
        a.load64(t1, state, at::last_frame);
        constexpr int size = at::frame_size;
        a.op(alu::sub, true, t1, t1, size);
        a.store64(t1, offsetof(at::frame, next), reinterpret_cast<std::uint64_t>(&c.body[w.pc]));
        label resume = w.resume;
        if (w.resumes)
        {
            if (resume.id < 0)
                resume = a.new_label();
            a.address_of(t0, resume);
            a.store64(t1, offsetof(at::frame, resume), t0);
        }
        else
            a.store64(t1, offsetof(at::frame, resume), std::uint64_t{0});
        a.imm(t0, static_cast<std::uint64_t>(w.why));
        a.jump_to(shared().leave);
        if (!w.resumes || w.resume.id >= 0)
            return;

        a.bind(resume);
        auto const other = target(w.pc);
        auto const after = next(w.pc);
        if (other >= 0)
        {
            a.load64(t1, state, at::last_frame);
            a.op(alu::sub, true, t1, t1, size);
            a.load64(t1, t1, offsetof(at::frame, next));
            a.imm(t0, reinterpret_cast<std::uint64_t>(&c.body[static_cast<std::size_t>(other)]));
            a.cmp(true, t0, t1);
            auto const skip = a.new_label();
            a.jump(cond::ne, skip);
            continue_at(other);
            a.bind(skip);
        }
        continue_at(after);
    }
    void continue_at(std::int64_t pc)
    {
        if (is_inside(pc))
        {
            read_pinned(row(static_cast<std::uint32_t>(pc)));
            a.jump(labels[static_cast<std::size_t>(pc)]);
            return;
        }
        /** everything is already in the memory */
        row_t const nothing(count, k_simple);
        m_late.push_back({a.new_label(),
                          status::leave,
                          static_cast<std::uint32_t>(pc),
                          nothing,
                          std::vector<place>(count)});
        a.jump(m_late.back().from);
    }
    std::vector<way_out> m_late;

    /** where to jump to continue in `pc` with the types of `now` */
    label edge(std::int64_t pc)
    {
        auto const i = static_cast<std::uint32_t>(pc);
        return is_inside(pc) ? labels[i] : leave_at(i, now);
    }

    /**** operands ****/

    /** checks the type of an operand, when it isn't certain */
    void guard(std::uint16_t i, kinds k)
    {
        if (is_constant(i) || now[i] == k)
            return;
        a.cmp8(values, offset(i) + at::kind, kind_of(k));
        a.jump(cond::ne, unexpected());
        now[i] = k;
    }
    /** the register with the value, or `t` after putting it there */
    reg integer(std::uint16_t i, reg t, bool wide = false)
    {
        if (is_constant(i))
        {
            auto const &v = constant(i);
            auto const n = v.is(object_kind::int_) ? v.as_int() : v.as_long();
            a.imm(t, static_cast<std::uint64_t>(static_cast<std::int64_t>(n)));
            return t;
        }
        auto r = t;
        if (pinned[i].type == place::general)
            r = pins[pinned[i].index];
        else if (pending[i].type == place::general)
            r = pool[pending[i].index];
        else
            load_payload(t, i, now[i]);
        if (wide && now[i] == k_int)
        {
            a.extend(t, r);
            return t;
        }
        return r;
    }
    freg real(std::uint16_t i, freg t)
    {
        if (is_constant(i))
        {
            double v = 0;
            obj::to_real(constant(i), v);
            a.imm(t0, std::bit_cast<std::uint64_t>(v));
            a.fmov(t, t0);
            return t;
        }
        if (now[i] != k_double)
        {
            a.to_double(t, integer(i, t0), now[i] == k_long);
            return t;
        }
        if (pinned[i].type == place::real)
            return fpins[pinned[i].index];
        if (pending[i].type == place::real)
            return fpool[pending[i].index];
        a.fload(t, values, offset(i));
        return t;
    }
    bool small_constant(std::uint16_t i, int &v) const
    {
        if (!is_constant(i) || !constant(i).is(object_kind::int_))
            return false;
        v = constant(i).as_int();
        return v != INT32_MIN;
    }

    /** the payload and the kind of any value. Everything must be in the memory or pinned */
    void load_any(std::uint16_t i, reg payload, reg kind)
    {
        if (is_constant(i))
        {
            auto const &v = constant(i);
            std::uint64_t bits = 0;
            if (v.is_object())
                bits = reinterpret_cast<std::uint64_t>(static_cast<object_base *>(v.get()));
            else if (v.is(object_kind::boolean))
                bits = v.as_bool();
            else if (v.is(object_kind::int_))
                bits = static_cast<std::uint32_t>(v.as_int());
            else if (v.is(object_kind::long_))
                bits = static_cast<std::uint64_t>(v.as_long());
            else if (v.is(object_kind::double_))
                bits = std::bit_cast<std::uint64_t>(v.as_double());
            a.imm(payload, bits);
            a.imm(kind, static_cast<std::uint64_t>(v.kind()));
            return;
        }
        if (pinned[i].type != place::memory && is_single(now[i]) && !(now[i] & (k_none | k_null)))
            write_value(values, offset(i), kind_of(now[i]), pinned[i], true);
        a.load64(payload, values, offset(i));
        a.load8(kind, values, offset(i) + at::kind);
    }

    /**** references ****/

    void retain(reg object, reg kind, kinds possible)
    {
        if (!(possible & k_objects))
            return;
        auto const skip = a.new_label();
        if (possible & k_simple)
        {
            a.cmp(false, kind, first_object);
            a.jump(cond::below, skip);
        }
        a.increment32(object, at::refs);
        a.bind(skip);
    }
    /** of the object in t3. Changes t0 */
    void release_object()
    {
        auto const skip = a.new_label();
        a.decrement32(t3, at::refs, skip);
        a.call(shared().destroy);
        a.bind(skip);
    }
    /** frees what a register has, keeping t1 and t2 */
    void release_slot(std::size_t i)
    {
        if (!(now[i] & k_objects))
            return;
        auto const skip = a.new_label();
        if (now[i] & k_simple)
        {
            a.cmp8(values, offset(i) + at::kind, first_object);
            a.jump(cond::below, skip);
        }
        a.load64(t3, values, offset(i));
        a.store8(values, offset(i) + at::kind, 0);
        release_object();
        a.bind(skip);
        now[i] = k_simple;
    }
    void free_temporary(int flag, std::uint16_t i)
    {
        if (!(body(m_pc).flags & flag) || is_constant(i) || i >= count)
            return;
        release_slot(i);
        pending[i] = {};
        now[i] = k_simple;
    }
    void free_operands()
    {
        auto const &in = body(m_pc);
        free_temporary(temporary_a, in.a);
        free_temporary(temporary_b, in.b);
        free_temporary(temporary_c, in.c);
    }

    /**** results ****/

    void define(std::size_t i, kinds k, reg from)
    {
        if (now[i] & k_objects)
        {
            a.mov(t1, from);
            from = t1;
            release_slot(i);
        }
        pending[i] = {};
        now[i] = k;
        if (pinned[i].type == place::general)
        {
            a.mov(pins[pinned[i].index], from);
            return;
        }
        /** `from` may be one of the pool, whose owner could be written now */
        auto const to = free_place(false);
        a.mov(pool[to], from);
        pending[i] = {place::general, to};
    }
    void define(std::size_t i, freg from)
    {
        release_slot(i);
        pending[i] = {};
        now[i] = k_double;
        if (pinned[i].type == place::real)
        {
            a.fmov(fpins[pinned[i].index], from);
            return;
        }
        auto const to = free_place(true);
        a.fmov(fpool[to], from);
        pending[i] = {place::real, to};
    }
    /** something without a value: none or null */
    void define_empty(std::size_t i, kinds k)
    {
        release_slot(i);
        pending[i] = {};
        now[i] = k;
        if (pinned[i].type == place::memory)
            a.store8(values, offset(i) + at::kind, kind_of(k));
    }
    /** any value: the payload in t1, the kind in t2. It's already a reference for this register */
    void define_any(std::size_t i, kinds k)
    {
        release_slot(i);
        pending[i] = {};
        now[i] = k;
        a.store64(values, offset(i), t1);
        a.store8(values, offset(i) + at::kind, t2);
    }

    /**** instructions ****/

    void compile_arithmetic(plan const &p)
    {
        auto const &in = body(m_pc);
        guard(in.b, p.b);
        guard(in.c, p.c);
        auto finish = [&](kinds k, reg result)
        {
            free_operands();
            define(in.a, k, result);
        };
        if (p.type == plan::doubles)
        {
            auto const x = real(in.b, f0), y = real(in.c, f1);
            switch (in.code)
            {
            case op::add:
                a.fadd(f0, x, y);
                break;
            case op::sub:
                a.fsub(f0, x, y);
                break;
            case op::mul:
                a.fmul(f0, x, y);
                break;
            default:
                a.fdiv(f0, x, y);
            }
            free_operands();
            define(in.a, f0);
            return;
        }

        bool const wide = p.type == plan::longs || p.grows;
        auto const kind = p.type == plan::longs ? k_long : k_int;
        int v = 0;
        switch (in.code)
        {
        case op::div:
        case op::mod:
            compile_division(wide, in.code == op::mod);
            finish(kind, in.code == op::mod ? t2 : t0);
            return;
        case op::shift_left:
        case op::shift_right:
            a.mov(t0, integer(in.b, t0, true));
            if (in.code == op::shift_left)
                a.shift_left(t0, constant(in.c).as_int());
            else
                a.shift_right(t0, constant(in.c).as_int());
            break;
        case op::mul:
        {
            auto const x = integer(in.b, t1, wide), y = integer(in.c, t2, wide);
            if (wide)
                a.mul(true, t0, x, y);
            else
                a.mul32(t0, x, y);
            break;
        }
        case op::add:
        case op::sub:
            if (small_constant(in.c, v))
            {
                v = in.code == op::sub ? -v : v;
                auto const x = integer(in.b, t1, wide);
                if (wide)
                    a.op(alu::add, true, t0, x, v);
                else
                    a.add32(t0, x, v);
                break;
            }
            {
                auto const x = integer(in.b, t1, wide), y = integer(in.c, t2, wide);
                if (wide)
                    a.op(in.code == op::add ? alu::add : alu::sub, true, t0, x, y);
                else if (in.code == op::add)
                    a.add32(t0, x, y);
                else
                    a.sub32(t0, x, y);
            }
            break;
        default:
        {
            auto const o = in.code == op::bit_and  ? alu::bit_and
                           : in.code == op::bit_or ? alu::bit_or
                                                   : alu::bit_xor;
            auto const x = integer(in.b, t1, wide);
            if (small_constant(in.c, v))
                a.op(o, wide, t0, x, v);
            else
                a.op(o, wide, t0, x, integer(in.c, t2, wide));
            finish(kind, t0);
            return;
        }
        }
        if (p.grows)
        {
            spill_all();
            number_from(t0);
            free_operands();
            define_any(in.a, k_int | k_long);
            return;
        }
        if (!wide && in.code != op::shift_right)
            a.jump_overflow(unexpected());
        finish(kind, t0);
    }
    /** t1 and t2 = an int if it fits, otherwise a long */
    void number_from(reg from)
    {
        a.mov(t1, from);
        a.extend(t3, t1);
        a.cmp(true, t3, t1);
        a.set(t2, cond::ne);
        static_assert(static_cast<int>(object_kind::long_) ==
                      static_cast<int>(object_kind::int_) + 1);
        a.op(alu::add, false, t2, t2, static_cast<int>(object_kind::int_));
    }

    /** the quotient in t0, or the remainder in t2 */
    void compile_division(bool wide, bool remainder)
    {
        auto const &in = body(m_pc);
        int by = 0;
        if (small_constant(in.c, by) && by != 0 && by != -1)
        {
            if (!wide && by > 1)
            {
                divide_by_constant(integer(in.b, t3), by, remainder);
                return;
            }
            a.imm(t1, static_cast<std::uint64_t>(static_cast<std::int64_t>(by)));
            a.divide(wide, integer(in.b, t0, wide), t1, remainder);
            return;
        }
        auto y = integer(in.c, t1, wide);
        a.cmp(wide, y, 0);
        a.jump(cond::eq, unexpected());
        a.cmp(wide, y, -1);
        a.jump(cond::eq, unexpected());
        a.divide(wide, integer(in.b, t0, wide), y, remainder);
    }
    /** a multiplication is much faster than a division: x / d is x * (2^p / d) / 2^p */
    void divide_by_constant(reg x, int by, bool remainder)
    {
        auto const d = static_cast<std::uint64_t>(by);
        auto const p = 31 + std::bit_width(d - 1);
        auto const factor = (std::uint64_t{1} << p) / d + 1;
        a.extend(t1, x);
        a.imm(t2, factor);
        a.mul(true, t0, t1, t2);
        a.shift_right(t0, static_cast<int>(p));
        /** it was rounded down, so negative numbers need one more */
        a.shift_right(t1, 63);
        a.op(alu::sub, true, t0, t0, t1);
        if (!remainder)
            return;
        a.imm(t2, d);
        a.mul(false, t1, t0, t2);
        a.op(alu::sub, false, t2, x, t1);
    }

    static cond condition_of(op o)
    {
        switch (o)
        {
        case op::equals:
        case op::jump_equals:
            return cond::eq;
        case op::not_equals:
        case op::jump_not_equals:
            return cond::ne;
        case op::greater:
        case op::jump_greater:
            return cond::gt;
        case op::less:
        case op::jump_less:
            return cond::lt;
        case op::greater_equal:
        case op::jump_greater_equal:
            return cond::ge;
        default:
            return cond::le;
        }
    }
    void compare_integers(bool wide)
    {
        auto const &in = body(m_pc);
        int v = 0;
        auto const x = integer(in.b, t1, wide);
        if (small_constant(in.c, v))
            a.cmp(wide, x, v);
        else
            a.cmp(wide, x, integer(in.c, t2, wide));
    }

    void compile_compare(plan const &p)
    {
        auto const &in = body(m_pc);
        auto const c_ = condition_of(in.code);
        guard(in.b, p.b);
        guard(in.c, p.c);
        if (p.type == plan::doubles)
        {
            auto const x = real(in.b, f0), y = real(in.c, f1);
            auto const done = a.new_label();
            a.imm(t2, 1);
            a.fjump(c_, x, y, true, done);
            a.imm(t2, 0);
            a.bind(done);
        }
        else
        {
            compare_integers(p.type == plan::longs);
            a.set(t2, c_);
        }
        free_operands();
        define(in.a, k_bool, t2);
    }

    void compile_compare_jump(plan const &p)
    {
        auto const &in = body(m_pc);
        auto const c_ = condition_of(in.code);
        bool const expected = in.a != 0;
        auto const to = target(m_pc);
        guard(in.b, p.b);
        guard(in.c, p.c);
        freg x = f0, y = f1;
        int v = 0;
        reg i = t1, j = t2;
        bool const wide = p.type == plan::longs;
        bool const small = small_constant(in.c, v);
        if (p.type == plan::doubles)
        {
            x = real(in.b, f0);
            y = real(in.c, f1);
        }
        else
        {
            i = integer(in.b, t1, wide);
            if (!small)
                j = integer(in.c, t2, wide);
        }
        free_operands();
        end_block(to, next(m_pc));
        auto const l = edge(to);
        if (p.type == plan::doubles)
            a.fjump(c_, x, y, expected, l);
        else
        {
            if (small)
                a.cmp(wide, i, v);
            else
                a.cmp(wide, i, j);
            a.jump(expected ? c_ : opposite(c_), l);
        }
    }

    /** the operands can be anything: looks for two ints or two doubles */
    void compile_dynamic()
    {
        auto const &in = body(m_pc);
        bool const jumps = is_compare_jump(in.code);
        bool const compares = jumps || (in.code >= op::equals && in.code <= op::less_equal);
        bool const has_ints =
            compares || in.code == op::add || in.code == op::sub || in.code == op::mul;
        auto const b = operand(now, in.b), k = operand(now, in.c);
        bool const ints = has_ints && b & (k_int | k_long) && k & (k_int | k_long);
        bool const reals = has_ints && b & k_double && k & k_double;
        spill_all();
        if (!ints && !reals)
        {
            a.jump(step());
            return finish_step();
        }
        auto const done = a.new_label(), other = a.new_label();
        auto const before = now;
        load_any(in.b, t1, t2);
        load_any(in.c, t0, t3);
        auto finish = [&](auto const &store)
        {
            now = before;
            /** both are numbers, so there's nothing to free */
            if (!is_constant(in.b) && in.flags & temporary_b)
                now[in.b] = k_simple;
            if (!is_constant(in.c) && in.flags & temporary_c)
                now[in.c] = k_simple;
            store();
        };
        auto write = [&](int kind, reg v)
        {
            if (v == t0)
            {
                a.mov(t1, t0);
                v = t1;
            }
            release_slot(in.a);
            a.store64(values, offset(in.a), v);
            a.store8(values, offset(in.a) + at::kind, kind);
        };
        auto const c_ = condition_of(in.code);
        if (ints)
        {
            auto const mixed = a.new_label(), overflow = a.new_label(), add = a.new_label();
            a.cmp(false, t2, static_cast<int>(object_kind::int_));
            a.jump(cond::ne, mixed);
            a.cmp(false, t3, static_cast<int>(object_kind::int_));
            a.jump(cond::ne, mixed);
            if (compares)
            {
                a.cmp(false, t1, t0);
                if (jumps)
                {
                    a.jump(in.a ? c_ : opposite(c_), dynamic_edge(target(m_pc)));
                }
                else
                {
                    a.set(t2, c_);
                    finish(
                        [&]
                        {
                            write(static_cast<int>(object_kind::boolean), t2);
                        });
                }
            }
            else
            {
                if (in.code == op::add)
                    a.add32(t2, t1, t0);
                else if (in.code == op::sub)
                    a.sub32(t2, t1, t0);
                else
                    a.mul32(t2, t1, t0);
                a.jump_overflow(overflow);
                finish(
                    [&]
                    {
                        write(static_cast<int>(object_kind::int_), t2);
                    });
            }
            a.jump(done);

            /** at least one of them, or the result, is a long */
            a.bind(mixed);
            now = before;
            auto widen = [&](reg value, reg kind)
            {
                auto const is_long = a.new_label(), ready = a.new_label();
                a.cmp(false, kind, static_cast<int>(object_kind::long_));
                a.jump(cond::eq, is_long);
                a.cmp(false, kind, static_cast<int>(object_kind::int_));
                a.jump(cond::ne, other);
                a.extend(value, value);
                a.jump(ready);
                a.bind(is_long);
                a.bind(ready);
            };
            /** neither value is changed when it goes to `other`, since it only accepts doubles */
            widen(t1, t2);
            widen(t0, t3);
            a.jump(add);
            a.bind(overflow);
            a.extend(t1, t1);
            a.extend(t0, t0);
            a.bind(add);
            if (jumps)
            {
                a.cmp(true, t1, t0);
                a.jump(in.a ? c_ : opposite(c_), dynamic_edge(target(m_pc)));
            }
            else if (compares)
            {
                a.cmp(true, t1, t0);
                a.set(t2, c_);
                finish(
                    [&]
                    {
                        write(static_cast<int>(object_kind::boolean), t2);
                    });
            }
            else
            {
                if (in.code == op::add || in.code == op::sub)
                    a.op(in.code == op::add ? alu::add : alu::sub, true, t2, t1, t0);
                else
                    a.mul(true, t2, t1, t0);
                finish(
                    [&]
                    {
                        write(static_cast<int>(object_kind::long_), t2);
                    });
            }
            a.jump(done);
        }
        a.bind(other);
        now = before;
        if (reals)
        {
            a.cmp(false, t2, static_cast<int>(object_kind::double_));
            a.jump(cond::ne, step());
            a.cmp(false, t3, static_cast<int>(object_kind::double_));
            a.jump(cond::ne, step());
            a.fmov(f0, t1);
            a.fmov(f1, t0);
            if (jumps)
                a.fjump(c_, f0, f1, in.a != 0, dynamic_edge(target(m_pc)));
            else if (compares)
            {
                auto const yes = a.new_label();
                a.imm(t2, 1);
                a.fjump(c_, f0, f1, true, yes);
                a.imm(t2, 0);
                a.bind(yes);
                finish(
                    [&]
                    {
                        write(static_cast<int>(object_kind::boolean), t2);
                    });
            }
            else
            {
                if (in.code == op::add)
                    a.fadd(f0, f0, f1);
                else if (in.code == op::sub)
                    a.fsub(f0, f0, f1);
                else
                    a.fmul(f0, f0, f1);
                finish(
                    [&]
                    {
                        release_slot(in.a);
                        a.fstore(values, offset(in.a), f0);
                        a.store8(values,
                                 offset(in.a) + at::kind,
                                 static_cast<int>(object_kind::double_));
                    });
            }
        }
        else
            a.jump(step());
        a.bind(done);
        finish_step();
    }
    label dynamic_edge(std::int64_t pc)
    {
        auto const old = now;
        apply(m_pc, now);
        auto const l = edge(pc);
        now = old;
        return l;
    }
    /** after an instruction that the virtual machine may have done */
    void finish_step()
    {
        now = m_types;
        apply(m_pc, now);
    }
    void only_step()
    {
        spill_all();
        a.jump(step());
        finish_step();
    }

    void compile_move()
    {
        auto const &in = body(m_pc);
        copy(in.a, in.b, in.flags & temporary_b);
    }
    void copy(std::size_t to, std::uint16_t from, bool temporary)
    {
        auto const k = operand(now, from);
        if (is_single(k) && k & (k_none | k_null))
            define_empty(to, k);
        else if (k == k_double)
            define(to, real(from, f0));
        else if (is_single(k) && k & k_simple)
            define(to, k, integer(from, t1));
        else
        {
            load_any(from, t1, t2);
            if (!is_constant(from) && temporary)
                a.store8(values, offset(from) + at::kind, 0);
            else
                retain(t1, t2, k);
            define_any(to, k);
        }
        if (!is_constant(from) && temporary && to != from)
        {
            pending[from] = {};
            now[from] = k_simple;
        }
    }

    void load_from(reg base, int off, std::size_t to, bool free)
    {
        a.load8(t2, base, off + at::kind);
        a.load64(t1, base, off);
        retain(t1, t2, k_any);
        if (free)
            free_operands();
        define_any(to, k_any);
    }
    /** writes a value in an object, and frees the old one */
    void store_in(reg base, int off, std::uint16_t from, bool temporary)
    {
        load_any(from, t1, t2);
        auto const k = operand(now, from);
        if (!is_constant(from) && temporary)
        {
            if (k & k_objects)
                a.store8(values, offset(from) + at::kind, 0);
            now[from] = k_simple;
        }
        else
            retain(t1, t2, k);
        auto const skip = a.new_label(), simple = a.new_label();
        a.cmp8(base, off + at::kind, first_object);
        a.jump(cond::below, simple);
        a.load64(t3, base, off);
        a.store64(base, off, t1);
        a.store8(base, off + at::kind, t2);
        release_object();
        a.jump(skip);
        a.bind(simple);
        a.store64(base, off, t1);
        a.store8(base, off + at::kind, t2);
        a.bind(skip);
    }

    void current_frame(reg to)
    {
        a.load64(to, state, at::last_frame);
        a.op(alu::sub, true, to, to, at::frame_size);
    }

    /** pool[0] = the address of the variable */
    void find_cached_global(global_cache const &cache)
    {
        current_frame(t0);
        a.load64(t0, t0, offsetof(at::frame, env));
        a.imm(t3, reinterpret_cast<std::uint64_t>(&cache));
        a.cmp64(t0, t3, offsetof(global_cache, env));
        a.jump(cond::ne, step());
        check_version(offsetof(global_cache, version));
        a.load64(pool[0], t3, offsetof(global_cache, value));
    }
    /** t3 is the cache */
    void check_version(int off)
    {
        a.imm(t0, reinterpret_cast<std::uint64_t>(&names_version));
        a.load64(t0, t0, 0);
        a.cmp64(t0, t3, off);
        a.jump(cond::ne, step());
    }

    /** pool[0] = the address of the field. The object is in a register */
    void find_field(std::uint16_t object, symbol name)
    {
        if (is_constant(object))
        {
            a.jump(step());
            return;
        }
        a.cmp8(values, offset(object) + at::kind, static_cast<int>(object_kind::struct_));
        a.jump(cond::ne, step());
        a.load64(t3, values, offset(object));
        a.load64(t0, t3, at::struct_layout);
        a.cmp(true, t0, 0);
        a.jump(cond::ne, step());
        a.load64(t1, t3, at::object_slots);
        a.cmp(true, t1, 0);
        a.jump(cond::eq, step());
        a.load64(pool[0], t1, at::slot_items);
        a.load64(t1, t1, at::slot_items + 8);
        a.imm(t2, reinterpret_cast<std::uint64_t>(&u.positions[m_pc]));
        a.load32(t0, t2, 0);
        a.op(alu::add, true, pool[0], pool[0], t0);
        auto const search = a.new_label(), found = a.new_label();
        a.cmp(true, pool[0], t1);
        a.jump(cond::not_below, search);
        a.imm(t1, reinterpret_cast<std::uint64_t>(&name.str()));
        a.cmp64(t1, pool[0], offsetof(at::slot, first));
        a.jump(cond::ne, search);
        a.op(alu::add, true, pool[0], pool[0], static_cast<int>(offsetof(at::slot, second)));
        a.jump(found);
        a.bind(search);
        a.imm(t1, reinterpret_cast<std::uint64_t>(&name.str()));
        a.call(shared().find_slot);
        a.cmp(true, t0, 0);
        a.jump(cond::eq, step());
        a.mov(pool[0], t0);
        a.bind(found);
    }

    /** pool[0] = the address of the element */
    void find_element(std::uint16_t array, std::uint16_t index, bool exact)
    {
        if (is_constant(array) || !(operand(now, index) & k_int))
        {
            a.jump(step());
            return;
        }
        a.cmp8(values, offset(array) + at::kind, static_cast<int>(object_kind::array));
        a.jump(cond::ne, step());
        if (!is_constant(index) && now[index] != k_int)
        {
            a.cmp8(values, offset(index) + at::kind, static_cast<int>(object_kind::int_));
            a.jump(cond::ne, step());
        }
        if (is_constant(index))
            a.imm(t1, static_cast<std::uint64_t>(std::int64_t{constant(index).as_int()}));
        else if (pinned[index].type == place::general && now[index] == k_int)
            a.extend(t1, pins[pinned[index].index]);
        else
        {
            a.load32(t1, values, offset(index));
            a.extend(t1, t1);
        }
        a.load64(t3, values, offset(array));
        if (exact)
        {
            a.load64(t0, t3, at::object_type);
            a.imm(t2, reinterpret_cast<std::uint64_t>(obj::types().array));
            a.cmp(true, t0, t2);
            a.jump(cond::ne, step());
        }
        a.load64(pool[0], t3, at::array_values);
        a.load64(t2, t3, at::array_values + 8);
        a.op(alu::sub, true, t2, t2, pool[0]);
        a.shift_right(t2, 4);
        /** negative ones are very big without the sign */
        a.cmp(true, t1, t2);
        a.jump(cond::not_below, step());
        a.shift_left(t1, 4);
        a.op(alu::add, true, pool[0], pool[0], t1);
    }

    /** the methods of arrays that are always used */
    bool compile_known()
    {
        using known = enum function::known;
        auto const &in = body(m_pc);
        auto const &cache = c.method_caches[body(m_pc + 1).b];
        if (!cache.type || cache.type != obj::types().array || !cache.function)
            return false;
        auto const which = cache.function->fn.known;
        if (!(which == known::array_push && in.c == 1) &&
            !(which == known::array_size && in.c == 0))
            return false;
        auto const array = offset(in.b);
        a.cmp8(values, array + at::kind, static_cast<int>(object_kind::array));
        a.jump(cond::ne, step());
        a.load64(pool[0], values, array);
        a.load64(t1, pool[0], at::object_type);
        a.imm(t3, reinterpret_cast<std::uint64_t>(&cache));
        a.cmp64(t1, t3, offsetof(method_cache, type));
        a.jump(cond::ne, step());
        check_version(offsetof(method_cache, version));
        a.imm(t1, reinterpret_cast<std::uint64_t>(cache.function));
        a.cmp64(t1, t3, offsetof(method_cache, function));
        a.jump(cond::ne, step());

        a.load64(t1, pool[0], at::array_values + 8);
        if (which == known::array_push)
        {
            a.cmp64(t1, pool[0], at::array_values + 16);
            a.jump(cond::eq, step());
            /** the value is moved to the end */
            auto const value = array + at::value_size;
            a.load64(t2, values, value);
            a.store64(t1, 0, t2);
            a.load64(t2, values, value + at::kind);
            a.store64(t1, at::kind, t2);
            a.store8(values, value + at::kind, 0);
            a.op(alu::add, true, t1, t1, at::value_size);
            a.store64(pool[0], at::array_values + 8, t1);
            /** it returns the array */
            a.mov(pool[1], pool[0]);
            a.imm(pool[2], static_cast<std::uint64_t>(object_kind::array));
        }
        else
        {
            a.load64(t2, pool[0], at::array_values);
            a.op(alu::sub, true, t1, t1, t2);
            a.shift_right(t1, 4);
            a.extend(t2, t1);
            a.cmp(true, t1, t2);
            a.jump(cond::ne, step());
            a.mov(pool[1], t1);
            a.imm(pool[2], static_cast<std::uint64_t>(object_kind::int_));
        }
        a.store8(values, array + at::kind, 0);
        if (which == known::array_size || in.a == no_register)
        {
            a.mov(t3, pool[0]);
            release_object();
        }
        now = m_types;
        std::fill(now.begin() + in.b, now.end(), k_simple);
        if (in.a != no_register)
        {
            release_slot(in.a);
            a.store64(values, offset(in.a), pool[1]);
            a.store8(values, offset(in.a) + at::kind, pool[2]);
        }
        finish_step();
        return true;
    }

    /** opens the frame of a function that is also machine code */
    void compile_call()
    {
        auto const &in = body(m_pc);
        bool const member = in.code == op::call_member;
        int const S = at::frame_size;
        constexpr int fn = at::function;
        spill_all();
        write_pinned(now);
        auto const callee = offset(in.b);
        if (member && compile_known())
            return;
        if (member)
        {
            auto const &cache = c.method_caches[body(m_pc + 1).b];
            a.cmp8(values, callee + at::kind, first_object);
            a.jump(cond::below, step());
            a.load64(t1, values, callee);
            a.load64(t1, t1, at::object_type);
            a.imm(t3, reinterpret_cast<std::uint64_t>(&cache));
            a.cmp64(t1, t3, offsetof(method_cache, type));
            a.jump(cond::ne, step());
            check_version(offsetof(method_cache, version));
            a.load64(t3, t3, offsetof(method_cache, function));
        }
        else
        {
            a.cmp8(values, callee + at::kind, static_cast<int>(object_kind::function));
            a.jump(cond::ne, step());
            a.load64(t3, values, callee);
        }
        a.load64(t2, t3, fn + offsetof(function, code));
        a.cmp(true, t2, 0);
        a.jump(cond::eq, step());
        a.load64(pool[0], t2, offsetof(code, native_call));
        a.cmp(true, pool[0], 0);
        a.jump(cond::eq, step());
        a.load32(t0, t2, member ? offsetof(code, method_params) : offsetof(code, call_params));
        a.cmp(false, t0, in.c + (member ? 1 : 0));
        a.jump(cond::ne, step());
        /** pool[1] = the end, pool[2] = the registers, pool[3] = the limit */
        a.load16(pool[1], t2, offsetof(code, registers));
        a.shift_left(pool[1], 4);
        a.op(alu::add, true, pool[2], values, callee + (member ? 0 : at::value_size));
        a.op(alu::add, true, pool[1], pool[1], pool[2]);
        a.load64(t1, state, at::last_frame);
        a.op(alu::sub, true, t0, t1, S);
        a.load64(pool[3], t0, offsetof(at::frame, limit));
        a.cmp(true, pool[3], pool[1]);
        a.jump(cond::below, step());
        a.cmp64(t1, state, at::frame_limit);
        a.jump(cond::eq, step());

        /** from here it can't go back. The pinned registers are free */
        auto const resume = a.new_label();
        m_resume = resume;
        a.store64(t0,
                  offsetof(at::frame, next),
                  reinterpret_cast<std::uint64_t>(&c.body[static_cast<std::size_t>(next(m_pc))]));
        a.address_of(pins[0], resume);
        a.store64(t0, offsetof(at::frame, resume), pins[0]);
        a.load64(pins[0], t0, offsetof(at::frame, chunk));
        a.store64(t1, offsetof(at::frame, chunk), pins[0]);
        a.op(alu::add, true, pins[0], t3, fn + static_cast<int>(offsetof(function, name)));
        a.store64(t1, offsetof(at::frame, name), pins[0]);
        a.store64(t1, offsetof(at::frame, code), t2);
        a.load64(pins[0], t2, offsetof(code, body));
        a.store64(t1, offsetof(at::frame, next), pins[0]);
        a.store64(t1, offsetof(at::frame, registers), pool[2]);
        a.store64(t1, offsetof(at::frame, top), pool[1]);
        a.store64(t1, offsetof(at::frame, limit), pool[3]);
        a.load64(pins[0], t3, fn + offsetof(function, captures));
        a.store64(t1, offsetof(at::frame, captures), pins[0]);
        a.load64(pins[0], t3, fn + offsetof(function, env));
        a.store64(t1, offsetof(at::frame, env), pins[0]);
        a.store64(t1, offsetof(at::frame, own_env), pins[0]);
        a.store64(t1, offsetof(at::frame, callee), t3);
        a.store8(t1,
                 static_cast<int>(offsetof(at::frame, callee)) + at::kind,
                 static_cast<int>(object_kind::function));
        /** and `entry` is false */
        a.imm(pins[0], in.a);
        a.store32(t1, offsetof(at::frame, result), pins[0]);
        a.store64(t1, offsetof(at::frame, resume), std::uint64_t{0});
        if (member)
            a.increment32(t3, at::refs);
        else
            a.store8(values, callee + at::kind, 0);
        a.op(alu::add, true, t1, t1, S);
        a.store64(state, at::last_frame, t1);
        a.mov(values, pool[2]);
        a.jump(pool[0]);

        a.bind(resume);
        for (auto &w : ways_out)
            if (w.from.id == m_step.id)
                w.resume = resume;
        finish_step();
        read_pinned(now.data());
        /** what comes next may be outside of the loop */
    }
    label m_resume{};

    void compile_return()
    {
        auto const &in = body(m_pc);
        if (!is_constant(in.b) && pending[in.b].type == place::general)
        {
            a.mov(t1, pool[pending[in.b].index]);
            a.imm(t2, static_cast<std::uint64_t>(kind_of(now[in.b])));
        }
        else
        {
            if (!is_constant(in.b))
                spill(in.b);
            load_any(in.b, t1, t2);
        }
        auto const k = operand(now, in.b);
        if (is_constant(in.b))
            retain(t1, t2, k);
        else if (k & k_objects)
        {
            a.store8(values, offset(in.b) + at::kind, 0);
            now[in.b] = k_simple;
        }
        for (std::size_t i = 0; i < count; ++i)
            release_slot(i);

        auto const old = pool[0], where = pool[1], slot = pool[2], to = pool[3];
        auto const returned = a.new_label(), discard = a.new_label(), done = a.new_label(),
                   leave = a.new_label(), special = a.new_label(), normal = a.new_label();
        current_frame(old);
        a.store64(state, at::last_frame, old);
        a.load16(where, old, offsetof(at::frame, result));
        static_assert(offsetof(at::frame, constructs) == offsetof(at::frame, entry) + 1);
        a.load16(to, old, offsetof(at::frame, entry));
        a.load64(t3, old, offsetof(at::frame, callee));
        release_object();
        a.cmp(false, to, 0);
        a.jump(cond::ne, special);
        a.bind(normal);
        /** destroying an object can move the frames */
        current_frame(old);
        a.load64(values, old, offsetof(at::frame, registers));
        a.cmp(false, where, no_register);
        a.jump(cond::eq, discard);
        a.shift_left(where, 4);
        a.op(alu::add, true, slot, values, where);
        a.load8(to, slot, at::kind);
        a.load64(t3, slot, 0);
        a.store64(slot, 0, t1);
        a.store8(slot, at::kind, t2);
        a.cmp(false, to, first_object);
        a.jump(cond::below, done);
        release_object();
        a.bind(done);
        current_frame(old);
        a.load64(to, old, offsetof(at::frame, resume));
        a.cmp(true, to, 0);
        a.jump(cond::eq, leave);
        a.jump(to);

        a.bind(discard);
        if (k & k_objects)
        {
            a.cmp(false, t2, first_object);
            a.jump(cond::below, done);
            a.mov(t3, t1);
            release_object();
        }
        a.jump(done);

        a.bind(special);
        if (c.function && !c.function->params.empty())
        {
            auto const simple = a.new_label();
            a.cmp(false, to, 256);
            a.jump(cond::below, returned);
            /** the result is the new object */
            a.cmp(false, t2, first_object);
            a.jump(cond::below, simple);
            a.mov(t3, t1);
            release_object();
            a.bind(simple);
            a.load64(t1, values, -at::value_size);
            a.load8(t2, values, at::kind - at::value_size);
            a.store8(values, at::kind - at::value_size, 0);
            a.op(alu::bit_and, false, to, to, 1);
            a.cmp(false, to, 0);
            a.jump(cond::eq, normal);
        }
        a.bind(returned);
        a.store64(state, at::returned, t1);
        a.store8(state, at::returned + at::kind, t2);
        a.imm(t0, static_cast<std::uint64_t>(status::returned));
        a.jump_to(shared().leave);
        a.bind(leave);
        a.imm(t0, static_cast<std::uint64_t>(status::leave));
        a.jump_to(shared().leave);
    }

    void compile_range_next()
    {
        auto const &in = body(m_pc);
        auto const &to = body(m_pc + 1);
        bool const grows = u.seen[m_pc].overflow || u.careful;
        spill_all();
        auto const i = integer(in.a, t1);
        a.cmp(true, i, integer(in.a + 1, t2));
        a.jump(cond::ge, edge(in.wide));
        auto give = [&](std::uint16_t r, bool is_index)
        {
            auto v = integer(in.a, t1);
            if (is_index)
            {
                a.op(alu::sub, true, t0, v, integer(in.a + 2, t2));
                v = t0;
            }
            if (grows)
            {
                number_from(v);
                define_any(r, k_int | k_long);
            }
            else
                define(r, k_int, v);
        };
        if (!grows)
        {
            a.extend(t2, i);
            a.cmp(true, t2, i);
            a.jump(cond::ne, unexpected());
            if (to.b != no_register)
            {
                a.op(alu::sub, true, t0, i, integer(in.a + 2, t2));
                a.extend(t2, t0);
                a.cmp(true, t2, t0);
                a.jump(cond::ne, unexpected());
            }
        }
        if (to.b == no_register)
            give(to.a, false);
        else
        {
            give(to.a, true);
            give(to.b, false);
        }
        a.op(alu::add, true, t0, integer(in.a, t1), 1);
        define(in.a, k_long, t0);
        if (grows)
            spill_all();
    }

    void compile_truth()
    {
        auto const &in = body(m_pc);
        auto const k = operand(now, in.a);
        bool const expected = in.code == op::jump_if;
        auto const to = target(m_pc);
        if (!is_constant(in.a) && (k == k_bool || k == k_int || k == k_long))
        {
            auto const v = integer(in.a, t1);
            free_temporary(temporary_a, in.a);
            end_block(to, next(m_pc));
            auto const l = edge(to);
            a.cmp(k != k_int, v, 0);
            a.jump(expected ? cond::ne : cond::eq, l);
            return;
        }
        spill_all();
        load_any(in.a, t1, t2);
        auto const known = a.new_label();
        if (k & ~k_bool)
        {
            auto const simple = a.new_label();
            a.cmp(false, t2, static_cast<int>(object_kind::boolean));
            a.jump(cond::eq, simple);
            if (is_constant(in.a))
                a.imm(t3, reinterpret_cast<std::uint64_t>(&constant(in.a)));
            else
                a.op(alu::add, true, t3, values, offset(in.a));
            a.call(shared().is_true);
            a.mov(t1, t0);
            a.bind(simple);
        }
        a.bind(known);
        free_temporary(temporary_a, in.a);
        auto const l = edge(to);
        /** a boolean only has one byte */
        a.op(alu::bit_and, false, t1, t1, 255);
        a.cmp(false, t1, 0);
        a.jump(expected ? cond::ne : cond::eq, l);
    }

    /** false if the code ends here */
    bool compile(std::uint32_t pc)
    {
        auto const &in = body(pc);
        switch (in.code)
        {
        case op::ext:
            return true;
        case op::move:
            compile_move();
            return true;
        case op::load_const:
            copy(in.a, static_cast<std::uint16_t>(in.wide | constant_bit), false);
            return true;
        case op::clear:
            for (std::size_t i = 0; i < in.b; ++i)
                define_empty(in.a + i, k_none);
            return true;
        case op::get_cell:
        {
            auto const empty = a.new_label();
            spill_all();
            a.imm(t2, std::uint64_t{0});
            a.cmp8(values, offset(in.b) + at::kind, static_cast<int>(object_kind::cell));
            a.jump(cond::ne, empty);
            a.load64(pool[0], values, offset(in.b));
            a.load8(t2, pool[0], at::cell_value + at::kind);
            a.load64(t1, pool[0], at::cell_value);
            retain(t1, t2, k_any);
            a.bind(empty);
            define_any(in.a, k_any);
            return true;
        }
        case op::set_cell:
            spill_all();
            a.cmp8(values, offset(in.a) + at::kind, static_cast<int>(object_kind::cell));
            a.jump(cond::ne, step());
            a.load64(pool[0], values, offset(in.a));
            store_in(pool[0], at::cell_value, in.b, false);
            finish_step();
            return true;
        case op::get_capture:
        case op::set_capture:
        {
            bool const get = in.code == op::get_capture;
            spill_all();
            current_frame(t0);
            a.load64(t0, t0, offsetof(at::frame, captures));
            a.load64(pool[0], t0, offset(get ? in.b : in.a));
            if (get)
                load_from(pool[0], at::cell_value, in.a, false);
            else
                store_in(pool[0], at::cell_value, in.b, false);
            return true;
        }
        case op::get_global:
            spill_all();
            find_cached_global(c.global_caches[in.c]);
            load_from(pool[0], 0, in.a, false);
            finish_step();
            return true;
        case op::set_global:
            spill_all();
            find_cached_global(c.global_caches[in.c]);
            store_in(pool[0], 0, in.b, false);
            finish_step();
            return true;
        case op::jump:
            end_block(in.wide);
            a.jump(edge(in.wide));
            return true;
        case op::jump_if:
        case op::jump_unless:
            compile_truth();
            return true;
        case op::jump_if_some:
            if (!(now[in.a] & k_none))
            {
                end_block(in.wide, next(pc));
                a.jump(edge(in.wide));
                return true;
            }
            if (now[in.a] == k_none)
                return true;
            end_block(in.wide, next(pc));
            a.cmp8(values, offset(in.a) + at::kind, 0);
            a.jump(cond::ne, edge(in.wide));
            return true;
        case op::add:
        case op::sub:
        case op::mul:
        case op::div:
        case op::mod:
        case op::bit_and:
        case op::bit_or:
        case op::bit_xor:
        case op::shift_left:
        case op::shift_right:
            if (auto const p = plan_for(pc, now); p.type != plan::dynamic)
                compile_arithmetic(p);
            else
                compile_dynamic();
            return true;
        case op::equals:
        case op::not_equals:
        case op::greater:
        case op::less:
        case op::greater_equal:
        case op::less_equal:
            if (auto const p = plan_for(pc, now); p.type != plan::dynamic)
                compile_compare(p);
            else
                compile_dynamic();
            return true;
        case op::logical_not:
            if (operand(now, in.b) != k_bool || is_constant(in.b))
                break;
            a.op(alu::bit_xor, false, t2, integer(in.b, t2), 1);
            free_operands();
            define(in.a, k_bool, t2);
            return true;
        case op::get_member:
            spill_all();
            find_field(in.b, c.names[in.c]);
            load_member(in);
            return true;
        case op::set_member:
            spill_all();
            find_field(in.a, c.names[in.c]);
            store_in(pool[0], 0, in.b, in.flags & temporary_b);
            free_temporary(temporary_a, in.a);
            finish_step();
            return true;
        case op::get_index:
            spill_all();
            find_element(in.b, in.c, true);
            load_from(pool[0], 0, in.a, true);
            finish_step();
            return true;
        case op::set_index:
            spill_all();
            find_element(in.a, in.b, false);
            store_in(pool[0], 0, in.c, in.flags & temporary_c);
            free_operands();
            finish_step();
            return true;
        case op::call:
        case op::call_member:
            compile_call();
            return true;
        case op::range_next:
            if (now[in.a] != k_long || now[in.a + 1] != k_long || now[in.a + 2] != k_long)
                return false;
            compile_range_next();
            return true;
        case op::ret:
            if (!is_function)
                return false;
            compile_return();
            return true;
        default:
            if (is_compare_jump(in.code))
            {
                if (auto const p = plan_for(pc, now); p.type != plan::dynamic)
                    compile_compare_jump(p);
                else
                    compile_dynamic();
                return true;
            }
            if (row_t r = now; !apply(pc, r))
                return false;
        }
        only_step();
        return true;
    }
    /** the name isn't a register, so only the object is freed */
    void load_member(instruction const &in)
    {
        a.load8(t2, pool[0], at::kind);
        a.load64(t1, pool[0], 0);
        retain(t1, t2, k_any);
        free_temporary(temporary_b, in.b);
        define_any(in.a, k_any);
        finish_step();
    }

    /** the registers at the start of something, from what they have now */
    row_t start_from(object_ref const *registers)
    {
        auto &known = u.starts[first];
        row_t r(count, k_any);
        for (std::size_t i = 0; i < count; ++i)
        {
            auto const k = bit(registers[i].kind());
            if (is_function && i >= c.function->params.size() && c.super == no_register)
                r[i] = k_none;
            else if (k & k_objects)
                r[i] = k_any;
            else if (!is_live(first, i))
                r[i] = k_simple;
            else
                r[i] = k;
            if (known.changes > 2 && !known.values.empty() && is_live(first, i))
                r[i] |= known.values[i];
            if (r[i] & k_objects)
                r[i] = k_any;
        }
        known.values = r;
        return r;
    }

    /** returns where it starts */
    void *build(object_ref const *registers)
    {
        if (!find_end())
            return nullptr;
        find_live();
        auto start_row = start_from(registers);
        for (bool right = false; !right;)
        {
            find_types(start_row);
            /** only these can be checked before starting */
            right = true;
            for (std::size_t i = 0; i < count; ++i)
            {
                auto const k = row(first)[i];
                auto const checked = is_single(k) ? k : k & k_objects ? k_any : k_simple;
                if (checked != k)
                {
                    start_row[i] = checked;
                    right = false;
                }
            }
        }
        choose_pinned();

        pending.assign(count, {});
        for (std::size_t i = 0; i < c.body.size(); ++i)
            labels.push_back(a.new_label());

        /** ---- the start ---- */
        auto const other_types = a.new_label(), native_call = a.new_label(), checks = a.new_label();
        if (is_function && c.super == no_register)
        {
            /** the virtual machine has already done this */
            a.bind(native_call);
            for (auto i = c.function->params.size(); i < count; ++i)
                a.store8(values, offset(i) + at::kind, 0);
        }
        a.bind(checks);
        auto const *const start = row(first);
        for (std::size_t i = 0; i < count; ++i)
        {
            if (start[i] == k_any)
                continue;
            if (is_function && i >= c.function->params.size() && c.super == no_register)
                continue;
            bool const single = is_single(start[i]);
            a.cmp8(values, offset(i) + at::kind, single ? kind_of(start[i]) : first_object);
            a.jump(single ? cond::ne : cond::not_below, other_types);
        }
        read_pinned(start);
        a.jump(labels[first]);

        /** ---- the code ---- */
        std::vector<bool> repeats(c.body.size());
        for (auto pc = first; pc < last; ++pc)
            if (auto const t = target(pc); reached[pc] && is_inside(t) && t <= pc)
                repeats[static_cast<std::size_t>(t)] = true;
        std::vector<bool> starts_block(c.body.size());
        for (auto pc = first; pc < last; ++pc)
            if (reached[pc] && is_inside(target(pc)))
                starts_block[static_cast<std::size_t>(target(pc))] = true;
        std::int64_t previous = -1;
        for (auto pc = first; pc < last; ++pc)
        {
            if (!reached[pc])
                continue;
            if (previous >= 0 && starts_block[pc])
                end_block(pc);
            /** a value without a certain type here can't be in a register */
            for (std::size_t i = 0; i < count; ++i)
                if (pending[i].type != place::memory && now[i] != row(pc)[i])
                    spill(i);
            a.bind(labels[pc]);
            now.assign(row(pc), row(pc) + count);
            if (repeats[pc])
            {
                a.imm(t0, reinterpret_cast<std::uint64_t>(&object_base::has_threads));
                a.cmp8(t0, 0, 0);
                a.jump(cond::ne, leave_at(pc, now));
            }
            m_pc = pc;
            m_types = now;
            m_pending = pending;
            m_unexpected = m_step = {};
            if (!compile(pc))
            {
                spill_all();
                a.jump(leave_at(pc, now));
                previous = -1;
                pending.assign(count, {});
                continue;
            }
            previous = next(pc);
            if (previous >= 0 && previous != pc + 1 && previous != pc + 2)
                return nullptr;
            if (previous >= 0 && !is_inside(previous))
            {
                spill_all();
                a.jump(leave_at(static_cast<std::uint32_t>(previous), now));
                previous = -1;
            }
            if (previous < 0)
                pending.assign(count, {});
        }

        /** ---- what rarely happens ---- */
        for (std::size_t i = 0; i < ways_out.size(); ++i)
            write_way_out(ways_out[i]);
        for (std::size_t i = 0; i < m_late.size(); ++i)
            write_way_out(m_late[i]);
        a.bind(other_types);
        row_t const nothing(count, k_simple);
        write_way_out(
            {a.new_label(), status::other_types, first, nothing, std::vector<place>(count)});

        if (!a.finish())
            return nullptr;
        auto const code = make_executable(a.bytes);
        if (!code.address)
            return nullptr;
        u.pieces.push_back(code);
        auto *const p = static_cast<char *>(code.address);
        if (is_function && c.super == no_register)
        {
            auto const size = static_cast<std::int32_t>(c.function->params.size());
            c.native_call = p + a.position(native_call);
            c.call_params = c.function->simple ? size : -1;
            static symbol const self{"self"};
            c.method_params =
                c.function->simple && size > 0 && c.function->params[0].name == self ? size : -1;
        }
        return p + a.position(checks);
    }
};

void prepare(code const &c)
{
    constexpr auto never = std::numeric_limits<std::uint32_t>::max();
    if (!shared().enter)
        c.calls_limit = c.loop_limit = never;
    else if (shared().always)
        c.calls_limit = c.loop_limit = 0;
    for (auto const &child : c.children)
        prepare(*child);
    for (auto const &[_, type] : c.types)
        prepare(*type);
}

static unit *unit_of(code const &c)
{
    if (!c.unit)
        c.unit = std::unique_ptr<unit, delete_unit>{new unit{c}};
    return c.unit.get();
}

/** it won't try again */
static void give_up(code const &c)
{
    c.calls_limit = c.loop_limit = std::numeric_limits<std::uint32_t>::max();
}

static bool is_possible(code const &c)
{
    return shared().enter && !object_base::has_threads && c.registers <= max_registers &&
           c.body.size() * c.registers <= max_types && c.body.size() < 20'000;
}

static void *
compile(code const &c, std::uint32_t start, bool is_function, object_ref const *registers)
{
    auto &u = *unit_of(c);
    if (++u.compilations > max_compilations)
    {
        give_up(c);
        return nullptr;
    }
    u.careful = u.compilations > careful_after;
    return compiler{c, u, start, is_function}.build(registers);
}

void *find_function(code const &c, object_ref const *registers)
{
    if (!is_possible(c) || !c.function)
    {
        c.calls_limit = std::numeric_limits<std::uint32_t>::max();
        return nullptr;
    }
    if (!(c.native = compile(c, 0, true, registers)))
        c.calls_limit = std::numeric_limits<std::uint32_t>::max();
    return c.native;
}

void *find_loop(code const &c, std::uint32_t start, object_ref const *registers)
{
    if (!is_possible(c))
    {
        c.loop_limit = std::numeric_limits<std::uint32_t>::max();
        return nullptr;
    }
    auto &u = *unit_of(c);
    if (auto *native = u.loops[start])
        return native;
    /** each loop has its own number */
    constexpr std::uint32_t never = std::numeric_limits<std::uint32_t>::max();
    c.loop_limit = 0;
    auto &n = u.counters[start];
    if (n == never || (!shared().always && ++n < 100))
        return nullptr;
    n = 0;
    auto *native = compile(c, start, false, registers);
    if (!native)
        n = never;
    return u.loops[start] = native;
}

status run(void *native, void *state, object_ref *registers)
{
    /** it doesn't know how to count references with more than one thread */
    if (object_base::has_threads) [[unlikely]]
        return status::leave;
    return static_cast<status>(s_enter(native, state, registers));
}

static void drop_versions(code const &c)
{
    auto &u = *c.unit;
    std::fill(u.loops.begin(), u.loops.end(), nullptr);
    c.native = c.native_call = nullptr;
    if (c.calls_limit != std::numeric_limits<std::uint32_t>::max())
        c.calls_limit = shared().always ? 0 : c.calls + 20;
}

void learn(code const &c, instruction const *at, object_ref const *registers)
{
    auto const pc = static_cast<std::size_t>(at - c.body.data());
    auto &seen = c.unit->seen[pc];
    if (at->code == op::range_next)
        seen.overflow = true;
    else
    {
        auto kind = [&](std::uint16_t i)
        {
            return bit((i & constant_bit ? c.constants[i & ~constant_bit] : registers[i]).kind());
        };
        auto const b = kind(at->b), k = kind(at->c);
        if ((seen.b & b) && (seen.c & k))
            seen.overflow = true;
        seen.b |= b;
        seen.c |= k;
    }
    drop_versions(c);
}

void forget(code const &c, instruction const *at)
{
    auto const pc = static_cast<std::size_t>(at - c.body.data());
    c.unit->starts[pc].changes++;
    drop_versions(c);
}

char const *name()
{
    if (!shared().enter)
        return nullptr;
#    if defined(KPP_ABI_X86_64)
    return "x86-64";
#    else
    return "ARM64";
#    endif
}

#else

struct unit
{
};

void prepare(bytecode::code const &)
{
}

char const *name()
{
    return nullptr;
}
void *find_function(bytecode::code const &c, object_ref const *)
{
    c.calls_limit = std::numeric_limits<std::uint32_t>::max();
    return nullptr;
}
void *find_loop(bytecode::code const &c, std::uint32_t, object_ref const *)
{
    c.loop_limit = std::numeric_limits<std::uint32_t>::max();
    return nullptr;
}
status run(void *, void *, object_ref *)
{
    return status::leave;
}
void learn(bytecode::code const &, bytecode::instruction const *, object_ref const *)
{
}
void forget(bytecode::code const &, bytecode::instruction const *)
{
}

#endif

void delete_unit::operator()(unit *u) const
{
    delete u;
}

} // namespace kpp::jit
