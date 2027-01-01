/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#pragma once

#include <array>
#include <cstddef>
#include <format>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>

namespace kpp
{

struct token
{
    enum class kind
    {
        eof,
        keyword,
        identifier,
        directive,
        string_lit,
        number_lit,
        bool_lit,

        open_paren,
        close_paren,
        open_brace,
        close_brace,
        open_bracket,
        close_bracket,

        comma,
        colon,
        dot,
        dot_dot,
        ellipsis,
        arrow,
        question,

        equals,
        plus_equals,
        minus_equals,
        star_equals,
        slash_equals,
        percent_equals,
        and_equals,
        or_equals,
        xor_equals,

        plus,
        minus,
        star,
        slash,
        percent,
        back_slash,

        equals_equals,
        bang_equals,
        less_than,
        greater_than,
        less_equal,
        greater_equal,

        bang,
        and_and,
        or_or,

        ampersand,
        pipe,
        caret,
        tilde,
        shift_left,
        shift_right,
    };

    token(std::size_t line, std::size_t col, std::string value, kind kind)
        : m_value{std::move(value)},
          m_kind{kind},
          m_line{line},
          m_col{col}
    {
    }

    std::string const &get_value() const
    {
        return m_value;
    }

    kind get_kind() const
    {
        return m_kind;
    }

    std::size_t get_line() const
    {
        return m_line;
    }

    std::size_t get_column() const
    {
        return m_col;
    }

    /** true when a line break or ';' separates it from the previous token */
    bool starts_statement() const
    {
        return m_starts_statement;
    }
    void set_starts_statement(bool v)
    {
        m_starts_statement = v;
    }

    bool is_keyword(std::string_view word) const
    {
        return m_kind == kind::keyword && m_value == word;
    }

    bool is_block_start(void) const
    {
        return is_keyword("do") || m_kind == kind::open_brace;
    }

    bool is_block_end(void) const
    {
        return is_keyword("end") || m_kind == kind::close_brace;
    }

    static bool is_keyword_word(std::string_view word);
    static bool is_directive_word(std::string_view word);

private:
    std::string m_value;
    kind m_kind;

    std::size_t m_line;
    std::size_t m_col;
    bool m_starts_statement = false;
};

/** operators and punctuation, longest first */
struct operator_token
{
    std::string_view text;
    token::kind kind;
    std::string_view name;
};
extern std::array<operator_token, 43> const operator_tokens;

std::string kind_to_string(token::kind);

std::ostream &operator<<(std::ostream &, token::kind);
std::ostream &operator<<(std::ostream &, token const &);

} // namespace kpp

template <>
struct std::formatter<kpp::token::kind> : std::formatter<std::string>
{
    auto format(kpp::token::kind kind, format_context &ctx) const
    {
        return std::formatter<std::string>::format(kind_to_string(kind), ctx);
    }
};

template <>
struct std::formatter<kpp::token> : std::formatter<std::string>
{
    auto format(const kpp::token &t, format_context &ctx) const
    {
        return formatter<std::string>::format(
            std::format(
                "[{}, {}, [{}, {}]]", t.get_value(), t.get_kind(), t.get_line(), t.get_column()),
            ctx);
    }
};
