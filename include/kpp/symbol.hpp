/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace kpp
{

namespace jit
{
struct layout;
}

/** An interned string: comparing and hashing it is as cheap as comparing a pointer */
struct symbol
{
    symbol(std::string const &s)
        : m_str{intern(s)}
    {
    }
    symbol(char const *s)
        : m_str{intern(s)}
    {
    }

    std::string const &str() const
    {
        return *m_str;
    }

    bool operator==(symbol const &other) const = default;

    std::size_t hash() const
    {
        return std::hash<void const *>{}(m_str);
    }

private:
    static std::string const *intern(std::string const &s)
    {
        /** never destroyed: symbols live in other globals too */
        static auto *table = new std::unordered_set<std::string>;
        return &*table->insert(s).first;
    }

    std::string const *m_str;
};

/** Small ordered map: linear when small (the usual case for scopes and fields), indexed when big */
template <typename V>
struct symbol_map
{
    V *find(symbol name)
    {
        if (m_index.empty())
        {
            for (auto &[k, v] : m_items)
                if (k == name)
                    return &v;
            return nullptr;
        }
        auto it = m_index.find(name);
        return it == m_index.end() ? nullptr : &m_items[it->second].second;
    }

    V const *find(symbol name) const
    {
        return const_cast<symbol_map *>(this)->find(name);
    }

    void set(symbol name, V value)
    {
        if (auto *v = find(name))
        {
            *v = std::move(value);
            return;
        }
        m_items.emplace_back(name, std::move(value));
        if (!m_index.empty())
            m_index.emplace(name, m_items.size() - 1);
        else if (m_items.size() > linear_limit)
            for (std::size_t i = 0; i < m_items.size(); ++i)
                m_index.emplace(m_items[i].first, i);
    }

    void clear()
    {
        m_items.clear();
        m_index.clear();
    }

    std::size_t size() const
    {
        return m_items.size();
    }
    auto begin() const
    {
        return m_items.begin();
    }
    auto end() const
    {
        return m_items.end();
    }

private:
    friend struct jit::layout;
    static constexpr std::size_t linear_limit = 12;

    struct hasher
    {
        std::size_t operator()(symbol s) const
        {
            return s.hash();
        }
    };

    std::vector<std::pair<symbol, V>> m_items;
    std::unordered_map<symbol, std::size_t, hasher> m_index;
};

} // namespace kpp
