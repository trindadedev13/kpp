/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#pragma once

#include "assembler.hpp"

namespace kpp::jit
{

enum class reg : std::uint8_t
{
    rax,
    rcx,
    rdx,
    rbx,
    rsp,
    rbp,
    rsi,
    rdi,
    r8,
    r9,
    r10,
    r11,
    r12,
    r13,
    r14,
    r15,
};
/** xmm0 to xmm15 */
enum class freg : std::uint8_t
{
};

/** used inside of an instruction. `remainder` needs the division in the first and third ones */
constexpr reg t0 = reg::rax, t1 = reg::rcx, t2 = reg::rdx, t3 = reg::rsi;
constexpr freg f0{0}, f1{1};
/** the registers of the function, and interpreter::state */
constexpr reg values = reg::rbx, state = reg::r12;
/** temporary values that weren't written yet */
constexpr reg pool[] = {reg::r8, reg::r9, reg::r10, reg::r11};
constexpr freg fpool[] = {freg{2}, freg{3}, freg{4}, freg{5}, freg{6}, freg{7}};
/** variables that stay in a register. C++ keeps these ones, but not the xmm */
constexpr reg pins[] = {reg::rbp, reg::r13, reg::r14, reg::r15};
constexpr freg fpins[] = {
    freg{8}, freg{9}, freg{10}, freg{11}, freg{12}, freg{13}, freg{14}, freg{15}};

struct assembler : code_buffer
{
    /**** moving ****/
    void mov(reg to, reg from)
    {
        if (to != from)
            rr(true, 0x8b, to, from);
    }
    void fmov(freg to, freg from)
    {
        if (to != from)
            sse(0, 0x28, n(to), n(from)); // movaps
    }
    void imm(reg to, std::uint64_t v)
    {
        if (v == 0)
            rr(false, 0x33, to, to);
        else if (v <= 0xffffffffu)
        {
            rex(false, 0, 0, n(to));
            u8(0xb8 + (n(to) & 7));
            u32(static_cast<std::uint32_t>(v));
        }
        else
        {
            rex(true, 0, 0, n(to));
            u8(0xb8 + (n(to) & 7));
            u64(v);
        }
    }
    void load64(reg to, reg base, int off)
    {
        mem(true, 0x8b, n(to), base, off);
    }
    void load32(reg to, reg base, int off)
    {
        mem(false, 0x8b, n(to), base, off);
    }
    void load16(reg to, reg base, int off)
    {
        mem(false, 0x0fb7, n(to), base, off);
    }
    void load8(reg to, reg base, int off)
    {
        mem(false, 0x0fb6, n(to), base, off);
    }
    void store64(reg base, int off, reg v)
    {
        mem(true, 0x89, n(v), base, off);
    }
    void store32(reg base, int off, reg v)
    {
        mem(false, 0x89, n(v), base, off);
    }
    void store8(reg base, int off, reg v)
    {
        mem(false, 0x88, n(v), base, off, true);
    }
    void store8(reg base, int off, int v)
    {
        mem(false, 0xc6, 0, base, off);
        u8(static_cast<unsigned>(v) & 0xff);
    }
    void store16(reg base, int off, int v)
    {
        u8(0x66);
        mem(false, 0xc7, 0, base, off);
        u8(static_cast<unsigned>(v) & 0xff);
        u8(static_cast<unsigned>(v) >> 8 & 0xff);
    }
    void store64(reg base, int off, std::uint64_t v)
    {
        if (v <= 0x7fffffffu)
        {
            mem(true, 0xc7, 0, base, off);
            u32(static_cast<std::uint32_t>(v));
            return;
        }
        imm(tmp, v);
        store64(base, off, tmp);
    }
    void fload(freg to, reg base, int off)
    {
        u8(0xf2);
        mem(false, 0x0f10, n(to), base, off);
    }
    void fstore(reg base, int off, freg v)
    {
        u8(0xf2);
        mem(false, 0x0f11, n(v), base, off);
    }
    void fmov(freg to, reg from)
    {
        u8(0x66);
        rex(true, n(to), 0, n(from));
        u8(0x0f);
        u8(0x6e);
        modrm(3, n(to), n(from));
    }

