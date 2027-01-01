/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#pragma once

#include "assembler.hpp"

namespace kpp::jit
{

/** x0 to x30, and 31 is sp or zero */
enum class reg : std::uint8_t
{
};
/** d0 to d31 */
enum class freg : std::uint8_t
{
};

/** used inside of an instruction */
constexpr reg t0{0}, t1{1}, t2{2}, t3{3};
constexpr freg f0{0}, f1{1};
/** the registers of the function, and interpreter::state */
constexpr reg values{19}, state{20};
/** temporary values that weren't written yet */
constexpr reg pool[] = {reg{9}, reg{10}, reg{11}, reg{12}, reg{13}, reg{14}};
constexpr freg fpool[] = {freg{2}, freg{3}, freg{4}, freg{5}, freg{6}, freg{7}};
/** variables that stay in a register. C++ keeps all of them */
constexpr reg pins[] = {reg{21}, reg{22}, reg{23}, reg{24}, reg{25}, reg{26}, reg{27}, reg{28}};
constexpr freg fpins[] = {
    freg{8}, freg{9}, freg{10}, freg{11}, freg{12}, freg{13}, freg{14}, freg{15}};

struct assembler : code_buffer
{
    /**** moving ****/
    void mov(reg to, reg from)
    {
        if (to != from)
            put(0xaa0003e0u | n(from) << 16 | n(to));
    }
    void fmov(freg to, freg from)
    {
        if (to != from)
            put(0x1e604000u | n(from) << 5 | n(to));
    }
    void imm(reg to, std::uint64_t v)
    {
        put(0xd2800000u | (v & 0xffff) << 5 | n(to)); // movz
        for (unsigned i = 1; i < 4; ++i)
            if (auto const part = v >> (i * 16) & 0xffff)
                put(0xf2800000u | i << 21 | part << 5 | n(to)); // movk
    }
    void load64(reg to, reg base, int off)
    {
        mem(0xf9400000u, 0xf8400000u, 3, n(to), base, off);
    }
    void load32(reg to, reg base, int off)
    {
        mem(0xb9400000u, 0xb8400000u, 2, n(to), base, off);
    }
    void load16(reg to, reg base, int off)
    {
        mem(0x79400000u, 0x78400000u, 1, n(to), base, off);
    }
    void load8(reg to, reg base, int off)
    {
        mem(0x39400000u, 0x38400000u, 0, n(to), base, off);
    }
    void store64(reg base, int off, reg v)
    {
        mem(0xf9000000u, 0xf8000000u, 3, n(v), base, off);
    }
    void store32(reg base, int off, reg v)
    {
        mem(0xb9000000u, 0xb8000000u, 2, n(v), base, off);
    }
    void store8(reg base, int off, reg v)
    {
        mem(0x39000000u, 0x38000000u, 0, n(v), base, off);
    }
    void store8(reg base, int off, int v)
    {
        store8(base, off, constant(static_cast<std::uint64_t>(v) & 0xff));
    }
    void store16(reg base, int off, int v)
    {
        auto const r = constant(static_cast<std::uint64_t>(v) & 0xffff);
        mem(0x79000000u, 0x78000000u, 1, n(r), base, off);
    }
    void store64(reg base, int off, std::uint64_t v)
    {
        store64(base, off, constant(v));
    }
    void fload(freg to, reg base, int off)
    {
        mem(0xfd400000u, 0xfc400000u, 3, n(to), base, off);
    }
    void fstore(reg base, int off, freg v)
    {
        mem(0xfd000000u, 0xfc000000u, 3, n(v), base, off);
    }
    void fmov(freg to, reg from)
    {
        put(0x9e670000u | n(from) << 5 | n(to));
    }

