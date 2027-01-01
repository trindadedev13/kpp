/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
/*
 * Writes machine code. Both processors have the same functions, so the rest of the JIT doesn't know
 * which one it's for.
 *
 * Integers of 32 bits only use the lower half of a register, the other one has anything.
 */
#pragma once

#include <bit>
#include <cstdint>
#include <cstring>
#include <vector>

namespace kpp::jit
{

enum class cond : std::uint8_t
{
    eq,
    ne,
    lt,
    ge,
    gt,
    le,
    /** without sign */
    below,
    not_below,
};

inline cond opposite(cond c)
{
    return static_cast<cond>(static_cast<int>(c) ^ 1);
}

enum class alu : std::uint8_t
{
    add,
    sub,
    bit_and,
    bit_or,
    bit_xor,
};

struct label
{
    int id = -1;
};

/** the part that doesn't depend on the processor */
struct code_buffer
{
    std::vector<std::uint8_t> bytes;

    label new_label()
    {
        m_labels.push_back(-1);
        return {static_cast<int>(m_labels.size()) - 1};
    }
    void bind(label l)
    {
        m_labels[static_cast<std::size_t>(l.id)] = static_cast<std::int64_t>(bytes.size());
    }
    std::int64_t position(label l) const
    {
        return m_labels[static_cast<std::size_t>(l.id)];
    }

protected:
    struct fixup
    {
        std::size_t at;
        int label;
        int kind;
    };
    std::vector<std::int64_t> m_labels;
    std::vector<fixup> m_fixups;

    void u8(unsigned v)
    {
        bytes.push_back(static_cast<std::uint8_t>(v));
    }
    void u32(std::uint32_t v)
    {
        for (int i = 0; i < 4; ++i)
            u8(v >> (i * 8) & 0xff);
    }
    void u64(std::uint64_t v)
    {
        u32(static_cast<std::uint32_t>(v));
        u32(static_cast<std::uint32_t>(v >> 32));
    }
    void put32(std::size_t at, std::uint32_t v)
    {
        std::memcpy(&bytes[at], &v, 4);
    }
    std::uint32_t get32(std::size_t at) const
    {
        std::uint32_t v;
        std::memcpy(&v, &bytes[at], 4);
        return v;
    }
};

} // namespace kpp::jit