    /**** integers ****/
    void op(alu o, bool wide, reg to, reg a, reg b)
    {
        static constexpr int codes[] = {0x03, 0x2b, 0x23, 0x0b, 0x33};
        if (to == b && to != a)
        {
            mov(tmp, b);
            b = tmp;
        }
        mov(to, a);
        rr(wide, codes[static_cast<int>(o)], to, b);
    }
    void op(alu o, bool wide, reg to, reg a, int v)
    {
        mov(to, a);
        static constexpr int codes[] = {0, 5, 4, 1, 6};
        immediate(wide, codes[static_cast<int>(o)], to, v);
    }
    void mul(bool wide, reg to, reg a, reg b)
    {
        if (to == b)
            std::swap(a, b);
        if (to != a)
            mov(to, a);
        rr(wide, 0x0faf, to, b);
    }
    /** the last add, sub or mul of 32 bits didn't fit */
    void jump_overflow(label l)
    {
        jcc(0x0, l);
    }
    /** they check the overflow, and keep `a` and `b` */
    void add32(reg to, reg a, reg b)
    {
        op(alu::add, false, to, a, b);
    }
    void sub32(reg to, reg a, reg b)
    {
        op(alu::sub, false, to, a, b);
    }
    void add32(reg to, reg a, int v)
    {
        op(alu::add, false, to, a, v);
    }
    void mul32(reg to, reg a, reg b)
    {
        mul(false, to, a, b);
    }
    /** quotient in t0, remainder in t2. Changes `a` if it's t0; `b` can't be t0 or t2 */
    void divide(bool wide, reg a, reg b, bool)
    {
        mov(t0, a);
        rex(wide, 0, 0, 0);
        u8(0x99);
        rex(wide, 0, 0, n(b));
        u8(0xf7);
        modrm(3, 7, n(b));
    }
    void extend(reg to, reg from)
    {
        rr(true, 0x63, to, from);
    }
    void shift_left(reg r, int by)
    {
        shift(4, r, by);
    }
    void shift_right(reg r, int by)
    {
        shift(7, r, by);
    }
    void cmp(bool wide, reg a, reg b)
    {
        rr(wide, 0x3b, a, b);
    }
    void cmp(bool wide, reg a, int v)
    {
        if (v == 0)
            rr(wide, 0x85, a, a);
        else
            immediate(wide, 7, a, v);
    }
    void cmp8(reg base, int off, int v)
    {
        mem(false, 0x80, 7, base, off);
        u8(static_cast<unsigned>(v) & 0xff);
    }
    void cmp64(reg a, reg base, int off)
    {
        mem(true, 0x3b, n(a), base, off);
    }
    void set(reg to, cond c)
    {
        rex_byte(0, n(to));
        u8(0x0f);
        u8(0x90 + code(c));
        modrm(3, 0, n(to));
        rex_byte(n(to), n(to));
        u8(0x0f);
        u8(0xb6);
        modrm(3, n(to), n(to));
    }
    void increment32(reg base, int off)
    {
        mem(false, 0xff, 0, base, off);
    }
    /** and jumps if it isn't zero */
    void decrement32(reg base, int off, label not_zero)
    {
        mem(false, 0xff, 1, base, off);
        jcc(0x5, not_zero);
    }

