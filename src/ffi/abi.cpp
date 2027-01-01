/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include "kpp/ffi/abi.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <optional>

#include "kpp/error.hpp"

#if defined(__APPLE__)
#    define KPP_ASM_SYM(name) "_" name
#    define KPP_ASM_FUNC(name) ".globl _" name "\n.private_extern _" name "\n_" name ":\n"
#    define KPP_ASM_END(name) ""
#else
#    define KPP_ASM_SYM(name) name
#    define KPP_ASM_FUNC(name)                                                                     \
        ".globl " name "\n.hidden " name "\n.type " name ", %function\n" name ":\n"
#    define KPP_ASM_END(name) ".size " name ", .-" name "\n"
#endif

/** how many callbacks can exist at the same time */
#define KPP_CLOSURE_COUNT 2048
#define KPP_STR2(x) #x
#define KPP_STR(x) KPP_STR2(x)
/** every thunk has this size, so its index is just a division */
#define KPP_THUNK_SIZE 16

namespace kpp::ffi
{

/** Part of an argument (or returned value), and the register or stack slot where it goes */
struct piece
{
    enum class where_kind
    {
        gpr,
        fpr,
        stack
    } where;
    std::size_t index;  // register number, or offset in the stack
    std::size_t offset; // offset inside of the value
    std::size_t size;
};

struct placement
{
    std::array<piece, 4> pieces;
    std::size_t count = 0;
    /** a pointer to a copy is passed instead of the value */
    bool indirect = false;

