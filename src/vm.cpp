/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
/*
 * Runs the bytecode, see bytecode.hpp.
 *
 * Functions of the language call each other without using the stack of C++. It's only used when
 * there's native code in the middle, like array.map(fn).
 */
#include <algorithm>
#include <cmath>

#include "kpp/bytecode.hpp"
#include "kpp/ffi/marshal.hpp"
#include "jit/jit.hpp"
#include "kpp/interpreter.hpp"

namespace kpp
{

using obj::as;
using namespace bytecode;

/** how many functions can be running */
static constexpr std::size_t max_frames = 200'000;
static constexpr std::size_t max_values = 16'000'000;

/**** the stack ****/

interpreter::frame_stack::~frame_stack()
{
    while (!empty())
        pop_back();
    std::allocator<frame>{}.deallocate(first, static_cast<std::size_t>(limit - first));
}

void interpreter::frame_stack::grow()
{
    auto const count = size();
    /** never more than the maximum, because machine code only looks at the capacity */
    auto const capacity =
        std::max(count + 16, std::min(std::max<std::size_t>(count * 2, 64), max_frames));
    auto *to = std::allocator<frame>{}.allocate(capacity);
    for (std::size_t i = 0; i < count; ++i)
    {
        new (to + i) frame{std::move(first[i])};
        first[i].~frame();
    }
    if (first)
        std::allocator<frame>{}.deallocate(first, static_cast<std::size_t>(limit - first));
    first = to;
    last = to + count;
    limit = to + capacity;
}

object_ref *interpreter::value_stack::grow(std::size_t &i, std::size_t count)
{
    i = chunks.empty() ? 0 : i + 1;
    if (i < chunks.size() && chunks[i].size >= count)
        return chunks[i].values.get();

    /** nobody is using the next ones */
    chunks.erase(chunks.begin() + static_cast<std::ptrdiff_t>(i), chunks.end());
    std::size_t total = 0;
    for (auto const &c : chunks)
        total += c.size;
    if (total + count > max_values)
        panic("stack overflow: too much recursion");
    auto const last = chunks.empty() ? 0 : chunks.back().size;
    auto const size = std::max(count, std::clamp<std::size_t>(last * 2, 256, 65536));
    chunks.push_back({std::make_unique<object_ref[]>(size), size});
    return chunks.back().values.get();
}

object_ref *interpreter::free_registers(std::size_t count, std::size_t &chunk)
{
    auto &stack = m_state.stack;
    chunk = 0;
    object_ref *first = stack.chunks.empty() ? nullptr : stack.chunks[0].values.get();
    if (!m_state.frames.empty())
    {
        first = m_state.frames.back().top;
        chunk = m_state.frames.back().chunk;
    }
    if (!first || first + count > stack.chunks[chunk].end())
        return stack.grow(chunk, count);
    return first;
}

static function const &function_of(object_ref const &callee)
{
    return callee->is(object_kind::block) ? static_cast<obj::block_object &>(*callee).fn
                                          : static_cast<obj::function_object &>(*callee).fn;
}

static symbol const &self_name()
{
    static symbol const s{"self"};
    return s;
}

void interpreter::enter(
    object_ref callee, object_ref self, object_ref *args, std::size_t count, std::size_t chunk)
{
    auto const &fn = function_of(callee);
    auto const &code = *fn.code;
    auto *registers = args;
    std::size_t used = count;

    if (code.function)
    {
        auto const &expr = *code.function;
        auto const &params = expr.params;
        /** the first parameter of a method is the instance. Struct functions without a `self`,
         *  called with one value for each parameter, don't receive it */
        std::size_t const first =
            self && !params.empty() && (params[0].name == self_name() || count != params.size());
        args[-1] = first ? self : nullptr;
        registers -= first;
        used += first;

        auto const expected = params.size() - first;
        auto const required = expr.required > first ? expr.required - first : 0;
        bool const has_rest = !expr.simple && params.back().rest;
        if (count < required || (count > expected && !has_rest))
            panic("{} expects {}{} argument{}, got {}",
                  expr.name.empty() ? "function" : expr.name,
                  expr.simple ? "" : "at least ",
                  required,
                  required == 1 ? "" : "s",
                  count);
        if (has_rest)
        {
            auto const last = params.size() - 1;
            args_t rest;
            for (auto i = last; i < used; ++i)
                rest.push_back(std::move(registers[i]));
            registers[last] = obj::array(std::move(rest));
            /** the omitted ones before it have to be empty */
            for (auto i = used; i < last; ++i)
                registers[i] = nullptr;
            used = params.size();
        }
    }
    if (m_state.frames.size() >= max_frames)
        panic("stack overflow: too much recursion");

    if (registers + code.registers > m_state.stack.chunks[chunk].end())
    {
        auto *to = m_state.stack.grow(chunk, code.registers);
        std::move(registers, registers + used, to);
        registers = to;
    }
    for (std::size_t i = used; i < code.registers; ++i)
        registers[i] = nullptr;

    if (code.super != no_register && self && fn.owner)
    {
        auto const type = fn.owner->self_ref();
        registers[code.super] = code.super_in_cells ? obj::make_object<cell>(self) : self;
        registers[code.super + 1] = code.super_in_cells ? obj::make_object<cell>(type) : type;
    }

    m_state.frames.push_back({.name = &fn.name,
                              .code = &code,
                              .next = code.body.data(),
                              .registers = registers,
                              .top = registers + code.registers,
                              .chunk = chunk,
                              .limit = m_state.stack.chunks[chunk].end(),
                              .captures = fn.captures.data(),
                              .env = fn.env.get(),
                              .own_env = fn.env.get(),
                              .callee = std::move(callee)});
}

bool interpreter::enter_constructor(obj::type_object *type, object_ref *args, std::size_t count)
{
    static symbol const initialize{"initialize"};
    for (auto *t = type; t; t = t->base)
        if (t->convert || t->allocate || t->layout || t->dynamic_method || !t->extra_bases.empty())
            return false;
    auto const method = type->find_method(initialize);
    auto *const fn = as<obj::function_object>(method);
    auto const chunk = m_state.frames.back().chunk;
    /** there must be a place for the object, and it can't be separated from the others */
    if (!fn || !fn->fn.code || !fn->fn.code->function ||
        args + count + 2 + fn->fn.code->registers > m_state.stack.chunks[chunk].end())
        return false;
    auto object = construct(type);
    init_fields(object, type);
    std::move_backward(args, args + count, args + count + 1);
    args[-1] = object;
    enter(method, std::move(object), args + 1, count, chunk);
    m_state.frames.back().constructs = true;
    return true;
}

void interpreter::close_frame()
{
    auto *first = m_state.frames.back().registers;
    auto *const top = m_state.frames.back().top;
    for (; first != top; ++first)
        *first = nullptr;
    auto const callee = std::move(m_state.frames.back().callee);
    m_state.frames.pop_back();
}

object_ref interpreter::run_function(object_ref const &callee, object_ref const &self, args_t args)
{
    check_stack();
    std::size_t chunk = 0;
    auto *const registers = free_registers(args.size() + 1, chunk);
    std::move(args.begin(), args.end(), registers + 1);
    enter(callee, self, registers + 1, args.size(), chunk);
    m_state.frames.back().entry = true;
    return run();
}

object_ref interpreter::run_program(code const &program, scope &env)
{
    check_stack();
    std::size_t chunk = 0;
    auto *const registers = free_registers(program.registers, chunk);
    std::fill(registers, registers + program.registers, nullptr);
    m_state.frames.push_back({.code = &program,
                              .next = program.body.data(),
                              .registers = registers,
                              .top = registers + program.registers,
                              .chunk = chunk,
                              .limit = m_state.stack.chunks[chunk].end(),
                              .env = &env,
                              .own_env = &env,
                              .entry = true});
    return run();
}

object_ref
interpreter::call_native(object_ref const &callee, object_ref const &self, args_t const &args)
{
    /** the function could be redefined while it's running */
    auto const keep = callee;
    auto const &fn = static_cast<obj::function_object &>(*callee).fn;
    std::size_t chunk = 0;
    auto *const top = free_registers(0, chunk);
    m_state.frames.push_back({.name = &fn.name, .registers = top, .top = top, .chunk = chunk});
    struct leave
    {
        frame_stack &frames;
        ~leave()
        {
            frames.pop_back();
        }
    } guard{m_state.frames};
    auto result = fn.native(*this, self, args);
    return result ? result : obj::null();
}

/**** errors ****/

object_ref interpreter::run()
{
    auto const depth = m_state.frames.size();
    auto unwind = [&]
    {
        while (m_state.frames.size() >= depth)
            close_frame();
    };
    while (true)
    {
        try
        {
            return run_frames<false>(depth);
        }
        catch (script_error const &error)
        {
            if (!handle_error(depth, error))
            {
                unwind();
                throw;
            }
        }
        catch (...)
        {
            unwind();
            throw;
        }
    }
}

static std::uint32_t position_in(code const &c, instruction const *next)
{
    auto const at = next - c.body.data();
    return static_cast<std::uint32_t>(at > 0 ? at - 1 : 0);
}

/** the names inside of a namespace */
static scope *names_of(object_ref const &module)
{
    return static_cast<obj::module_object &>(*module).globals.get();
}

/** goes to the closest `catch`, when there's one in these frames */
bool interpreter::handle_error(std::size_t depth, script_error const &error)
{
    for (auto i = m_state.frames.size(); i >= depth; --i)
    {
        auto const *code = m_state.frames[i - 1].code;
        if (!code || code->handlers.empty())
            continue;
        auto const at = position_in(*code, m_state.frames[i - 1].next);
        for (auto const &h : code->handlers)
        {
            if (at < h.start || at >= h.end)
                continue;
            object_ref value = error.value;
            if (!value)
                value = obj::make_object<obj::error_object>(error.what(), error.trace);
            while (m_state.frames.size() > i)
                close_frame();
            auto const *first = m_state.frames.back().registers;
            for (auto *r = m_state.frames.back().top - 1; r >= first + h.error; --r)
                *r = nullptr;
            auto &f = m_state.frames.back();
            f.registers[h.error] = std::move(value);
            f.env = h.env == no_register ? f.own_env : names_of(f.registers[h.env]);
            f.next = code->body.data() + h.target;
            f.resume = nullptr;
            m_state.control = flow::none;
            return true;
        }
    }
    return false;
}

/**** names ****/

interpreter::frame *interpreter::current_frame()
{
    for (auto f = m_state.frames.rbegin(); f != m_state.frames.rend(); ++f)
        if (f->code)
            return &*f;
    return nullptr;
}

scope *interpreter::current_scope()
{
    if (auto const *f = current_frame())
        return f->env;
    return m_main ? m_main->globals.get() : nullptr;
}

static object_ref inside(object_ref const &v)
{
    return v->is(object_kind::cell) ? static_cast<cell &>(*v).value : v;
}

object_ref interpreter::find_variable(symbol name)
{
    if (auto const *f = current_frame())
    {
        auto const &code = *f->code;
        auto const at = position_in(code, f->next);
        /** the last ones are from the inner blocks */
        local const *best = nullptr;
        for (auto const &l : code.locals)
            if (l.name == name && l.start <= at + 1 && at <= l.end && f->registers[l.index] &&
                (!best || l.start >= best->start))
                best = &l;
        if (best)
            if (auto v = inside(f->registers[best->index]))
                return v;
        for (std::size_t i = 0; i < code.captures.size(); ++i)
            if (code.captures[i].name == name)
                if (auto v = inside(f->captures[i]))
                    return v;
    }
    auto *names = current_scope();
    auto *v = names ? names->find(name) : nullptr;
    return v ? *v : nullptr;
}

/** the cell of a variable, created when it doesn't have one yet. Something else there is an old
 *  value, which machine code doesn't remove */
static object_ref const &cell_of(object_ref &variable)
{
    if (!variable.is(object_kind::cell))
        variable = obj::make_object<cell>(nullptr);
    return variable;
}

static function new_function(code const &c, object_ref *registers, object_ref const *captures, scope &env)
{
    function fn;
    fn.name = c.name;
    fn.code = &c;
    fn.expr = c.function;
    fn.env = env.shared_from_this();
    fn.captures.reserve(c.captures.size());
    for (auto const &i : c.captures)
        fn.captures.push_back(i.from_register ? cell_of(registers[i.index]) : captures[i.index]);
    for (auto const &[index, type] : c.types)
        fn.types.emplace_back(index,
                              obj::make_object<obj::function_object>(
                                  new_function(*type, registers, captures, env)));
    return fn;
}

object_ref interpreter::make_closure(code const &c, frame const &f)
{
    auto fn = new_function(c, f.registers, f.captures, *f.env);
    if (c.type == code::kind::block)
        return obj::make_object<obj::block_object>(std::move(fn));
    return obj::make_object<obj::function_object>(std::move(fn));
}

/** structs of C have an address. Everything else is a reference to the variable */
static object_ref address_of(object_ref const &v)
{
    if (auto *s = as<obj::struct_object>(v); s && s->layout)
        return obj::make_object<obj::pointer_object>(s->data, s->layout, v);
    return nullptr;
}

static object_ref reference_to(object_ref const &its_cell)
{
    return obj::make_object<obj::reference_object>(
        [its_cell]
        {
            return static_cast<cell &>(*its_cell).value;
        },
        [its_cell](object_ref v)
        {
            static_cast<cell &>(*its_cell).value = std::move(v);
        });
}

static object_ref reference_to_global(scope *names, symbol name)
{
    for (; names; names = names->parent.get())
        if (names->values.find(name))
            return obj::make_object<obj::reference_object>(
                [names = names->shared_from_this(), name]
                {
                    return *names->values.find(name);
                },
                [names = names->shared_from_this(), name](object_ref v)
                {
                    names->values.set(name, std::move(v));
                });
    return nullptr;
}

/**** loops ****/

static std::size_t utf8_length(char c)
{
    auto const u = static_cast<unsigned char>(c);
    return u < 0xC0 ? 1 : u < 0xE0 ? 2 : u < 0xF0 ? 3 : 4;
}

/** what a `for` is going through */
struct iterator_object : object
{
    static constexpr auto object_kind_value = object_kind::owner;
    /** puts the next values in `first` and `second`. Without more values, returns false */
    using step = std::function<bool(object_ref &first, object_ref &second)>;
    explicit iterator_object(step next_)
        : object{object_kind_value, obj::types().object},
          next{std::move(next_)}
    {
    }
    step next;
};

/** without a second variable, the index isn't used */
static void set_loop(bool two, object_ref &first, object_ref &second, object_ref index, object_ref v)
{
    if (two)
    {
        first = std::move(index);
        second = std::move(v);
    }
    else
        first = std::move(v);
}

static object_ref make_iterator(interpreter &in, object_ref const &values, bool two)
{
    auto make = [](iterator_object::step next)
    {
        return object_ref{obj::make_object<iterator_object>(std::move(next))};
    };
    auto position = [](std::size_t i)
    {
        return obj::number(static_cast<long long>(i));
    };
    switch (values->kind())
    {
    case object_kind::array:
        /** the size is always checked, because the block may change the array */
        return make(
            [=, i = std::size_t{0}](object_ref &first, object_ref &second) mutable
            {
                auto &list = static_cast<obj::array_object &>(*values).values;
                if (i >= list.size())
                    return false;
                set_loop(two, first, second, position(i), list[i]);
                i++;
                return true;
            });
    case object_kind::map:
        return make(
            [=, entries = static_cast<obj::map_object &>(*values).entries(), i = std::size_t{0}](
                object_ref &first, object_ref &second) mutable
            {
                if (i >= entries.size())
                    return false;
                first = entries[i].first;
                if (two)
                    second = entries[i].second;
                i++;
                return true;
            });
    case object_kind::string:
        return make(
            [=,
             text = static_cast<obj::string_object &>(*values).value,
             i = std::size_t{0},
             index = std::size_t{0}](object_ref &first, object_ref &second) mutable
            {
                if (i >= text.size())
                    return false;
                auto const size = utf8_length(text[i]);
                set_loop(two, first, second, position(index++), obj::string(text.substr(i, size)));
                i += size;
                return true;
            });
    default:
        break;
    }

    /** containers of C++. The ones with two values, like std::map, give the key and the value */
    if (auto next = ffi::make_iterator(in, see_through(values)))
        return make(
            [=, &in, index = std::size_t{0}](object_ref &first, object_ref &second) mutable
            {
                auto v = next();
                if (!v)
                    return false;
                if (two && v->type()->name.starts_with("std::pair<"))
                {
                    first = in.get_member(v, "first");
                    second = in.get_member(v, "second");
                }
                else
                    set_loop(two, first, second, position(index), std::move(v));
                index++;
                return true;
            });

    /** anything with size() and at(i) */
    static symbol const size{"size"}, at{"at"};
    if (!values->type()->find_method(size) || !values->type()->find_method(at))
        panic("can't iterate over {}: it needs the methods size(self) and at(self, i)",
              values->type()->name);
    return make(
        [=, &in, i = std::size_t{0}](object_ref &first, object_ref &second) mutable
        {
            long long count = 0;
            if (!obj::to_integer(in.call_method(values, size, {}), count) ||
                static_cast<long long>(i) >= count)
                return false;
            auto const index = position(i++);
            set_loop(two, first, second, index, in.call_method(values, at, {index}));
            return true;
        });
}

static void check_range(object_ref const &from, object_ref const &to, long long &a, long long &b)
{
    if (!obj::to_integer(from, a) || !obj::to_integer(to, b))
        panic("ranges only work with integers");
}

/**** the machine ****/

/** the method that this type always uses, if nothing about it can change silently */
static obj::function_object *stable_method(obj::type_object *type, symbol name)
{
    if (obj::types().object->methods.find(name))
        return nullptr; // a property with the same name comes first
    for (; type; type = type->base)
    {
        if (auto *m = type->methods.find(name))
            return as<obj::function_object>(*m);
        if (type->dynamic_method || !type->extra_bases.empty())
            break;
    }
    return nullptr;
}

static bool both(object_kind kind, object_ref const &a, object_ref const &b)
{
    return a.is(kind) && b.is(kind);
}

template <bool single>
object_ref interpreter::run_frames(std::size_t depth)
{
    (void)depth;
    bool executed = false;
    void *native = nullptr;
    auto &frames = m_state.frames;
    code const *code = nullptr;
    instruction const *pc = nullptr;
    object_ref *regs = nullptr;
    object_ref const *constants = nullptr;
    /** used by everything that ends a function or a block */
    object_ref returned;
    auto leaving = flow::none;

    auto load = [&]
    {
        auto const &f = frames.back();
        code = f.code;
        pc = f.next;
        regs = f.registers;
        constants = code->constants.data();
    };
    /** before anything that may fail or call a function */
    auto save = [&]
    {
        frames.back().next = pc;
    };
    auto read = [&](std::uint16_t i) -> object_ref const &
    {
        return i & constant_bit ? constants[i & ~constant_bit] : regs[i];
    };
    /** the value of an operand that isn't used anymore if it's temporary */
    auto take = [&](std::uint16_t i, bool temporary) -> object_ref
    {
        return temporary ? std::move(regs[i]) : read(i);
    };
    auto jump = [&](std::uint32_t target)
    {
        pc = code->body.data() + target;
    };
    /** the same, and when going back it may be time to use machine code */
    auto jump_back = [&](std::uint32_t target)
    {
        bool const back = code->body.data() + target < pc;
        pc = code->body.data() + target;
        return back && ++code->loop_count >= code->loop_limit;
    };
    /** writes the result after freeing the operands, which may be in the same register */
    auto finish = [&](instruction const &in, object_ref value)
    {
        if (in.flags & temporary_a)
            regs[in.a] = nullptr;
        if (in.flags & temporary_b)
            regs[in.b] = nullptr;
        if (in.flags & temporary_c)
            regs[in.c] = nullptr;
        if (value)
            regs[in.a] = std::move(value);
    };
    /** operators that aren't between two simple numbers */
    auto operate = [&](instruction const &in, int kind) -> object_ref
    {
        save();
        auto const &a = read(in.b);
        auto const &b = read(in.c);
        /** a method of the user can keep it or change it, so it can't be the constant */
        if (in.c & constant_bit && b.is(object_kind::string) && !a.is(object_kind::string))
            return binary(static_cast<ast::binary_expr::op_kind>(kind),
                          a,
                          obj::string(static_cast<obj::string_object &>(*b).value));
        return binary(static_cast<ast::binary_expr::op_kind>(kind), a, b);
    };
    auto free_args = [&](args_t &list)
    {
        list.clear();
        m_free_args.push_back(std::move(list));
    };
    auto make_args = [&](object_ref *first, std::size_t count)
    {
        args_t list;
        if (!m_free_args.empty())
        {
            list = std::move(m_free_args.back());
            m_free_args.pop_back();
        }
        for (std::size_t i = 0; i < count; ++i)
            list.push_back(std::move(first[i]));
        return list;
    };
    auto builder = [&](std::uint16_t i) -> struct_builder &
    {
        return *static_cast<struct_builder *>(
            static_cast<obj::owner_object &>(*regs[i]).what.get());
    };

#define KPP_NUMBERS(name, int_result, double_result)                                               \
    case op::name:                                                                                 \
    {                                                                                              \
        auto const &a = read(in.b);                                                                \
        auto const &b = read(in.c);                                                                \
        if (both(object_kind::int_, a, b))                                                         \
        {                                                                                          \
            long long const x = a.as_int(), y = b.as_int();                                        \
            regs[in.a] = int_result;                                                               \
        }                                                                                          \
        else if (both(object_kind::double_, a, b))                                                 \
        {                                                                                          \
            double const x = a.as_double(), y = b.as_double();                                     \
            regs[in.a] = double_result;                                                            \
        }                                                                                          \
        else                                                                                       \
            finish(in, operate(in, static_cast<int>(op::name) - static_cast<int>(op::add)));       \
        break;                                                                                     \
    }
#define KPP_INTEGERS(name, condition, int_result)                                                  \
    case op::name:                                                                                 \
    {                                                                                              \
        auto const &a = read(in.b);                                                                \
        auto const &b = read(in.c);                                                                \
        long long x = 0, y = 0;                                                                    \
        if (both(object_kind::int_, a, b) && (x = a.as_int(), y = b.as_int(), condition))          \
            regs[in.a] = int_result;                                                               \
        else                                                                                       \
            finish(in, operate(in, static_cast<int>(op::name) - static_cast<int>(op::add)));       \
        break;                                                                                     \
    }
#define KPP_COMPARE_JUMP(name, normal, symbol_)                                                    \
    case op::name:                                                                                 \
    {                                                                                              \
        auto const &a = read(in.b);                                                                \
        auto const &b = read(in.c);                                                                \
        bool result = false;                                                                       \
        if (both(object_kind::int_, a, b))                                                         \
            result = a.as_int() symbol_ b.as_int();                                                \
        else if (both(object_kind::double_, a, b))                                                 \
            result = a.as_double() symbol_ b.as_double();                                          \
        else                                                                                       \
        {                                                                                          \
            result =                                                                               \
                operate(in, static_cast<int>(op::normal) - static_cast<int>(op::add)).as_bool();   \
            if (in.flags & temporary_b)                                                            \
                regs[in.b] = nullptr;                                                              \
            if (in.flags & temporary_c)                                                            \
                regs[in.c] = nullptr;                                                              \
        }                                                                                          \
        if (result == (in.a != 0))                                                                 \
        {                                                                                          \
            if (jump_back(pc->wide)) [[unlikely]]                                                  \
                goto hot_loop;                                                                     \
        }                                                                                          \
        else                                                                                       \
            pc++;                                                                                  \
        break;                                                                                     \
    }

    load();
    if (!single && code->function && pc == code->body.data())
        goto start_function;
    while (true)
    {
        if (single)
        {
            if (executed)
            {
            pause:
                save();
                m_state.paused = true;
                return nullptr;
            }
            executed = true;
            m_state.entered = false;
        }
        if (false)
        {
        hot_loop:
            if (single)
                goto pause;
            save();
            native = jit::find_loop(
                *code, static_cast<std::uint32_t>(pc - code->body.data()), regs);
            if (!native)
                continue;
            goto run_native;
        start_function:
            if (single)
            {
                m_state.entered = true;
                goto pause;
            }
            native = code->native;
            if (!native && ++code->calls >= code->calls_limit)
                native = jit::find_function(*code, regs);
            if (!native)
                continue;
        run_native:
            if (single)
                goto pause;
            frames.back().resume = nullptr;
            switch (jit::run(native, &m_state, regs))
            {
            case jit::status::returned:
                return std::move(m_state.returned);
            case jit::status::step:
                returned = run_frames<true>(depth);
                if (!m_state.paused)
                    return returned;
                returned = nullptr;
                load();
                if (m_state.entered)
                    goto start_function;
                if ((native = frames.back().resume))
                    goto run_native;
                continue;
            case jit::status::unexpected:
                load();
                jit::learn(*code, pc, regs);
                break;
            case jit::status::other_types:
                load();
                jit::forget(*code, pc);
                break;
            case jit::status::leave:
                break;
            }
            load();
            continue;
        }

        auto const &in = *pc++;
        switch (in.code)
        {
        case op::ext:
            break;

        /**** values ****/
        case op::move:
            regs[in.a] = take(in.b, in.flags & temporary_b);
            break;
        case op::load_const:
            regs[in.a] = constants[in.wide];
            break;
        case op::load_string:
            regs[in.a] = obj::string(static_cast<obj::string_object &>(*constants[in.wide]).value);
            break;
        case op::clear:
            for (auto *r = regs + in.a, *end = r + in.b; r != end; ++r)
                *r = nullptr;
            break;
        case op::get_cell:
            regs[in.a] = regs[in.b].is(object_kind::cell)
                             ? static_cast<cell &>(*regs[in.b]).value
                             : nullptr;
            break;
        case op::set_cell:
            if (regs[in.a].is(object_kind::cell))
                static_cast<cell &>(*regs[in.a]).value = read(in.b);
            else
                regs[in.a] = obj::make_object<cell>(read(in.b));
            break;
        case op::box:
            regs[in.a] = obj::make_object<cell>(std::move(regs[in.a]));
            break;
        case op::get_capture:
            regs[in.a] = static_cast<cell &>(*frames.back().captures[in.b]).value;
            break;
        case op::set_capture:
            static_cast<cell &>(*frames.back().captures[in.a]).value = read(in.b);
            break;

        /**** variables of a file or namespace ****/
        case op::get_global:
        {
            auto &cache = code->global_caches[in.c];
            auto *env = frames.back().env;
            if (cache.env == env && cache.version == names_version)
            {
                regs[in.a] = *cache.value;
                break;
            }
            save();
            auto const name = code->names[in.b];
            if (auto *v = env->find(name))
            {
                cache = {env, names_version, v};
                regs[in.a] = *v;
            }
            else if (in.flags & special)
                panic("undefined object: {}. Use `let` to create a variable", name.str());
            else if (auto type = resolve(name))
                regs[in.a] = std::move(type);
            else
                panic("undefined object or type {}", name.str());
            break;
        }
        case op::find_global:
        {
            auto const name = code->names[in.b];
            object_ref *v = nullptr;
            auto count = in.c;
            for (auto *s = frames.back().env; s && count && !v; s = s->parent.get(), --count)
                v = s->values.find(name);
            regs[in.a] = v ? *v : nullptr;
            break;
        }
        case op::set_global:
        {
            auto &cache = code->global_caches[in.c];
            auto *env = frames.back().env;
            if (cache.env != env || cache.version != names_version)
            {
                save();
                auto const name = code->names[in.a];
                auto *v = env->find(name);
                if (!v)
                    panic("undefined object: {}. Use `let` to create a variable", name.str());
                cache = {env, names_version, v};
            }
            *cache.value = read(in.b);
            break;
        }
        case op::set_inner:
        {
            auto const name = code->names[in.a];
            auto count = in.c;
            for (auto *s = frames.back().env; s && count; s = s->parent.get(), --count)
                if (auto *v = s->values.find(name))
                {
                    *v = read(in.b);
                    break;
                }
            break;
        }
        case op::define_global:
            frames.back().env->values.set(code->names[in.a], read(in.b));
            break;
        case op::define_named:
        {
            auto const &v = regs[in.b];
            auto *type = as<obj::type_object>(v);
            frames.back().env->values.set(type ? type->name : function_of(v).name, v);
            break;
        }

        /**** jumps ****/
        case op::jump:
            if (jump_back(in.wide)) [[unlikely]]
                goto hot_loop;
            break;
        case op::jump_if:
        case op::jump_unless:
        {
            auto const &v = read(in.a);
            bool const result = v.is(object_kind::boolean) ? v.as_bool() : obj::is_true(v);
            if (in.flags & temporary_a)
                regs[in.a] = nullptr;
            if (result == (in.code == op::jump_if) && jump_back(in.wide)) [[unlikely]]
                goto hot_loop;
            break;
        }
        case op::jump_if_some:
            if (regs[in.a])
                jump(in.wide);
            break;
            KPP_COMPARE_JUMP(jump_equals, equals, ==)
            KPP_COMPARE_JUMP(jump_not_equals, not_equals, !=)
            KPP_COMPARE_JUMP(jump_greater, greater, >)
            KPP_COMPARE_JUMP(jump_less, less, <)
            KPP_COMPARE_JUMP(jump_greater_equal, greater_equal, >=)
            KPP_COMPARE_JUMP(jump_less_equal, less_equal, <=)

            /**** operators ****/
            KPP_NUMBERS(add, obj::number(x + y), obj::real(x + y))
            KPP_NUMBERS(sub, obj::number(x - y), obj::real(x - y))
            KPP_NUMBERS(mul, obj::number(x *y), obj::real(x *y))
            KPP_INTEGERS(div, y != 0, obj::number(x / y))
            KPP_INTEGERS(mod, y != 0, obj::number(x % y))
            KPP_INTEGERS(bit_and, true, obj::number(x & y))
            KPP_INTEGERS(bit_or, true, obj::number(x | y))
            KPP_INTEGERS(bit_xor, true, obj::number(x ^ y))
        case op::shift_left:
        case op::shift_right:
            finish(in, operate(in, static_cast<int>(in.code) - static_cast<int>(op::add)));
            break;
            KPP_NUMBERS(equals, obj::boolean(x == y), obj::boolean(x == y))
            KPP_NUMBERS(not_equals, obj::boolean(x != y), obj::boolean(x != y))
            KPP_NUMBERS(greater, obj::boolean(x > y), obj::boolean(x > y))
            KPP_NUMBERS(less, obj::boolean(x < y), obj::boolean(x < y))
            KPP_NUMBERS(greater_equal, obj::boolean(x >= y), obj::boolean(x >= y))
            KPP_NUMBERS(less_equal, obj::boolean(x <= y), obj::boolean(x <= y))

        case op::logical_not:
            finish(in, obj::boolean(!obj::is_true(read(in.b))));
            break;
        case op::negate:
            save();
            finish(in, negate(read(in.b)));
            break;
        case op::bit_not:
            save();
            finish(in, bit_not(read(in.b)));
            break;
        case op::to_text:
            save();
            finish(in, obj::string(to_string(read(in.b))));
            break;

        /**** collections ****/
        case op::array:
        {
            args_t values;
            values.reserve(in.c);
            for (std::size_t i = 0; i < in.c; ++i)
                values.push_back(std::move(regs[in.b + i]));
            regs[in.a] = obj::array(std::move(values));
            break;
        }
        case op::array_push:
            static_cast<obj::array_object &>(*regs[in.a]).values.push_back(
                take(in.b, in.flags & temporary_b));
            break;
        case op::map:
            regs[in.a] = obj::make_object<obj::map_object>();
            break;
        case op::map_set:
            static_cast<obj::map_object &>(*regs[in.a]).set(read(in.b), read(in.c));
            finish(in, nullptr);
            break;
        case op::range:
        {
            save();
            long long a = 0, b = 0;
            check_range(read(in.b), read(in.c), a, b);
            args_t values;
            for (; a < b; ++a)
                values.push_back(obj::number(a));
            finish(in, obj::array(std::move(values)));
            break;
        }

        /**** members ****/
        case op::get_member:
        {
            auto const &o = read(in.b);
            auto const name = code->names[in.c];
            /** the usual case: a field of the language */
            if (o.is(object_kind::struct_))
            {
                auto &s = static_cast<obj::struct_object &>(*o);
                if (auto *v = s.slots && !s.layout ? s.slots->find(name) : nullptr)
                {
                    if (in.flags & temporary_b)
                        finish(in, *v);
                    else
                        regs[in.a] = *v;
                    break;
                }
            }
            save();
            finish(in, get_member(o, name));
            break;
        }
        case op::set_member:
        {
            auto const name = code->names[in.c];
            auto const &o = read(in.a);
            save();
            auto value = take(in.b, in.flags & temporary_b);
            object_ref *slot = nullptr;
            if (o.is(object_kind::struct_))
            {
                auto &s = static_cast<obj::struct_object &>(*o);
                slot = s.slots && !s.layout ? s.slots->find(name) : nullptr;
            }
            if (slot)
                *slot = std::move(value);
            else
                set_member(o, name, std::move(value));
            if (in.flags & temporary_a)
                regs[in.a] = nullptr;
            break;
        }
        case op::get_static:
            save();
            finish(in, static_member(read(in.b), code->names[in.c]));
            break;
        case op::set_static:
            save();
            set_static(read(in.a), code->names[in.c], read(in.b));
            if (in.flags & temporary_b)
                regs[in.b] = nullptr;
            if (in.flags & temporary_a)
                regs[in.a] = nullptr;
            break;
        case op::get_index:
        {
            auto const &o = read(in.b);
            auto const &index = read(in.c);
            if (o.is(object_kind::array) && index.is(object_kind::int_) &&
                o.type() == obj::types().array)
            {
                auto const &values = static_cast<obj::array_object &>(*o).values;
                auto const i = index.as_int();
                if (i >= 0 && static_cast<std::size_t>(i) < values.size())
                {
                    finish(in, values[static_cast<std::size_t>(i)]);
                    break;
                }
            }
            save();
            /** the same as in `operate` */
            bool const user = in.c & constant_bit && index.is(object_kind::string) &&
                              !o.is(object_kind::map);
            finish(in, get_index(o, user ? obj::string(index->to_str()) : index));
            break;
        }
        case op::set_index:
            save();
            set_index(read(in.a), read(in.b), take(in.c, in.flags & temporary_c));
            finish(in, nullptr);
            break;

        /**** calls ****/
        case op::call:
        case op::call_super:
        {
            save();
            auto callee = std::move(regs[in.b]);
            auto *const args = regs + in.b + 1;
            object_ref self;
            if (auto *m = as<obj::method_object>(callee); m && !m->from_type)
            {
                self = m->self;
                callee = object_ref{m->function};
            }
            if (callee.is(object_kind::function) || callee.is(object_kind::block))
            {
                auto const &fn = function_of(callee);
                if (fn.code)
                {
                    if (callee.is(object_kind::block) && in.c)
                        panic("blocks don't have arguments");
                    enter(std::move(callee), std::move(self), args, in.c, frames.back().chunk);
                    frames.back().result = in.a;
                        load();
                    goto start_function;
                }
                calling_super = in.code == op::call_super;
                auto list = make_args(args, in.c);
                returned = call_native(callee, self, list);
                calling_super = false;
                free_args(list);
            }
            else if (auto *type = as<obj::type_object>(callee);
                     type && enter_constructor(type, args, in.c))
            {
                frames.back().result = in.a;
                load();
                goto start_function;
            }
            else
                returned = call(callee, make_args(args, in.c));
            if (m_state.control != flow::none) [[unlikely]]
            {
                leaving = std::exchange(m_state.control, flow::none);
                goto leave;
            }
            if (in.a != no_register)
                regs[in.a] = std::move(returned);
            returned = nullptr;
            break;
        }
        case op::call_member:
        {
            auto const &more = *pc++;
            save();
            auto const name = code->names[more.a];
            auto &cache = code->method_caches[more.b];
            auto *const args = regs + in.b + 1;
            auto self = std::move(regs[in.b]);
            object_ref callee;
            auto *const type = self->type();
            if (cache.type == type && cache.version == names_version)
                callee = object_ref{cache.function};
            else
            {
                auto const o = self;
                bool is_method = false;
                callee = find_callee(o, name, self, is_method);
                if (!callee)
                    panic("neither property nor method found for name {} in {}",
                          name.str(),
                          o->kind() == object_kind::type ? o->to_str() : o->type()->name);
                if (!is_method)
                {
                    returned = call(callee, make_args(args, in.c));
                    goto called;
                }
                if (self == o)
                    if (auto *m = stable_method(type, name); m && m == callee.get())
                        cache = {type, names_version, m};
            }
            if (function_of(callee).code)
            {
                enter(std::move(callee), std::move(self), args, in.c, frames.back().chunk);
                frames.back().result = in.a;
                load();
                goto start_function;
            }
            {
                auto list = make_args(args, in.c);
                returned = call_native(callee, self, list);
                free_args(list);
            }
        called:
            if (m_state.control != flow::none) [[unlikely]]
            {
                leaving = std::exchange(m_state.control, flow::none);
                goto leave;
            }
            if (in.a != no_register)
                regs[in.a] = std::move(returned);
            returned = nullptr;
            break;
        }
        case op::super:
        {
            save();
            auto const name = code->names[pc->a];
            finish(in, find_super(read(in.b), read(in.c), name));
            break;
        }

        case op::ret:
            /** the registers are freed after this, so it can be moved */
            returned = take(in.b, !(in.b & constant_bit));
        finish_function:
        {
            auto const result = frames.back().result;
            bool const entry = frames.back().entry;
            if (frames.back().constructs)
                returned = std::move(regs[-1]);
            close_frame();
            if (entry)
            {
                m_state.paused = false;
                return returned;
            }
            load();
            if (result != no_register)
                regs[result] = std::move(returned);
            returned = nullptr;
            if ((native = frames.back().resume))
                goto run_native;
            break;
        }
        case op::block_ret:
            returned = take(in.b, !(in.b & constant_bit));
            leaving = flow::return_;
            goto leave;
        case op::leave:
            save();
            returned = obj::null();
            leaving = in.a ? flow::continue_ : flow::break_;
        leave:
            /** control flow inside of a block belongs to who called it */
            while (code->type == code::kind::block)
            {
                bool const entry = frames.back().entry;
                close_frame();
                if (entry)
                {
                    m_state.control = leaving;
                    m_state.paused = false;
                    return returned;
                }
                load();
            }
            if (leaving == flow::return_)
                goto finish_function;
            {
                auto const at = position_in(*code, pc);
                auto const loop = std::find_if(code->loops.begin(),
                                               code->loops.end(),
                                               [&](auto const &l)
                                               {
                                                   return at >= l.start && at < l.end;
                                               });
                if (loop == code->loops.end())
                    panic("break and continue can only be used inside of a loop");
                for (auto *r = frames.back().top; r != regs + loop->first_free;)
                    *--r = nullptr;
                if (loop->result != no_register)
                    regs[loop->result] = obj::null();
                auto &f = frames.back();
                f.resume = nullptr;
                f.env = loop->env == no_register ? f.own_env : names_of(regs[loop->env]);
                jump(leaving == flow::break_ ? loop->break_target : loop->continue_target);
                break;
            }

        case op::throw_:
        {
            save();
            auto const v = read(in.b);
            script_error error{to_string(v), v};
            if (auto *e = as<obj::error_object>(v); e && e->trace.empty())
                e->trace = error.trace;
            throw error;
        }

        /**** functions and namespaces ****/
        case op::closure:
            regs[in.a] = make_closure(*code->children[in.wide], frames.back());
            break;
        case op::enter_env:
            frames.back().env = names_of(regs[in.a]);
            break;
        case op::leave_env:
        {
            auto &f = frames.back();
            f.env = in.a == no_register ? f.own_env : names_of(regs[in.a]);
            break;
        }
        case op::own_env:
        {
            auto &f = frames.back();
            auto names = std::make_shared<scope>(f.env->shared_from_this());
            f.env = f.own_env = names.get();
            regs[in.a] = obj::make_object<obj::owner_object>(std::move(names));
            break;
        }
        case op::make_namespace:
        {
            auto *env = frames.back().env;
            auto const name = code->names[in.c];
            object_ref old;
            if (in.flags & special)
            {
                if (auto *v = env->values.find(name))
                    old = *v;
            }
            else if (in.b != no_register)
                old = take(in.b, in.flags & temporary_b);
            if (!old || !old->is(object_kind::module))
            {
                old = obj::make_object<obj::module_object>(name.str(), env->shared_from_this());
                if (in.flags & special)
                    env->values.set(name, old);
            }
            regs[in.a] = std::move(old);
            break;
        }

        /**** loops ****/
        case op::range_begin:
        {
            save();
            long long a = 0, b = 0;
            check_range(read(in.b), read(in.c), a, b);
            regs[in.a] = obj::long_integer(static_cast<long>(a));
            regs[in.a + 1] = obj::long_integer(static_cast<long>(b));
            regs[in.a + 2] = obj::long_integer(static_cast<long>(a));
            break;
        }
        case op::range_next:
        {
            auto const i = regs[in.a].as_long();
            if (i >= regs[in.a + 1].as_long())
            {
                jump(in.wide);
                break;
            }
            auto const &to = *pc++;
            if (to.b == no_register)
                regs[to.a] = obj::number(i);
            else
            {
                regs[to.a] = obj::number(i - regs[in.a + 2].as_long());
                regs[to.b] = obj::number(i);
            }
            regs[in.a] = obj::long_integer(i + 1);
            break;
        }
        case op::iter_begin:
        {
            save();
            auto const values = take(in.b, in.flags & temporary_b);
            regs[in.a] = make_iterator(*this, values, in.c != 0);
            break;
        }
        case op::iter_next:
        {
            save();
            object_ref first, second;
            if (!static_cast<iterator_object &>(*regs[in.a]).next(first, second))
            {
                jump(in.wide);
                break;
            }
            auto const &to = *pc++;
            regs[to.a] = std::move(first);
            if (to.b != no_register)
                regs[to.b] = std::move(second);
            break;
        }

        /**** types and templates ****/
        case op::template_:
        {
            save();
            auto const text = constants[pc->wide]->to_str();
            auto result = ffi::apply_template(read(in.b), template_args(text));
            if (!result)
                panic("this isn't a template, so it can't receive <{}>", text);
            finish(in, std::move(result));
            break;
        }
        case op::template_member:
        {
            save();
            auto const text = constants[pc->wide]->to_str();
            auto result =
                template_member(read(in.b), code->names[in.c], text, in.flags & special);
            if (!result)
                panic("this isn't a template, so it can't receive <{}>", text);
            if (in.flags & temporary_b)
                regs[in.b] = nullptr;
            regs[in.a] = std::move(result);
            break;
        }
        case op::annotation:
            save();
            regs[in.a] = obj::string(annotation_text(read(in.b)->to_str()));
            break;
        case op::zero_value:
            save();
            finish(in, zero_value(read(in.b)->to_str()));
            break;
        case op::name_or_text:
        {
            auto const &v = read(in.b);
            bool const use = v.is(object_kind::string) ||
                             (in.flags & special && v.is(object_kind::array));
            finish(in, use ? v : obj::string(code->names[in.c].str()));
            break;
        }
        case op::directive:
        {
            save();
            auto const &expr = *code->directives[pc->wide];
            regs[in.a] = run_directive(expr, make_args(regs + in.b, in.c));
            break;
        }

        /**** structs ****/
        case op::struct_begin:
        {
            save();
            auto const &expr = *code->structs[pc->wide];
            auto b = begin_struct(
                expr, read(in.b)->to_str(), in.c == no_register ? nullptr : read(in.c));
            finish(in, obj::make_object<obj::owner_object>(std::move(b)));
            break;
        }
        case op::struct_method:
        {
            auto &type = *builder(in.a).type;
            auto &fn = static_cast<obj::function_object &>(*regs[in.b]).fn;
            fn.owner = &type;
            type.methods.set(fn.name, std::move(regs[in.b]));
            break;
        }
        case op::struct_static:
            builder(in.a).type->static_properties.set(read(in.b)->to_str(),
                                                      take(in.c, in.flags & temporary_c));
            finish(in, nullptr);
            break;
        case op::struct_field:
            save();
            add_field(builder(in.a),
                      read(in.b)->to_str(),
                      in.c == no_register ? nullptr : read(in.c));
            finish(in, nullptr);
            break;
        case op::struct_default:
        {
            auto &field = builder(in.a).type->fields.back();
            field.default_value = take(in.b, in.flags & temporary_b);
            field.computed = in.flags & special;
            break;
        }
        case op::struct_end:
            save();
            regs[in.a] = end_struct(builder(in.a));
            break;

        /**** references ****/
        case op::ref_cell:
        case op::ref_capture:
        {
            auto result = address_of(read(in.c));
            if (!result)
                result = reference_to(in.code == op::ref_cell ? cell_of(regs[in.b])
                                                              : frames.back().captures[in.b]);
            finish(in, std::move(result));
            break;
        }
        case op::ref_global:
        case op::ref_value:
        {
            save();
            bool const global = in.code == op::ref_global;
            auto result = address_of(read(global ? in.c : in.b));
            if (!result && global)
                result = reference_to_global(frames.back().env, code->names[in.b]);
            if (!result)
                panic("& only works on variables, fields, elements and structs with typed fields");
            if (global)
                regs[in.c] = nullptr;
            else if (in.flags & temporary_b)
                regs[in.b] = nullptr;
            regs[in.a] = std::move(result);
            break;
        }
        case op::ref_member:
        {
            save();
            auto result = address_of(read(in.c));
            if (!result)
                result = reference_to_member(read(in.b), code->names[pc->a]);
            finish(in, std::move(result));
            break;
        }
        case op::ref_index:
        {
            save();
            auto result = address_of(regs[pc->a]);
            if (!result)
                result = reference_to_index(read(in.b), read(in.c));
            regs[pc->a] = nullptr;
            finish(in, std::move(result));
            break;
        }
        }
    }
#undef KPP_NUMBERS
#undef KPP_INTEGERS
#undef KPP_COMPARE_JUMP
}

} // namespace kpp