    /**** doubles ****/
    void fadd(freg to, freg a, freg b)
    {
        arithmetic(0x58, to, a, b, true);
    }
    void fsub(freg to, freg a, freg b)
    {
        arithmetic(0x5c, to, a, b, false);
    }
    void fmul(freg to, freg a, freg b)
    {
        arithmetic(0x59, to, a, b, true);
    }
    void fdiv(freg to, freg a, freg b)
    {
        arithmetic(0x5e, to, a, b, false);
    }
    void to_double(freg to, reg from, bool wide)
    {
        sse(0, 0x57, n(to), n(to)); // the instruction keeps the other half, which is slow
        u8(0xf2);
        rex(wide, n(to), 0, n(from));
        u8(0x0f);
        u8(0x2a);
        modrm(3, n(to), n(from));
    }
    /** jumps when the comparison is `expected`. Nothing is true with nan, except `ne` */
    void fjump(cond c, freg a, freg b, bool expected, label l)
    {
        if (c == cond::lt || c == cond::le)
        {
            std::swap(a, b);
            c = c == cond::lt ? cond::gt : cond::ge;
        }
        sse(0x66, 0x2e, n(a), n(b)); // ucomisd
        if (c == cond::gt)
            jcc(expected ? 0x7 : 0x6, l);
        else if (c == cond::ge)
            jcc(expected ? 0x3 : 0x2, l);
        else if ((c == cond::eq) == expected)
        {
            auto const skip = new_label();
            jcc(0xa, skip);
            jcc(0x4, l);
            bind(skip);
        }
        else
        {
            jcc(0xa, l);
            jcc(0x5, l);
        }
    }

    /**** jumps ****/
    void jump(label l)
    {
        u8(0xe9);
        reference(l);
    }
    void jump(cond c, label l)
    {
        jcc(code(c), l);
    }
    void jump(reg to)
    {
        rex(false, 0, 0, n(to));
        u8(0xff);
        modrm(3, 4, n(to));
    }
    void jump_to(void const *address)
    {
        imm(tmp, reinterpret_cast<std::uint64_t>(address));
        jump(tmp);
    }
    void call(void const *address)
    {
        imm(tmp, reinterpret_cast<std::uint64_t>(address));
        rex(false, 0, 0, n(tmp));
        u8(0xff);
        modrm(3, 2, n(tmp));
    }
    void address_of(reg to, label l)
    {
        rex(true, n(to), 0, 0);
        u8(0x8d);
        modrm(0, n(to), 5);
        reference(l);
    }

    /**** the code that connects with C++ ****/

    /** int enter(void *target, state *s, object_ref *values) */
    void enter()
    {
        for (auto r : saved)
            push(r);
        op(alu::sub, true, reg::rsp, reg::rsp, 8);
        mov(state, reg::rsi);
        mov(values, reg::rdx);
        jump(reg::rdi);
    }
    /** returns t0 */
    void leave()
    {
        op(alu::add, true, reg::rsp, reg::rsp, 8);
        for (int i = 5; i >= 0; --i)
            pop(saved[i]);
        u8(0xc3);
    }
    /** t0 = function(t3, t1, t2), keeping everything else */
    void helper(void const *function)
    {
        static constexpr reg keep[] = {
            reg::rcx, reg::rdx, reg::rsi, reg::r8, reg::r9, reg::r10, reg::r11};
        constexpr int size = 7 * 8 + 16 * 8;
        static_assert(size % 16 == 8); // the address of the call is there too
        op(alu::sub, true, reg::rsp, reg::rsp, size);
        for (int i = 0; i < 7; ++i)
            store64(reg::rsp, i * 8, keep[i]);
        for (int i = 0; i < 16; ++i)
            fstore(reg::rsp, 56 + i * 8, freg(i));
        mov(reg::rdi, t3);
        mov(reg::rsi, t1);
        imm(reg::rax, reinterpret_cast<std::uint64_t>(function));
        u8(0xff);
        u8(0xd0);
        for (int i = 0; i < 7; ++i)
            load64(keep[i], reg::rsp, i * 8);
        for (int i = 0; i < 16; ++i)
            fload(freg(i), reg::rsp, 56 + i * 8);
        op(alu::add, true, reg::rsp, reg::rsp, size);
        u8(0xc3);
    }

    /** writes the distances, when everything is in its place */
    bool finish()
    {
        for (auto const &f : m_fixups)
            put32(f.at,
                  static_cast<std::uint32_t>(m_labels[static_cast<std::size_t>(f.label)] -
                                             static_cast<std::int64_t>(f.at) - 4));
        return true;
    }

private:
    static constexpr reg tmp = reg::rdi;
    static constexpr reg saved[] = {reg::rbx, reg::rbp, reg::r12, reg::r13, reg::r14, reg::r15};