    /**** integers ****/
    void op(alu o, bool wide, reg to, reg a, reg b)
    {
        /** sp can't be used here */
        static constexpr std::uint32_t codes[] = {
            0x0b000000u, 0x4b000000u, 0x0a000000u, 0x2a000000u, 0x4a000000u};
        three(codes[static_cast<int>(o)], wide, to, a, b);
    }
    void op(alu o, bool wide, reg to, reg a, int v)
    {
        if (o == alu::add || o == alu::sub)
        {
            bool const negative = v < 0;
            auto const size =
                negative ? 0u - static_cast<std::uint32_t>(v) : static_cast<std::uint32_t>(v);
            if (size < 4096)
            {
                bool const subtract = (o == alu::sub) != negative;
                put((subtract ? 0x51000000u : 0x11000000u) | width(wide) | size << 10 | n(a) << 5 |
                    n(to));
                return;
            }
        }
        op(o, wide, to, a, constant(static_cast<std::uint64_t>(static_cast<std::int64_t>(v))));
    }
    void mul(bool wide, reg to, reg a, reg b)
    {
        three(0x1b007c00u, wide, to, a, b);
    }
    /** the last add32, sub32 or mul32 didn't fit */
    void jump_overflow(label l)
    {
        branch(m_multiplied ? 0x1 : 0x6, l);
        m_multiplied = false;
    }
    /** they check the overflow, and keep `a` and `b` */
    void add32(reg to, reg a, reg b)
    {
        three(0x2b000000u, false, to, a, b);
    }
    void sub32(reg to, reg a, reg b)
    {
        three(0x6b000000u, false, to, a, b);
    }
    void add32(reg to, reg a, int v)
    {
        if (v >= 0 && v < 4096)
            put(0x31000000u | static_cast<std::uint32_t>(v) << 10 | n(a) << 5 | n(to));
        else if (v < 0 && v > -4096)
            put(0x71000000u | static_cast<std::uint32_t>(-v) << 10 | n(a) << 5 | n(to));
        else
            add32(to, a, constant(static_cast<std::uint32_t>(v)));
    }
    void mul32(reg to, reg a, reg b)
    {
        put(0x9b207c00u | n(b) << 16 | n(a) << 5 | n(to)); // smull
        put(0xeb20c000u | n(to) << 16 | n(to) << 5 | 31u); // cmp to, to, sxtw
        m_multiplied = true;
    }
    /** quotient in t0, remainder in t2. `b` can't be t0 or t2 */
    void divide(bool wide, reg a, reg b, bool remainder)
    {
        if (remainder)
        {
            three(0x1ac00c00u, wide, tmp, a, b);
            put(0x1b008000u | width(wide) | n(b) << 16 | n(a) << 10 | n(tmp) << 5 | n(t2)); // msub
        }
        else
            three(0x1ac00c00u, wide, t0, a, b);
    }
    void extend(reg to, reg from)
    {
        put(0x93407c00u | n(from) << 5 | n(to));
    }
    void shift_left(reg r, int by)
    {
        auto const s = static_cast<std::uint32_t>(by);
        put(0xd3400000u | (64 - s) % 64 << 16 | (63 - s) << 10 | n(r) << 5 | n(r));
    }
    void shift_right(reg r, int by)
    {
        put(0x9340fc00u | static_cast<std::uint32_t>(by) << 16 | n(r) << 5 | n(r));
    }
    void cmp(bool wide, reg a, reg b)
    {
        three(0x6b000000u, wide, reg{31}, a, b);
    }
    void cmp(bool wide, reg a, int v)
    {
        if (v >= 0 && v < 4096)
            put(0x7100001fu | width(wide) | static_cast<std::uint32_t>(v) << 10 | n(a) << 5);
        else if (v < 0 && v > -4096)
            put(0x3100001fu | width(wide) | static_cast<std::uint32_t>(-v) << 10 | n(a) << 5);
        else
            cmp(wide, a, constant(static_cast<std::uint64_t>(static_cast<std::int64_t>(v))));
    }
    void cmp8(reg base, int off, int v)
    {
        load8(tmp, base, off);
        cmp(false, tmp, v);
    }
    void cmp64(reg a, reg base, int off)
    {
        load64(tmp, base, off);
        cmp(true, a, tmp);
    }
    void set(reg to, cond c)
    {
        put(0x1a9f07e0u | (code(c) ^ 1) << 12 | n(to)); // cset
    }
    void increment32(reg base, int off)
    {
        load32(tmp, base, off);
        op(alu::add, false, tmp, tmp, 1);
        store32(base, off, tmp);
    }
    /** and jumps if it isn't zero */
    void decrement32(reg base, int off, label not_zero)
    {
        load32(tmp, base, off);
        put(0x71000400u | n(tmp) << 5 | n(tmp)); // subs
        store32(base, off, tmp);
        branch(0x1, not_zero);
    }

