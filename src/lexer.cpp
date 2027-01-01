/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include "kpp/lexer.hpp"

#include <cctype>
#include <cstdint>
#include <format>
#include <string>

#include "kpp/symbol.hpp"

namespace kpp
{

static bool is_digit(char c)
{
    return c >= '0' && c <= '9';
}

static bool is_word_start(char c)
{
    return std::isalpha(static_cast<unsigned char>(c)) || c == '_' || (c & 0x80);
}

static bool is_word(char c)
{
    return is_word_start(c) || is_digit(c);
}

void lexer::advance(std::size_t count)
{
    while (count-- && !at_end())
    {
        if (m_fd->content[m_pos] == '\n')
        {
            m_line++;
            m_col = 1;
        }
        else
            m_col++;
        m_pos++;
    }
}

void lexer::push(std::string value, token::kind kind)
{
    m_fd->tokens.emplace_back(m_start_line, m_start_col, std::move(value), kind);
    m_fd->tokens.back().set_starts_statement(m_separated);
    m_separated = false;
}

void lexer::fail(std::string const &message, bool incomplete) const
{
    throw syntax_error{message,
                       {&symbol{m_fd->filename}.str(),
                        static_cast<std::uint32_t>(m_start_line),
                        static_cast<std::uint32_t>(m_start_col)},
                       incomplete};
}

bool lexer::skip_comment()
{
    /** "#!/usr/bin/env kpp" */
    if (m_pos == 0 && peek() == '#' && peek(1) == '!')
    {
        while (!at_end() && peek() != '\n')
            advance();
        return true;
    }
    if (peek() != '/')
        return false;

    if (peek(1) == '/')
    {
        while (!at_end() && peek() != '\n')
            advance();
        return true;
    }
    if (peek(1) == '*')
    {
        advance(2);
        while (peek() != '*' || peek(1) != '/')
        {
            if (at_end())
                fail("unclosed comment", true);
            advance();
        }
        advance(2);
        return true;
    }
    return false;
}

static void append_utf8(std::string &out, std::uint32_t cp)
{
    if (cp < 0x80)
        out += static_cast<char>(cp);
    else if (cp < 0x800)
    {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
    else if (cp < 0x10000)
    {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
    else
    {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

void lexer::read_escape(std::string &out)
{
    advance(); // the backslash
    char c = peek();
    advance();

    auto hex = [&](int max_digits)
    {
        std::uint32_t v = 0;
        int n = 0;
        for (; n < max_digits && std::isxdigit(static_cast<unsigned char>(peek())); ++n)
        {
            char h = static_cast<char>(std::tolower(static_cast<unsigned char>(peek())));
            v = v * 16 + static_cast<std::uint32_t>(is_digit(h) ? h - '0' : h - 'a' + 10);
            advance();
        }
        if (n == 0)
            fail("expected hexadecimal digits in escape sequence");
        return v;
    };

    switch (c)
    {
    case 'n':
        out += '\n';
        break;
    case 't':
        out += '\t';
        break;
    case 'r':
        out += '\r';
        break;
    case '0':
        out += '\0';
        break;
    case 'a':
        out += '\a';
        break;
    case 'b':
        out += '\b';
        break;
    case 'e':
        out += '\x1b';
        break;
    case 'x':
        out += static_cast<char>(hex(2));
        break;
    case 'u':
        if (peek() == '{')
        {
            advance();
            auto cp = hex(6);
            if (peek() != '}')
                fail("expected '}' in \\u{...}");
            advance();
            append_utf8(out, cp);
        }
        else
            append_utf8(out, hex(4));
        break;
    case '\n': // line continuation
        break;
    default:
        out += c;
    }
}

void lexer::read_string()
{
    std::string buf;
    advance();
    while (peek() != '"')
    {
        if (at_end())
            fail("unclosed string literal", true);
        if (peek() == '\\')
            read_escape(buf);
        else
        {
            buf += peek();
            advance();
        }
    }
    advance();
    push(std::move(buf), token::kind::string_lit);
}

void lexer::read_number()
{
    auto start = m_pos;
    auto digits = [&](auto accept)
    {
        while (accept(peek()) || (peek() == '_' && accept(peek(1))))
            advance();
    };

    if (peek() == '0' && (peek(1) == 'x' || peek(1) == 'X' || peek(1) == 'b' || peek(1) == 'B' ||
                          peek(1) == 'o' || peek(1) == 'O'))
    {
        bool const hex = std::tolower(peek(1)) == 'x';
        advance(2);
        digits(
            [hex](char c)
            {
                return is_digit(c) || (hex && std::isxdigit(static_cast<unsigned char>(c)));
            });
    }
    else
    {
        digits(is_digit);
        if (peek() == '.' && is_digit(peek(1)))
        {
            advance();
            digits(is_digit);
        }
        if (peek() == 'e' || peek() == 'E')
        {
            std::size_t sign = (peek(1) == '+' || peek(1) == '-') ? 1 : 0;
            if (is_digit(peek(1 + sign)))
            {
                advance(1 + sign);
                digits(is_digit);
            }
        }
    }
    /** suffixes: 10L is a long */
    if (peek() == 'L')
        advance();
    if (is_word(peek()))
        fail("invalid number");

    std::string text;
    for (auto i = start; i < m_pos; ++i)
        if (m_fd->content[i] != '_')
            text += m_fd->content[i];
    push(std::move(text), token::kind::number_lit);
}

void lexer::read_word()
{
    auto start = m_pos;
    advance(); // may be '@'
    while (is_word(peek()))
        advance();

    auto word = m_fd->content.substr(start, m_pos - start);
    if (word[0] == '@')
    {
        if (!token::is_directive_word(word))
            fail(std::format("unknown directive {}", word));
        push(word.substr(1), token::kind::directive);
    }
    else if (token::is_keyword_word(word))
        push(std::move(word), token::kind::keyword);
    else if (word == "true" || word == "false")
        push(std::move(word), token::kind::bool_lit);
    else
        push(std::move(word), token::kind::identifier);
}

void lexer::tokenize(file_data *fd)
{
    m_fd = fd;
    m_pos = 0;
    m_line = m_col = 1;
    m_separated = true;
    m_fd->tokens.clear();

    while (!at_end())
    {
        m_start_line = m_line;
        m_start_col = m_col;
        char const c = peek();

        if (std::isspace(static_cast<unsigned char>(c)) || c == ';')
        {
            m_separated |= c == '\n' || c == ';';
            advance();
            continue;
        }
        if (skip_comment())
            continue;

        if (c == '"')
        {
            read_string();
            continue;
        }
        if (is_digit(c))
        {
            read_number();
            continue;
        }
        if (is_word_start(c) || c == '@')
        {
            read_word();
            continue;
        }

        bool found = false;
        for (auto const &op : operator_tokens)
            if (m_fd->content.compare(m_pos, op.text.size(), op.text) == 0)
            {
                advance(op.text.size());
                push(std::string{op.text}, op.kind);
                found = true;
                break;
            }
        if (!found)
            fail(std::format("unexpected character '{}'", c));
    }

    m_start_line = m_line;
    m_start_col = m_col;
    push("", token::kind::eof);
}

} // namespace kpp