    static int n(reg r)
    {
        return static_cast<int>(r);
    }
    static int n(freg r)
    {
        return static_cast<int>(r);
    }
    static int code(cond c)
    {
        static constexpr int codes[] = {0x4, 0x5, 0xc, 0xd, 0xf, 0xe, 0x2, 0x3};
        return codes[static_cast<int>(c)];
    }
    void rex(bool wide, int r, int x, int b)
    {
        int const v = (wide ? 8 : 0) | (r > 7 ? 4 : 0) | (x > 7 ? 2 : 0) | (b > 7 ? 1 : 0);
        if (v)
            u8(static_cast<unsigned>(0x40 | v));
    }
    /** always there, so the numbers 4 to 7 are spl to dil */
    void rex_byte(int r, int b)
    {
        u8(static_cast<unsigned>(0x40 | (r > 7 ? 4 : 0) | (b > 7 ? 1 : 0)));
    }
    void opcode(int o)
    {
        if (o > 0xff)
            u8(static_cast<unsigned>(o >> 8));
        u8(static_cast<unsigned>(o & 0xff));
    }
    void modrm(int mode, int r, int m)
    {
        u8(static_cast<unsigned>(mode << 6 | (r & 7) << 3 | (m & 7)));
    }
    void rr(bool wide, int o, reg r, reg m)
    {
        rex(wide, n(r), 0, n(m));
        opcode(o);
        modrm(3, n(r), n(m));
    }
    void mem(bool wide, int o, int r, reg base, int off, bool byte = false)
    {
        if (byte)
            rex_byte(r, n(base));
        else
            rex(wide, r, 0, n(base));
        opcode(o);
        bool const small = off >= -128 && off <= 127;
        modrm(small ? 1 : 2, r, n(base));
        if ((n(base) & 7) == 4)
            u8(0x24);
        if (small)
            u8(static_cast<unsigned>(off) & 0xff);
        else
            u32(static_cast<std::uint32_t>(off));
    }
    void immediate(bool wide, int o, reg r, int v)
    {
        rex(wide, 0, 0, n(r));
        bool const small = v >= -128 && v <= 127;
        u8(small ? 0x83 : 0x81);
        modrm(3, o, n(r));
        if (small)
            u8(static_cast<unsigned>(v) & 0xff);
        else
            u32(static_cast<std::uint32_t>(v));
    }
    void shift(int o, reg r, int by)
    {
        rex(true, 0, 0, n(r));
        u8(0xc1);
        modrm(3, o, n(r));
        u8(static_cast<unsigned>(by));
    }
    void sse(int prefix, int o, int r, int m)
    {
        if (prefix)
            u8(static_cast<unsigned>(prefix));
        rex(false, r, 0, m);
        u8(0x0f);
        u8(static_cast<unsigned>(o));
        modrm(3, r, m);
    }
    void arithmetic(int o, freg to, freg a, freg b, bool commutes)
    {
        if (to == b && to != a)
        {
            if (commutes)
                std::swap(a, b);
            else
            {
                fmov(f1, b);
                b = f1;
            }
        }
        fmov(to, a);
        sse(0xf2, o, n(to), n(b));
    }
    void push(reg r)
    {
        rex(false, 0, 0, n(r));
        u8(static_cast<unsigned>(0x50 + (n(r) & 7)));
    }
    void pop(reg r)
    {
        rex(false, 0, 0, n(r));
        u8(static_cast<unsigned>(0x58 + (n(r) & 7)));
    }
    void reference(label l)
    {
        m_fixups.push_back({bytes.size(), l.id, 0});
        u32(0);
    }
    void jcc(int c, label l)
    {
        u8(0x0f);
        u8(static_cast<unsigned>(0x80 + c));
        reference(l);
    }
};

} // namespace kpp::jit
