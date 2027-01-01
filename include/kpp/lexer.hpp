/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#pragma once

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "kpp/error.hpp"
#include "kpp/token.hpp"

namespace kpp
{

struct file_data
{
    std::string filename;
    std::string content;
    std::vector<token> tokens;

    file_data() = default;

    file_data(std::string filename_, std::string content_, std::vector<token> tokens_ = {})
        : filename{std::move(filename_)},
          content{std::move(content_)},
          tokens{std::move(tokens_)}
    {
    }
};

struct lexer
{
    // transforms source into tokens
    // the tokens are stored in fd->tokens
    void tokenize(file_data *);

private:
    bool at_end() const
    {
        return m_pos >= m_fd->content.size();
    }
    char peek(std::size_t offset = 0) const
    {
        auto pos = m_pos + offset;
        return pos < m_fd->content.size() ? m_fd->content[pos] : '\0';
    }
    void advance(std::size_t count = 1);

    void push(std::string value, token::kind kind);
    bool skip_comment();
    void read_string();
    void read_escape(std::string &out);
    void read_number();
    void read_word();

    [[noreturn]] void fail(std::string const &message, bool incomplete = false) const;

    file_data *m_fd = nullptr;
    std::size_t m_pos = 0;
    std::size_t m_line = 1;
    std::size_t m_col = 1;
    /** where the token being read started */
    std::size_t m_start_line = 1;
    std::size_t m_start_col = 1;
    /** saw a line break or ';' since the last token */
    bool m_separated = true;
};

} // namespace kpp