    void add(piece p)
    {
        pieces[count++] = p;
    }
};

struct call_plan
{
    std::vector<placement> args;
    placement ret;
    /** the caller gives the address where the returned value must be written */
    bool hidden_ret = false;
    /** x86 only: returned in the x87 stack */
    bool x87_ret = false;
    std::size_t stack_size = 0;
    std::size_t used_fprs = 0;
};

#if defined(KPP_ABI_X86_64)

constexpr std::size_t gpr_count = 6;
constexpr std::size_t fpr_size = 8;

/** filled by us, read by the assembly below. Keep the offsets in sync */
struct call_frame
{
    std::uint64_t gpr[6];     // 0
    std::uint64_t fpr[8];     // 48
    std::uint64_t fpr_used;   // 112
    void *fn;                 // 120
    void const *stack;        // 128
    std::uint64_t stack_size; // 136, in bytes, multiple of 16
    std::uint64_t ret_gpr[2]; // 144
    std::uint64_t ret_fpr[2]; // 160
    std::byte ret_x87[16];    // 176
    std::uint64_t want_x87;   // 192
};
static_assert(offsetof(call_frame, want_x87) == 192);

struct entry_frame
{
    std::uint64_t gpr[6];     // 0
    std::uint64_t fpr[8];     // 48
    std::uint64_t ret_gpr[2]; // 112
    std::uint64_t ret_fpr[2]; // 128
};
static_assert(sizeof(entry_frame) == 144);

// clang-format off
asm(
    ".text\n.p2align 4\n"
    KPP_ASM_FUNC("kpp_abi_call")
    ".cfi_startproc\n"
    "    endbr64\n"
    "    pushq %rbp\n"
    "    .cfi_def_cfa_offset 16\n"
    "    .cfi_offset %rbp, -16\n"
    "    movq %rsp, %rbp\n"
    "    .cfi_def_cfa_register %rbp\n"
    "    pushq %rbx\n"
    "    .cfi_offset %rbx, -24\n"
    "    subq $8, %rsp\n"
    "    movq %rdi, %rbx\n"
    "    movq 136(%rbx), %rcx\n"
    "    subq %rcx, %rsp\n"
    "    movq 128(%rbx), %rsi\n"
    "    movq %rsp, %rdi\n"
    "    shrq $3, %rcx\n"
    "    cld\n"
    "    rep movsq\n"
    "    movsd 48(%rbx), %xmm0\n"
    "    movsd 56(%rbx), %xmm1\n"
    "    movsd 64(%rbx), %xmm2\n"
    "    movsd 72(%rbx), %xmm3\n"
    "    movsd 80(%rbx), %xmm4\n"
    "    movsd 88(%rbx), %xmm5\n"
    "    movsd 96(%rbx), %xmm6\n"
    "    movsd 104(%rbx), %xmm7\n"
    "    movq 0(%rbx), %rdi\n"
    "    movq 8(%rbx), %rsi\n"
    "    movq 16(%rbx), %rdx\n"
    "    movq 24(%rbx), %rcx\n"
    "    movq 32(%rbx), %r8\n"
    "    movq 40(%rbx), %r9\n"
    "    movq 112(%rbx), %rax\n"
    "    call *120(%rbx)\n"
    "    movq %rax, 144(%rbx)\n"
    "    movq %rdx, 152(%rbx)\n"
    "    movsd %xmm0, 160(%rbx)\n"
    "    movsd %xmm1, 168(%rbx)\n"
    "    cmpq $0, 192(%rbx)\n"
    "    je 1f\n"
    "    fstpt 176(%rbx)\n"
    "1:  leaq -8(%rbp), %rsp\n"
    "    popq %rbx\n"
    "    popq %rbp\n"
    "    .cfi_def_cfa %rsp, 8\n"
    "    ret\n"
    ".cfi_endproc\n"
    KPP_ASM_END("kpp_abi_call")

    ".p2align 4\n"
    KPP_ASM_FUNC("kpp_abi_entry")
    ".cfi_startproc\n"
    "    pushq %rbp\n"
    "    .cfi_def_cfa_offset 16\n"
    "    .cfi_offset %rbp, -16\n"
    "    movq %rsp, %rbp\n"
    "    .cfi_def_cfa_register %rbp\n"
    "    subq $144, %rsp\n"
    "    movq %rdi, 0(%rsp)\n"
    "    movq %rsi, 8(%rsp)\n"
    "    movq %rdx, 16(%rsp)\n"
    "    movq %rcx, 24(%rsp)\n"
    "    movq %r8, 32(%rsp)\n"
    "    movq %r9, 40(%rsp)\n"
    "    movsd %xmm0, 48(%rsp)\n"
    "    movsd %xmm1, 56(%rsp)\n"
    "    movsd %xmm2, 64(%rsp)\n"
    "    movsd %xmm3, 72(%rsp)\n"
    "    movsd %xmm4, 80(%rsp)\n"
    "    movsd %xmm5, 88(%rsp)\n"
    "    movsd %xmm6, 96(%rsp)\n"
    "    movsd %xmm7, 104(%rsp)\n"
    "    movq %r11, %rdi\n"
    "    movq %rsp, %rsi\n"
    "    leaq 16(%rbp), %rdx\n"
    "    call " KPP_ASM_SYM("kpp_abi_dispatch") "\n"
    "    movq 112(%rsp), %rax\n"
    "    movq 120(%rsp), %rdx\n"
    "    movsd 128(%rsp), %xmm0\n"
    "    movsd 136(%rsp), %xmm1\n"
    "    leave\n"
    "    .cfi_def_cfa %rsp, 8\n"
    "    ret\n"
    ".cfi_endproc\n"
    KPP_ASM_END("kpp_abi_entry")

    /** r11 is free to use between the caller and the function */
    ".p2align 4\n"
    KPP_ASM_FUNC("kpp_abi_thunks")
    ".rept " KPP_STR(KPP_CLOSURE_COUNT) "\n"
    "    .p2align 4\n"
    "    endbr64\n"
    "    leaq 0(%rip), %r11\n"
    "    jmp " KPP_ASM_SYM("kpp_abi_entry") "\n"
    ".endr\n"
    "    .p2align 4\n"
    KPP_ASM_END("kpp_abi_thunks")
);
// clang-format on

/** from the start of the thunk to the address it sends */
constexpr std::size_t thunk_bias = 11;

enum class eightbyte
{
    none,
    integer,
    sse,
    memory
};

static void classify(ctype const &t, std::size_t offset, eightbyte (&classes)[2])
{
    auto merge = [&](eightbyte c)
    {
        auto &slot = classes[offset / 8];
        if (slot == eightbyte::memory || c == eightbyte::memory)
            slot = eightbyte::memory;
        else if (slot == eightbyte::integer || c == eightbyte::integer)
            slot = eightbyte::integer;
        else
            slot = c;
    };

    if (offset % t.align != 0) // packed
        return merge(eightbyte::memory);

    switch (t.kind)
    {
    case c_kind::f32:
    case c_kind::f64:
        return merge(eightbyte::sse);
    case c_kind::long_double:
        return merge(eightbyte::memory);
    case c_kind::array:
        for (std::size_t i = 0; i < t.count; ++i)
            classify(*t.elem, offset + i * t.elem->size, classes);
        return;
    case c_kind::struct_:
        for (auto const &f : t.fields)
        {
            if (f.bit_width)
            {
                /** each bit-field only touches its own bytes */
                auto first = (offset + f.offset) * 8 + f.bit_offset;
                for (auto e = first / 64; e <= (first + f.bit_width - 1) / 64; ++e)
                    classes[e] = classes[e] == eightbyte::memory ? eightbyte::memory
                                                                 : eightbyte::integer;
            }
            else
                classify(*f.type, offset + f.offset, classes);
        }
        return;
    default:
        return merge(eightbyte::integer);
    }
}

struct arg_state
{
    std::size_t gpr = 0, fpr = 0, stack = 0;
};

static void on_stack(placement &p, arg_state &s, ctype const &t)
{
    s.stack = align_up(s.stack, std::max<std::size_t>(8, t.align));
    p.add({piece::where_kind::stack, s.stack, 0, t.size});
    s.stack += align_up(t.size, 8);
}

static placement place_arg(ctype const &t, arg_state &s, bool /*variadic*/)
{
    placement p;
    if (t.is_struct() && t.by_address)
    {
        p.indirect = true;
        return p;
    }
    if (t.size == 0)
        return p;
    if (t.size > 16 || t.kind == c_kind::long_double)
    {
        on_stack(p, s, t);
        return p;
    }

    eightbyte classes[2]{};
    classify(t, 0, classes);
    std::size_t gprs = 0, fprs = 0;
    for (auto c : classes)
    {
        gprs += c == eightbyte::integer;
        fprs += c == eightbyte::sse;
    }
    if (classes[0] == eightbyte::memory || classes[1] == eightbyte::memory ||
        s.gpr + gprs > gpr_count || s.fpr + fprs > 8)
    {
        on_stack(p, s, t);
        return p;
    }
    for (std::size_t i = 0; i * 8 < t.size; ++i)
    {
        auto size = std::min<std::size_t>(8, t.size - i * 8);
        if (classes[i] == eightbyte::sse)
            p.add({piece::where_kind::fpr, s.fpr++, i * 8, size});
        else if (classes[i] == eightbyte::integer)
            p.add({piece::where_kind::gpr, s.gpr++, i * 8, size});
    }
    return p;
}

/** a long double, even if wrapped in structs, is returned in the x87 stack */
static bool is_x87(ctype const &t)
{
    if (t.kind == c_kind::array)
        return t.count == 1 && is_x87(*t.elem);
    if (t.is_struct())
        return !t.by_address && t.fields.size() == 1 && is_x87(*t.fields[0].type);
    return t.kind == c_kind::long_double;
}

static call_plan make_plan(ctype const &ret,
                           std::vector<ctype const *> const &args,
                           std::size_t fixed,
                           bool /*variadic*/)
{
    call_plan plan;
    arg_state state;

    if (is_x87(ret))
        plan.x87_ret = true;
    else if (ret.size > 0)
    {
        arg_state ret_state;
        plan.ret = place_arg(ret, ret_state, false);
        plan.hidden_ret = plan.ret.indirect || plan.ret.pieces[0].where == piece::where_kind::stack;
        if (plan.hidden_ret)
            state.gpr = 1;
    }

    for (std::size_t i = 0; i < args.size(); ++i)
    {
        auto p = place_arg(*args[i], state, i >= fixed);
        if (p.indirect)
            p = [&]
            {
                auto q = place_arg(*builtin("pointer"), state, false);
                q.indirect = true;
                return q;
            }();
        plan.args.push_back(p);
    }
    plan.stack_size = align_up(state.stack, 16);
    plan.used_fprs = state.fpr;
    return plan;
}

/** the address for the returned value goes in the first register */
static std::uint64_t &hidden_ret_slot(auto &frame)
{
    return frame.gpr[0];
}

#elif defined(KPP_ABI_AARCH64)

constexpr std::size_t gpr_count = 8;
constexpr std::size_t fpr_size = 16;

struct alignas(16) call_frame
{
    std::uint64_t gpr[8];      // 0
    std::uint64_t fpr[16];     // 64, 16 bytes each
    std::uint64_t indirect;    // 192, x8
    void *fn;                  // 200
    void const *stack;         // 208
    std::uint64_t stack_size;  // 216, in bytes, multiple of 16
    std::uint64_t ret_gpr[2];  // 224
    std::uint64_t ret_fpr[8];  // 240, 16 bytes each
};
static_assert(offsetof(call_frame, ret_fpr) == 240);

struct alignas(16) entry_frame
{
    std::uint64_t gpr[8];     // 0
    std::uint64_t fpr[16];    // 64
    std::uint64_t indirect;   // 192
    std::uint64_t padding;    // 200
    std::uint64_t ret_gpr[2]; // 208
    std::uint64_t ret_fpr[8]; // 224
};
static_assert(sizeof(entry_frame) == 288);

// clang-format off
asm(
    ".text\n.p2align 4\n"
    KPP_ASM_FUNC("kpp_abi_call")
    ".cfi_startproc\n"
    "    hint #34\n" // bti c
    "    stp x29, x30, [sp, #-32]!\n"
    "    .cfi_def_cfa_offset 32\n"
    "    .cfi_offset x29, -32\n"
    "    .cfi_offset x30, -24\n"
    "    mov x29, sp\n"
    "    .cfi_def_cfa_register x29\n"
    "    str x19, [sp, #16]\n"
    "    .cfi_offset x19, -16\n"
    "    mov x19, x0\n"
    "    ldp x9, x10, [x19, #208]\n"
    "    sub sp, sp, x10\n"
    "    mov x11, sp\n"
    "1:  cbz x10, 2f\n"
    "    ldp x12, x13, [x9], #16\n"
    "    stp x12, x13, [x11], #16\n"
    "    sub x10, x10, #16\n"
    "    b 1b\n"
    "2:  ldp q0, q1, [x19, #64]\n"
    "    ldp q2, q3, [x19, #96]\n"
    "    ldp q4, q5, [x19, #128]\n"
    "    ldp q6, q7, [x19, #160]\n"
    "    ldp x0, x1, [x19, #0]\n"
    "    ldp x2, x3, [x19, #16]\n"
    "    ldp x4, x5, [x19, #32]\n"
    "    ldp x6, x7, [x19, #48]\n"
    "    ldp x8, x16, [x19, #192]\n"
    "    blr x16\n"
    "    stp x0, x1, [x19, #224]\n"
    "    stp q0, q1, [x19, #240]\n"
    "    stp q2, q3, [x19, #272]\n"
    "    mov sp, x29\n"
    "    ldr x19, [sp, #16]\n"
    "    ldp x29, x30, [sp], #32\n"
    "    .cfi_def_cfa sp, 0\n"
    "    ret\n"
    ".cfi_endproc\n"
    KPP_ASM_END("kpp_abi_call")

    ".p2align 4\n"
    KPP_ASM_FUNC("kpp_abi_entry")
    ".cfi_startproc\n"
    "    stp x29, x30, [sp, #-16]!\n"
    "    .cfi_def_cfa_offset 16\n"
    "    .cfi_offset x29, -16\n"
    "    .cfi_offset x30, -8\n"
    "    mov x29, sp\n"
    "    .cfi_def_cfa_register x29\n"
    "    sub sp, sp, #288\n"
    "    stp x0, x1, [sp, #0]\n"
    "    stp x2, x3, [sp, #16]\n"
    "    stp x4, x5, [sp, #32]\n"
    "    stp x6, x7, [sp, #48]\n"
    "    stp q0, q1, [sp, #64]\n"
    "    stp q2, q3, [sp, #96]\n"
    "    stp q4, q5, [sp, #128]\n"
    "    stp q6, q7, [sp, #160]\n"
    "    str x8, [sp, #192]\n"
    "    mov x0, x16\n"
    "    mov x1, sp\n"
    "    add x2, x29, #16\n"
    "    bl " KPP_ASM_SYM("kpp_abi_dispatch") "\n"
    "    ldp x0, x1, [sp, #208]\n"
    "    ldp q0, q1, [sp, #224]\n"
    "    ldp q2, q3, [sp, #256]\n"
    "    mov sp, x29\n"
    "    ldp x29, x30, [sp], #16\n"
    "    .cfi_def_cfa sp, 0\n"
    "    ret\n"
    ".cfi_endproc\n"
    KPP_ASM_END("kpp_abi_entry")

    /** x16 is free to use between the caller and the function */
    ".p2align 4\n"
    KPP_ASM_FUNC("kpp_abi_thunks")
    ".rept " KPP_STR(KPP_CLOSURE_COUNT) "\n"
    "    hint #34\n"
    "    adr x16, .\n"
    "    b " KPP_ASM_SYM("kpp_abi_entry") "\n"
    "    nop\n"
    ".endr\n"
    KPP_ASM_END("kpp_abi_thunks")
);
// clang-format on

constexpr std::size_t thunk_bias = 4;

struct arg_state
{
    std::size_t gpr = 0, fpr = 0, stack = 0;
};

/** structs made of up to 4 floats of the same type go in the float registers */
static bool homogeneous_floats(ctype const &t, c_kind &base, std::size_t &count)
{
    if (t.is_floating())
    {
        if (count && base != t.kind)
            return false;
        base = t.kind;
        count++;
        return count <= 4;
    }
    if (t.kind == c_kind::array)
    {
        for (std::size_t i = 0; i < t.count; ++i)
            if (!homogeneous_floats(*t.elem, base, count))
                return false;
        return true;
    }
    if (!t.is_struct())
        return false;
    std::size_t const start = count;
    std::size_t biggest = count;
    for (auto const &f : t.fields)
    {
        if (t.is_union)
            count = start;
        if (f.bit_width || !homogeneous_floats(*f.type, base, count))
            return false;
        biggest = std::max(biggest, count);
    }
    count = biggest;
    return true;
}

static void on_stack(placement &p, arg_state &s, ctype const &t, std::size_t natural_align)
{
#    if defined(__APPLE__)
    bool const pack = !t.is_struct() || natural_align;
    std::size_t const align = pack && natural_align ? natural_align : pack ? t.align : 8;
#    else
    (void)natural_align;
    bool const pack = false;
    std::size_t const align = std::max<std::size_t>(8, std::min<std::size_t>(16, t.align));
#    endif
    s.stack = align_up(s.stack, align);
    p.add({piece::where_kind::stack, s.stack, 0, t.size});
    s.stack += pack ? t.size : align_up(t.size, 8);
}

static placement place_arg(ctype const &t, arg_state &s, bool variadic)
{
    placement p;
    if (t.is_struct() && t.by_address)
    {
        p.indirect = true;
        return p;
    }
    if (t.size == 0)
        return p;

    c_kind base{};
    std::size_t floats = 0;
    bool const hfa = homogeneous_floats(t, base, floats) && floats > 0;

    if (!hfa && t.size > 16)
    {
        p.indirect = true;
        return p;
    }

#    if defined(__APPLE__)
    /** Apple passes all the variadic arguments in the stack */
    if (variadic)
    {
        s.stack = align_up(s.stack, std::max<std::size_t>(8, t.align));
        p.add({piece::where_kind::stack, s.stack, 0, t.size});
        s.stack += align_up(t.size, 8);
        return p;
    }
#    else
    (void)variadic;
#    endif

    if (hfa)
    {
        std::size_t const size = t.size / floats;
        if (s.fpr + floats <= 8)
        {
            for (std::size_t i = 0; i < floats; ++i)
                p.add({piece::where_kind::fpr, s.fpr++, i * size, size});
            return p;
        }
        s.fpr = 8;
        on_stack(p, s, t, size);
        return p;
    }

    std::size_t const regs = (t.size + 7) / 8;
    if (t.align == 16)
        s.gpr = align_up(s.gpr, 2);
    if (s.gpr + regs <= gpr_count)
    {
        for (std::size_t i = 0; i < regs; ++i)
            p.add({piece::where_kind::gpr,
                   s.gpr++,
                   i * 8,
                   std::min<std::size_t>(8, t.size - i * 8)});
        return p;
    }
    s.gpr = gpr_count;
    on_stack(p, s, t, 0);
    return p;
}

static call_plan make_plan(ctype const &ret,
                           std::vector<ctype const *> const &args,
                           std::size_t fixed,
                           bool /*variadic*/)
{
    call_plan plan;
    arg_state state;

    if (ret.size > 0)
    {
        arg_state ret_state;
        plan.ret = place_arg(ret, ret_state, false);
        plan.hidden_ret = plan.ret.indirect;
    }

    for (std::size_t i = 0; i < args.size(); ++i)
    {
        auto p = place_arg(*args[i], state, i >= fixed);
        if (p.indirect)
        {
            p = place_arg(*builtin("pointer"), state, i >= fixed);
            p.indirect = true;
        }
        plan.args.push_back(p);
    }
    plan.stack_size = align_up(state.stack, 16);
    return plan;
}

static std::uint64_t &hidden_ret_slot(auto &frame)
{
    return frame.indirect;
}

#endif

#if defined(KPP_ABI_X86_64) || defined(KPP_ABI_AARCH64)

bool returned_by_address(ctype const &type)
{
    return make_plan(type, {}, 0, false).hidden_ret;
}

extern "C" void kpp_abi_call(call_frame *);
extern "C" char const kpp_abi_thunks[];
extern "C" __attribute__((used, visibility("hidden"))) void
kpp_abi_dispatch(std::uintptr_t, entry_frame *, std::byte *);

/** small integers fill the entire register, like the compilers do */
static std::uint64_t widen(ctype const &t, void const *src, std::size_t size)
{
    auto read = [&]<typename T>(T)
    {
        T v;
        std::memcpy(&v, src, sizeof v);
        return v;
    };
    switch (t.kind)
    {
    case c_kind::i8:
        return static_cast<std::uint64_t>(std::int64_t{read(std::int8_t{})});
    case c_kind::i16:
        return static_cast<std::uint64_t>(std::int64_t{read(std::int16_t{})});
    case c_kind::i32:
        return static_cast<std::uint64_t>(std::int64_t{read(std::int32_t{})});
    default:
    {
        std::uint64_t v = 0;
        std::memcpy(&v, src, size);
        return v;
    }
    }
}

void call(void *fn,
          ctype const &ret_type,
          std::vector<ctype const *> const &args,
          std::size_t fixed,
          bool variadic,
          void *const *values,
          void *ret)
{
    auto plan = make_plan(ret_type, args, fixed, variadic);

    call_frame frame{};
    frame.fn = fn;
    std::vector<std::uint64_t> stack(plan.stack_size / 8);
    auto *stack_bytes = reinterpret_cast<std::byte *>(stack.data());

    for (std::size_t i = 0; i < args.size(); ++i)
    {
        auto const &p = plan.args[i];
        ctype const &type = p.indirect ? *builtin("pointer") : *args[i];
        void const *address = values[i];
        auto const *src = static_cast<std::byte const *>(
            p.indirect ? static_cast<void const *>(&address) : values[i]);

        for (std::size_t n = 0; n < p.count; ++n)
        {
            auto const &piece = p.pieces[n];
            switch (piece.where)
            {
            case piece::where_kind::gpr:
                frame.gpr[piece.index] = widen(type, src + piece.offset, piece.size);
                break;
            case piece::where_kind::fpr:
                std::memcpy(reinterpret_cast<std::byte *>(frame.fpr) + piece.index * fpr_size,
                            src + piece.offset,
                            piece.size);
                break;
            case piece::where_kind::stack:
                if (type.is_integer() && type.size < 4)
                {
                    /** callees may read the whole int */
                    auto v = widen(type, src, piece.size);
#    if defined(__APPLE__) && defined(__aarch64__)
                    std::memcpy(stack_bytes + piece.index, &v, piece.size);
#    else
                    std::memcpy(stack_bytes + piece.index, &v, 8);
#    endif
                }
                else
                    std::memcpy(stack_bytes + piece.index, src + piece.offset, piece.size);
                break;
            }
        }
    }

    if (plan.hidden_ret)
        hidden_ret_slot(frame) = reinterpret_cast<std::uint64_t>(ret);
    frame.stack = stack.data();
    frame.stack_size = plan.stack_size;
#    if defined(KPP_ABI_X86_64)
    frame.fpr_used = plan.used_fprs;
    frame.want_x87 = plan.x87_ret;
#    endif

    kpp_abi_call(&frame);

    if (plan.hidden_ret || ret_type.size == 0)
        return;
#    if defined(KPP_ABI_X86_64)
    if (plan.x87_ret)
    {
        std::memcpy(ret, frame.ret_x87, sizeof(long double));
        return;
    }
#    endif
    for (std::size_t n = 0; n < plan.ret.count; ++n)
    {
        auto const &piece = plan.ret.pieces[n];
        auto const *src = piece.where == piece::where_kind::gpr
                              ? reinterpret_cast<std::byte *>(&frame.ret_gpr[piece.index])
                              : reinterpret_cast<std::byte *>(frame.ret_fpr) +
                                    piece.index * fpr_size;
        std::memcpy(static_cast<std::byte *>(ret) + piece.offset, src, piece.size);
    }
}

struct closure_data
{
    std::shared_ptr<signature> sig;
    call_plan plan;
    closure::handler fn;
};

struct closure_pool
{
    std::mutex mutex;
    std::array<std::shared_ptr<closure_data>, KPP_CLOSURE_COUNT> slots;
    /** the next search starts here, so a freed callback isn't immediately replaced by another */
    std::size_t next = 0;
};

static closure_pool &pool()
{
    /** never destroyed: C may still call a function while the process is exiting */
    static auto *p = new closure_pool;
    return *p;
}

closure::closure(std::shared_ptr<signature> sig, handler fn)
{
    std::vector<ctype const *> args;
    for (auto const &p : sig->params)
        args.push_back(p.get());
    if (sig->variadic)
        panic("callbacks can't be variadic");

    auto data = std::make_shared<closure_data>();
    data->plan = make_plan(*sig->ret, args, args.size(), false);
    if (data->plan.x87_ret)
        panic("callbacks can't return long double");
    data->sig = std::move(sig);
    data->fn = std::move(fn);

    auto &p = pool();
    std::lock_guard lock{p.mutex};
    for (std::size_t n = 0; n < KPP_CLOSURE_COUNT; ++n)
    {
        auto i = (p.next + n) % KPP_CLOSURE_COUNT;
        if (p.slots[i])
            continue;
        p.slots[i] = std::move(data);
        p.next = i + 1;
        m_slot = i;
        m_code = const_cast<char *>(kpp_abi_thunks + i * KPP_THUNK_SIZE);
        return;
    }
    panic("too many C callbacks alive ({})", KPP_CLOSURE_COUNT);
}

closure::~closure()
{
    std::shared_ptr<closure_data> data;
    auto &p = pool();
    std::lock_guard lock{p.mutex};
    data.swap(p.slots[m_slot]);
}

extern "C" void kpp_abi_dispatch(std::uintptr_t where, entry_frame *frame, std::byte *stack)
{
    auto slot =
        (where - thunk_bias - reinterpret_cast<std::uintptr_t>(kpp_abi_thunks)) / KPP_THUNK_SIZE;
    std::shared_ptr<closure_data> data;
    {
        auto &p = pool();
        std::lock_guard lock{p.mutex};
        data = p.slots[slot];
    }
    if (!data)
    {
        std::fputs("kpp: C called a callback whose function was already freed.\n"
                   "     Keep the function in a variable while C can still call it.\n",
                   stderr);
        std::abort();
    }

    auto const &sig = *data->sig;
    auto const &plan = data->plan;

    /** each argument is gathered in its own aligned slots */
    std::size_t total = 0;
    for (auto const &t : sig.params)
        total += align_up(std::max<std::size_t>(t->size, 1), 16);
    std::vector<memory_block> storage(total / sizeof(memory_block) + 1);
    auto *next = reinterpret_cast<std::byte *>(storage.data());
    std::vector<void *> values;

    for (std::size_t i = 0; i < sig.params.size(); ++i)
    {
        auto *dst = next;
        next += align_up(std::max<std::size_t>(sig.params[i]->size, 1), 16);
        auto const &p = plan.args[i];
        for (std::size_t n = 0; n < p.count; ++n)
        {
            auto const &piece = p.pieces[n];
            std::byte const *src = nullptr;
            switch (piece.where)
            {
            case piece::where_kind::gpr:
                src = reinterpret_cast<std::byte *>(&frame->gpr[piece.index]);
                break;
            case piece::where_kind::fpr:
                src = reinterpret_cast<std::byte *>(frame->fpr) + piece.index * fpr_size;
                break;
            case piece::where_kind::stack:
                src = stack + piece.index;
                break;
            }
            std::memcpy(dst + piece.offset, src, piece.size);
        }
        if (p.indirect)
        {
            void *address;
            std::memcpy(&address, dst, sizeof address);
            values.push_back(address);
        }
        else
            values.push_back(dst);
    }

    auto const &ret_type = *sig.ret;
    std::vector<memory_block> ret_storage(ret_type.size / sizeof(memory_block) + 1);
    void *ret = ret_storage.data();
    auto const hidden = hidden_ret_slot(*frame);
    if (plan.hidden_ret)
    {
        ret = reinterpret_cast<void *>(hidden);
        std::memset(ret, 0, ret_type.size);
    }

    data->fn(values.data(), ret);

    std::memset(frame->ret_gpr, 0, sizeof frame->ret_gpr);
    std::memset(frame->ret_fpr, 0, sizeof frame->ret_fpr);
    if (plan.hidden_ret)
    {
        frame->ret_gpr[0] = hidden;
        return;
    }
    for (std::size_t n = 0; n < plan.ret.count; ++n)
    {
        auto const &piece = plan.ret.pieces[n];
        auto const *src = static_cast<std::byte const *>(ret) + piece.offset;
        if (piece.where == piece::where_kind::gpr)
            frame->ret_gpr[piece.index] = widen(ret_type, src, piece.size);
        else
            std::memcpy(reinterpret_cast<std::byte *>(frame->ret_fpr) + piece.index * fpr_size,
                        src,
                        piece.size);
    }
}

#else

bool returned_by_address(ctype const &)
{
    return false;
}

void call(void *,
          ctype const &,
          std::vector<ctype const *> const &,
          std::size_t,
          bool,
          void *const *,
          void *)
{
    panic("calling C functions isn't supported on this architecture yet");
}

closure::closure(std::shared_ptr<signature>, handler)
{
    panic("C callbacks aren't supported on this architecture yet");
}

closure::~closure() = default;

#endif

} // namespace kpp::ffi
