/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#pragma once

#include <initializer_list>
#include <cstddef>
#include <format>
#include <string>
#include <utility>
#include <vector>

#include "kpp/ast.hpp"
#include "kpp/lexer.hpp"
#include "kpp/token.hpp"

namespace kpp
{

struct parser
{
    /** the tokens come from lexer::tokenize. Throws syntax_error */
    ast::program parse(file_data const &fi);

    /** Where the blocks are, as positions in the list of tokens. Only for tools, like `kpp fmt` */
    struct layout
    {
        struct block
        {
            std::size_t header; // the keyword that started it
            std::size_t open;   // the last token before the statements
            std::size_t close;  // the first one after them
        };
        std::vector<block> blocks;
        std::vector<std::size_t> statements;
        /** the optional `do` of `while x do` */
        std::vector<std::size_t> optional_do;
    };
    layout *record = nullptr;

private:
    using expr_ptr = ast::expr_ref<ast::expr>;
    using binary_op = ast::binary_expr::op_kind;

    expr_ptr parse_expr();
    expr_ptr parse_assignment();
    expr_ptr parse_range();
    expr_ptr parse_or();
    expr_ptr parse_and();
    expr_ptr parse_binary(int min_precedence);
    expr_ptr parse_unary();
    expr_ptr parse_postfix();
    expr_ptr parse_primary();
    expr_ptr parse_number();
    expr_ptr parse_keyword();

    expr_ptr parse_function();
    std::vector<ast::param> parse_params();
    ast::type_annotation parse_type();
    /** `<int, std::string>`. Returns null, without moving, if it's only a comparison */
    std::optional<std::string> parse_template_args(bool is_type);
    bool scan_template_args(std::size_t &at, std::string &out, int &extra) const;
    expr_ptr parse_var_decl();
    expr_ptr parse_return();
    expr_ptr parse_struct(bool is_extern);
    expr_ptr parse_namespace();
    expr_ptr parse_if();
    expr_ptr parse_while();
    expr_ptr parse_for();
    expr_ptr parse_try();
    expr_ptr parse_super();
    expr_ptr parse_brackets();
    expr_ptr parse_directive();
    std::vector<expr_ptr> parse_list(token::kind close, char const *what);

    /** a block that is a value: `{ ... }` or `do ... end`, including the delimiters */
    ast::expr_ref<ast::block_expr> parse_block();

    using stop_words = std::initializer_list<char const *>;
    /** What comes after `if x`, `work f()`, `struct s`... Everything until `end`:
     *
     *      if x
     *          ...
     *      end
     *
     *  `{ ... }` also works, and a `do` before the line break is allowed. The keywords in
     *  `stop_at` ("else", "catch") finish the block too, and aren't consumed. */
    ast::expr_ref<ast::block_expr> parse_body(std::size_t header, char const *after, stop_words stop_at = {});
    ast::expr_ref<ast::block_expr>
    parse_statements(std::size_t header, source_pos pos, bool braces, stop_words stop_at);
    expr_ptr parse_condition();

    token const &previous() const
    {
        return m_fd->tokens[m_pos ? m_pos - 1 : 0];
    }
    token const &current(std::size_t offset = 0) const
    {
        auto pos = m_pos + offset;
        return pos < m_fd->tokens.size() ? m_fd->tokens[pos] : m_fd->tokens.back();
    }
    bool check(token::kind kind) const
    {
        return current().get_kind() == kind;
    }
    bool is_keyword(char const *word) const
    {
        return current().is_keyword(word);
    }

    token const &advance();
    bool accept(token::kind kind);
    bool accept_keyword(char const *word);
    token const &expect(token::kind kind, char const *what);
    /** names after '.' and '::' can be keywords too */
    std::string expect_member_name(char const *after);

    /** `a \n (b)` and `a \n -b` are two expressions, unless they're inside parentheses */
    bool continues_expression() const
    {
        return m_nesting > 0 || !current().starts_statement();
    }

    source_pos here() const
    {
        return position(current());
    }
    source_pos position(token const &tk) const;

    template <typename... Args>
    [[noreturn]] void error(token const &tk, std::format_string<Args...> fmt, Args &&...args)
    {
        throw syntax_error{std::format(fmt, std::forward<Args>(args)...),
                           position(tk),
                           tk.get_kind() == token::kind::eof};
    }

    file_data const *m_fd = nullptr;
    std::string const *m_filename = nullptr;
    std::size_t m_pos = 0;
    int m_nesting = 0;      // open '(' and '['
    /** the last block ended in a word that continues it, such as `else` */
    bool m_stopped = false;
    int m_declarations = 0; // to know which blocks need a scope
    bool m_uses_super = false;
};

} // namespace kpp