    /**** doubles ****/
    void fadd(freg to, freg a, freg b)
    {
        put(0x1e602800u | n(b) << 16 | n(a) << 5 | n(to));
    }
    void fsub(freg to, freg a, freg b)
    {
        put(0x1e603800u | n(b) << 16 | n(a) << 5 | n(to));
    }
    void fmul(freg to, freg a, freg b)
    {
        put(0x1e600800u | n(b) << 16 | n(a) << 5 | n(to));
    }
    void fdiv(freg to, freg a, freg b)
    {
        put(0x1e601800u | n(b) << 16 | n(a) << 5 | n(to));
    }
    void to_double(freg to, reg from, bool wide)
    {
        put(0x1e620000u | width(wide) | n(from) << 5 | n(to));
    }
    /** jumps when the comparison is `expected`. Nothing is true with nan, except `ne` */
    void fjump(cond c, freg a, freg b, bool expected, label l)
    {
        put(0x1e602000u | n(b) << 16 | n(a) << 5);
        /** eq, ne, mi, ge, gt, ls */
        static constexpr std::uint32_t codes[] = {0x0, 0x1, 0x4, 0xa, 0xc, 0x9};
        branch(codes[static_cast<int>(c)] ^ (expected ? 0u : 1u), l);
    }

    /**** jumps ****/
    void jump(label l)
    {
        m_fixups.push_back({bytes.size(), l.id, far});
        put(0x14000000u);
    }
    void jump(cond c, label l)
    {
        branch(code(c), l);
    }
    void jump(reg to)
    {
        put(0xd61f0000u | n(to) << 5);
    }
    void jump_to(void const *address)
    {
        imm(tmp, reinterpret_cast<std::uint64_t>(address));
        jump(tmp);
    }
    void call(void const *address)
    {
        imm(tmp, reinterpret_cast<std::uint64_t>(address));
        put(0xd63f0000u | n(tmp) << 5);
    }
    void address_of(reg to, label l)
    {
        m_fixups.push_back({bytes.size(), l.id, address});
        put(0x10000000u | n(to));
    }

    /**** the code that connects with C++ ****/

