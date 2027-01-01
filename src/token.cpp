/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include "kpp/token.hpp"

#include <algorithm>

namespace kpp
{

using k = token::kind;

std::array<operator_token, 43> const operator_tokens{{
    {"...", k::ellipsis, "ellipsis"},
    {"==", k::equals_equals, "equals_equals"},
    {"!=", k::bang_equals, "bang_equals"},
    {"<=", k::less_equal, "less_equal"},
    {">=", k::greater_equal, "greater_equal"},
    {"<<", k::shift_left, "shift_left"},
    {">>", k::shift_right, "shift_right"},
    {"->", k::arrow, "arrow"},
    {"&&", k::and_and, "and_and"},
    {"||", k::or_or, "or_or"},
    {"+=", k::plus_equals, "plus_equals"},
    {"-=", k::minus_equals, "minus_equals"},
    {"*=", k::star_equals, "star_equals"},
    {"/=", k::slash_equals, "slash_equals"},
    {"%=", k::percent_equals, "percent_equals"},
    {"&=", k::and_equals, "and_equals"},
    {"|=", k::or_equals, "or_equals"},
    {"^=", k::xor_equals, "xor_equals"},
    {"..", k::dot_dot, "dot_dot"},
    {"(", k::open_paren, "open_paren"},
    {")", k::close_paren, "close_paren"},
    {"{", k::open_brace, "open_brace"},
    {"}", k::close_brace, "close_brace"},
    {"[", k::open_bracket, "open_bracket"},
    {"]", k::close_bracket, "close_bracket"},
    {",", k::comma, "comma"},
    {":", k::colon, "colon"},
    {".", k::dot, "dot"},
    {"?", k::question, "question"},
    {"=", k::equals, "equals"},
    {"+", k::plus, "plus"},
    {"-", k::minus, "minus"},
    {"*", k::star, "star"},
    {"/", k::slash, "slash"},
    {"%", k::percent, "percent"},
    {"\\", k::back_slash, "back_slash"},
    {"<", k::less_than, "less_than"},
    {">", k::greater_than, "greater_than"},
    {"!", k::bang, "bang"},
    {"&", k::ampersand, "ampersand"},
    {"|", k::pipe, "pipe"},
    {"^", k::caret, "caret"},
    {"~", k::tilde, "tilde"},
}};

template <std::size_t N>
static bool contains(std::array<std::string_view, N> const &words, std::string_view word)
{
    return std::find(words.begin(), words.end(), word) != words.end();
}

bool token::is_keyword_word(std::string_view word)
{
    static constexpr std::array<std::string_view, 21> words{
        "work", "end",  "let",   "return", "do",  "struct", "namespace", "null",  "while", "if",
        "else", "elsif", "for",  "in",    "break",  "try", "catch",  "throw",     "super", "continue", "union"};
    return contains(words, word);
}

bool token::is_directive_word(std::string_view word)
{
    static constexpr std::array<std::string_view, 6> words{
        "@import", "@extern", "@cdef", "@cinclude", "@cppdef", "@objc"};
    return contains(words, word);
}

std::string kind_to_string(token::kind kind)
{
    switch (kind)
    {
    case k::eof:
        return "eof";
    case k::keyword:
        return "keyword";
    case k::identifier:
        return "identifier";
    case k::directive:
        return "directive";
    case k::string_lit:
        return "string";
    case k::number_lit:
        return "number";
    case k::bool_lit:
        return "bool";
    default:
        break;
    }
    for (auto const &op : operator_tokens)
        if (op.kind == kind)
            return std::string{op.name};
    return "???";
}

std::ostream &operator<<(std::ostream &os, token::kind kind)
{
    return os << kind_to_string(kind);
}

std::ostream &operator<<(std::ostream &os, token const &tk)
{
    return os << std::format("{}", tk);
}

} // namespace kpp