    /** int enter(void *target, state *s, object_ref *values) */
    void enter()
    {
        put(0xa9b67bfdu); // stp x29, x30, [sp, -160]!
        for (unsigned i = 0; i < 5; ++i)
            pair(0xa9000000u, 19 + i * 2, 20 + i * 2, 16 + i * 16);
        for (unsigned i = 0; i < 4; ++i)
            pair(0x6d000000u, 8 + i * 2, 9 + i * 2, 96 + i * 16);
        mov(state, reg{1});
        mov(values, reg{2});
        jump(reg{0});
    }
    /** returns t0 */
    void leave()
    {
        for (unsigned i = 0; i < 5; ++i)
            pair(0xa9400000u, 19 + i * 2, 20 + i * 2, 16 + i * 16);
        for (unsigned i = 0; i < 4; ++i)
            pair(0x6d400000u, 8 + i * 2, 9 + i * 2, 96 + i * 16);
        put(0xa8ca7bfdu); // ldp x29, x30, [sp], 160
        put(0xd65f03c0u);
    }
    /** t0 = function(t3, t1, t2), keeping everything else */
    void helper(void const *function)
    {
        put(0xa9b67bfdu); // stp x29, x30, [sp, -160]!
        for (unsigned i = 0; i < 2; ++i)
            pair(0xa9000000u, 1 + i * 2, 2 + i * 2, 16 + i * 16);
        for (unsigned i = 0; i < 3; ++i)
            pair(0xa9000000u, 9 + i * 2, 10 + i * 2, 48 + i * 16);
        for (unsigned i = 0; i < 4; ++i)
            pair(0x6d000000u, i * 2, 1 + i * 2, 96 + i * 16);
        mov(reg{0}, t3);
        call(function);
        for (unsigned i = 0; i < 2; ++i)
            pair(0xa9400000u, 1 + i * 2, 2 + i * 2, 16 + i * 16);
        for (unsigned i = 0; i < 3; ++i)
            pair(0xa9400000u, 9 + i * 2, 10 + i * 2, 48 + i * 16);
        for (unsigned i = 0; i < 4; ++i)
            pair(0x6d400000u, i * 2, 1 + i * 2, 96 + i * 16);
        put(0xa8ca7bfdu); // ldp x29, x30, [sp], 160
        put(0xd65f03c0u);
    }

    /** writes the distances, when everything is in its place */
    bool finish()
    {
        for (auto const &f : m_fixups)
        {
            auto const distance =
                m_labels[static_cast<std::size_t>(f.label)] - static_cast<std::int64_t>(f.at);
            auto const words = static_cast<std::uint32_t>(distance / 4);
            if (f.kind != far && (distance >= 1 << 20 || distance < -(1 << 20)))
                return false;
            auto const old = get32(f.at);
            put32(f.at, old | (f.kind == far ? words & 0x3ffffffu : (words & 0x7ffffu) << 5));
        }
        return true;
    }

private:
    enum
    {
        near,
        far,
        address
    };
    static constexpr reg tmp{16}, tmp2{17};
    bool m_multiplied = false;

    static std::uint32_t n(reg r)
    {
        return static_cast<std::uint32_t>(r);
    }
    static std::uint32_t n(freg r)
    {
        return static_cast<std::uint32_t>(r);
    }
    static std::uint32_t code(cond c)
    {
        static constexpr std::uint32_t codes[] = {0x0, 0x1, 0xb, 0xa, 0xc, 0xd, 0x3, 0x2};
        return codes[static_cast<int>(c)];
    }
    static std::uint32_t width(bool wide)
    {
        return wide ? 1u << 31 : 0;
    }
    void put(std::uint64_t v)
    {
        u32(static_cast<std::uint32_t>(v));
    }
    reg constant(std::uint64_t v)
    {
        if (v == 0)
            return reg{31};
        imm(tmp2, v);
        return tmp2;
    }
    void three(std::uint32_t o, bool wide, reg to, reg a, reg b)
    {
        put(o | width(wide) | n(b) << 16 | n(a) << 5 | n(to));
    }
    /** `scaled` has the offset in units of the size, and `any` is for the ones that don't fit */
    void mem(std::uint32_t scaled, std::uint32_t any, int size, std::uint32_t r, reg base, int off)
    {
        if (off >= 0 && off % (1 << size) == 0 && off >> size < 4096)
            put(scaled | static_cast<std::uint32_t>(off >> size) << 10 | n(base) << 5 | r);
        else
            put(any | (static_cast<std::uint32_t>(off) & 0x1ff) << 12 | n(base) << 5 | r);
    }
    void pair(std::uint32_t o, std::uint32_t a, std::uint32_t b, std::uint32_t off)
    {
        put(o | off / 8 << 15 | b << 10 | 31u << 5 | a);
    }
    void branch(std::uint32_t c, label l)
    {
        m_fixups.push_back({bytes.size(), l.id, near});
        put(0x54000000u | c);
    }
};

} // namespace kpp::jit
