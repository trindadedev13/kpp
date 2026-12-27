/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Copyright (C) 2026 Aquiles Trindade
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <https://www.gnu.org/licenses/>.
 */

#include "kpp/parser.hpp"

#include <cstddef>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "kpp/ast.hpp"
#include "kpp/error.hpp"
#include "kpp/token.hpp"

namespace kpp
{

static std::optional<ast::unary_expr::op_kind> to_unary_opkind(token::kind k)
{
    switch (k)
    {
    case token::kind::ampersand:
        return ast::unary_expr::op_kind::address_accessor;
    case token::kind::bang:
        return ast::unary_expr::op_kind::logical_not;
    default:
    }
    return {};
}

const token *parser::advance()
{
    if (m_pos >= m_fd.tokens.size())
        return nullptr;

    return &m_fd.tokens.at(m_pos++);
}

const token *parser::consume(token::kind kind)
{
    auto c = current();
    if (!c)
        return nullptr;

    if (c->get_kind() != kind)
    {
        return nullptr;
    }
    m_pos++;
    return c;
}

ast::program parser::parse(const file_data &fi)
{
    m_fd = fi;
    m_pos = 0;

    std::vector<ast::expr_ref<ast::expr>> nodes{};
    while (m_pos < m_fd.tokens.size())
    {
        auto node = parse_expr();
        if (!node)
            break;
        nodes.push_back(std::move(node));
    }
    return {std::move(nodes)};
}

ast::expr_ref<ast::expr> parser::parse_expr()
{
    return parse_assignment();
}

ast::expr_ref<ast::expr> parser::parse_assignment()
{
    auto left = parse_equality();
    if (auto tok = current(); tok && tok->get_kind() == token::kind::equals)
    {
        advance();
        auto right = parse_assignment();
        return ast::make_expr<ast::assignment_expr>(std::move(left), std::move(right));
    }
    return left;
}

ast::expr_ref<ast::expr> parser::parse_equality()
{
    auto left = parse_comparison();
    while (auto tok = current())
    {
        using op = ast::binary_expr::op_kind;
        op kind;
        if (tok->get_kind() == token::kind::equals_equals)
            kind = op::equals;
        else if (tok->get_kind() == token::kind::bang_equals)
            kind = op::not_equals;
        else
            break;

        advance();
        auto right = parse_comparison();
        left = ast::make_expr<ast::binary_expr>(std::move(left), std::move(right), kind);
    }
    return left;
}

ast::expr_ref<ast::expr> parser::parse_comparison()
{
    auto left = parse_additive();
    while (auto tok = current())
    {
        using op = ast::binary_expr::op_kind;
        op kind;
        switch (tok->get_kind())
        {
        case token::kind::less_than:
            kind = op::less_than;
            break;
        case token::kind::greater_than:
            kind = op::greater_than;
            break;
        case token::kind::less_equal:
            kind = op::less_than_or_equal;
            break;
        case token::kind::greater_equal:
            kind = op::greater_than_or_equal;
            break;
        default:
            return left;
        }
        advance();
        auto right = parse_additive();
        left = ast::make_expr<ast::binary_expr>(std::move(left), std::move(right), kind);
    }
    return left;
}

ast::expr_ref<ast::expr> parser::parse_additive(void)
{
    auto left = parse_multiplicative();
    while (auto tok = current())
    {
        if (!tok)
            break;

        using op = ast::binary_expr::op_kind;
        op kind;
        switch (tok->get_kind())
        {
        case token::kind::plus:
            kind = op::add;
            break;
        case token::kind::minus:
            kind = op::sub;
            break;
        default:
            return left;
        }

        advance();
        auto right = parse_multiplicative();
        left = ast::make_expr<ast::binary_expr>(std::move(left), std::move(right), kind);
    }

    return left;
}

ast::expr_ref<ast::expr> parser::parse_multiplicative(void)
{
    auto left = parse_unary();
    while (auto tok = current())
    {
        if (!tok)
            break;

        using op = ast::binary_expr::op_kind;
        op kind;
        switch (tok->get_kind())
        {
        case token::kind::star:
            kind = op::mul;
            break;
        case token::kind::slash:
            kind = op::div;
            break;
        case token::kind::percent:
            kind = op::mod;
            break;
        default:
            return left;
        }
        advance();
        auto right = parse_unary();
        left = ast::make_expr<ast::binary_expr>(std::move(left), std::move(right), kind);
    }
    return left;
}

ast::expr_ref<ast::expr> parser::parse_unary()
{
    if (auto tok = current())
    {
        if (tok->is_unary())
        {
            advance();
            auto operand = parse_unary();
            auto opk = to_unary_opkind(tok->get_kind());
            return ast::make_expr<ast::unary_expr>(*opk, std::move(operand));
        }
    }

    return parse_postfix();
}

ast::expr_ref<ast::expr> parser::parse_postfix()
{
    auto expr = parse_primary();
    while (true)
    {
        auto tok = current();
        if (!tok)
            break;

        switch (tok->get_kind())
        {
        case token::kind::open_paren:
        {
            expr = parse_call(std::move(expr));
            break;
        }

        case token::kind::open_bracket:
        {
            expr = parse_index_access(std::move(expr));
            break;
        }

        case token::kind::dot:
        {
            auto dot = advance();

            auto member = consume(token::kind::identifier);
            if (!member)
                error(*dot, "unexpected dot");

            expr = ast::make_expr<ast::member_access_expr>(std::move(expr), member->get_value());
            break;
        }

        case token::kind::colon:
        {
            auto after = current(1);
            if (!after || after->get_kind() != token::kind::colon)
                return expr;

            advance();
            advance();

            auto member = current();
            if (!member || (member->get_kind() != token::kind::identifier &&
                            member->get_kind() != token::kind::star))
                error(*tok, "unexpected '::'");

            advance();
            expr = ast::make_expr<ast::namespace_access_expr>(std::move(expr), member->get_value());
            break;
        }
        default:
            return expr;
        }
    }
    return expr;
}

ast::expr_ref<ast::expr> parser::parse_primary()
{
    auto token = current();
    if (!token)
        panic("invalid token");

    // it's a block
    if (token->is_block_start())
    {
        advance();
        return parse_block();
    }

    switch (token->get_kind())
    {

    case token::kind::open_paren:
    {
        advance();
        auto inner = parse_expr();
        if (!consume(token::kind::close_paren))
            error(*previous(), "expected ')' after expression.");
        return inner;
    }

    case token::kind::identifier:
    {
        auto id = advance();
        return ast::make_expr<ast::identifier_expr>(id->get_value());
    }

    case token::kind::directive:
    {
        auto name = advance();
        return parse_directive(*name);
    }

    // parse literals too
    case token::kind::bool_lit:
    {
        auto value_expr = advance();
        return ast::make_expr<ast::literal_expr<bool>>(value_expr->get_value() == "true" ? true
                                                                                         : false);
    }

    case token::kind::number_lit:
    {
        auto value_expr = advance();
        return ast::make_expr<ast::literal_expr<int>>(std::atoi(value_expr->get_value().c_str()));
    }

    case token::kind::string_lit:
    {
        auto value_expr = advance();
        return ast::make_expr<ast::literal_expr<std::string>>(value_expr->get_value());
    }

    case token::kind::open_bracket:
        return parse_array();

    case token::kind::keyword:
    {
        auto kw = current();
        if (kw->get_value() == "work")
            return parse_function();
        else if (kw->get_value() == "let")
            return parse_var_decl();
        else if (kw->get_value() == "return")
            return parse_return();
        else if (kw->get_value() == "struct")
            return parse_struct();
        else if (kw->get_value() == "if")
            return parse_if();
        else if (kw->get_value() == "while")
            return parse_while();
        else if (kw->get_value() == "null")
        {
            advance();
            return ast::make_expr<ast::literal_expr<std::nullptr_t>>(nullptr);
        }

        error(*kw, "unexpected keyword: {}", kw->get_value());
    }

    case token::kind::eof:
        break;
    default:
        error(*token, "unknown token: {}", *token);
    }
    return nullptr;
}

parser::__fndecl parser::parse_function_decl(void)
{
    consume(token::kind::keyword); // work
    auto name = consume(token::kind::identifier);

    // parse params
    std::vector<std::string> params{};
    consume(token::kind::open_paren);
    while (true)
    {
        auto next = current();
        if (next && next->get_kind() == token::kind::close_paren)
        {
            advance();
            break;
        }

        auto p_name = consume(token::kind::identifier);
        if (!p_name)
            error(*previous(), "expected identifier after {}", m_fd.tokens.at(m_pos - 1));

        params.push_back(p_name->get_value());

        next = current();
        if (next)
        {
            if (next->get_kind() == token::kind::comma)
                advance();
            else if (next->get_kind() != token::kind::close_paren)
                error(*next, "expected ',' or ')' after paramether");
        }
    }

    // just for visual typing, internally the type doesn't really matter
    std::string ret_type{"any"};
    auto next = current();
    if (next && next->get_kind() == token::kind::arrow)
    {
        advance();
        next = current();
        if (next && next->get_kind() == token::kind::identifier)
        {
            auto val = advance()->get_value();
            ret_type = val;
        }
    }

    return __fndecl{.name = name->get_value(), .v_params = params, .ret_type = ret_type};
}

ast::expr_ref<ast::function_expr> parser::parse_function()
{
    auto decl = parse_function_decl();

    auto next = current();
    if (!next || !next->is_block_start())
        error(*previous(), "expected a block after function declaration");

    advance();
    auto block = parse_block();
    if (!block)
        error(*next, "invalid block");

    return ast::make_expr<ast::function_expr>(
        decl.name, std::vector<std::string>(decl.v_params), std::move(block));
}

ast::expr_ref<ast::call_expr> parser::parse_call(ast::expr_ref<ast::expr> callee)
{
    auto next = consume(token::kind::open_paren);
    if (!next)
        error(*previous(), "expected '('");

    std::vector<ast::expr_ref<ast::expr>> args{};
    while (true)
    {
        next = current();
        if (next && next->get_kind() == token::kind::close_paren)
        {
            advance();
            break;
        }

        auto node = parse_expr();
        if (!node)
            error(*next, "invalid argument node, {}", current()->get_value());
        args.push_back(std::move(node));

        next = current();
        if (next)
        {
            if (next->get_kind() == token::kind::comma)
                advance();
            else if (next->get_kind() != token::kind::close_paren)
                error(*next, "expected ',' or ')' after argument");
        }
    }

/** disable because it conflicts with blocks after calls,
 * like:
 *  func()
 *  // *a block that doesn't make part of *func**
 *  do
 *    puts ("Hi")
 *  end
 *
 * Now, because of the code below, the block is part of the call
 * and we don't want it, a way to fix it, is keep tracking of new lines
 * but it requires a refactor that i don't want to do, as far for now.
 */
#if 0
    // now we need to parse a block after the call (if have)
    next = current();
    if (next && next->is_block_start())
    {
        std::println("344 {}", *next);
        auto start = advance();
        auto block = parse_block();
        if (!block)
            error(*start, "invalid node block");

        // the block arg, ALWAYW are/must be the last argument
        args.push_back(std::move(block));
    }
#endif

    return ast::make_expr<ast::call_expr>(std::move(callee), std::move(args));
}

ast::expr_ref<ast::var_decl_expr> parser::parse_var_decl()
{
    consume(token::kind::keyword); // let
    auto name_token = current();
    if (!name_token || (name_token->get_kind() != token::kind::identifier &&
                        name_token->get_kind() != token::kind::star))
        error(*name_token, "expected \"identifier\" or \"star\" after \"let\" keyword");

    // skip identifier or star
    advance();

    auto name = name_token->get_value();
    consume(token::kind::equals);
    auto value_expr = parse_expr();
    auto node = ast::make_expr<ast::var_decl_expr>(name, std::move(value_expr));
    return node;
}

ast::expr_ref<ast::directive_expr> parser::parse_directive(const token &name_token)
{
    auto name = name_token.get_value();
    if (name == "extern")
    {
        if (is_keyword("struct"))
            return parse_extern_struct_directive();
        else
            return parse_extern_function_directive();
    }
    if (name == "import")
        return parse_import_directive();
    return nullptr;
}

ast::expr_ref<ast::return_expr> parser::parse_return()
{
    consume(token::kind::keyword); // return
    auto value = parse_expr();
    return ast::make_expr<ast::return_expr>(std::move(value));
}

ast::expr_ref<ast::block_expr> parser::parse_block()
{
    std::vector<ast::expr_ref<ast::expr>> body;
    while (true)
    {
        auto next = current();
        if (!next)
            error(*previous(), "expected token found EOF.");

        if (next->is_block_end())
        {
            advance();
            break;
        }

        auto node = parse_expr();
        if (!node)
            error(*next, "invalid block body node");
        body.push_back(std::move(node));
    }
    return ast::make_expr<ast::block_expr>(std::move(body));
}

ast::expr_ref<ast::struct_aggregate_expr> parser::parse_struct()
{
    consume(token::kind::keyword); // struct
    auto name = consume(token::kind::identifier);
    if (!name)
        error(*previous(), "expected a identifier after struct keyword");

    auto next = current();
    if (!next)
        error(*previous(), "expected block found EOF.");

    if (!next->is_block_start())
        error(*previous(), "expected block start, got {}", next->get_kind());

    advance();
    auto block = parse_block();
    if (!block)
        error(*previous(), "invalid node block");

    return ast::make_expr<ast::struct_aggregate_expr>(name->get_value(), std::move(block));
}

ast::expr_ref<ast::extern_function_directive_expr> parser::parse_extern_function_directive(void)
{
    auto paren = consume(token::kind::open_paren);
    if (!paren)
        error(*previous(), "expected '(' after \"@extern\"");

    std::vector<ast::expr_ref<ast::expr>> values{};
    while (true)
    {
        auto next = current();
        if (next && next->get_kind() == token::kind::close_paren)
        {
            advance();
            break;
        }

        auto value = parse_expr();
        if (!value)
            error(*previous(), "invalid expression");

        values.push_back(std::move(value));

        next = current();
        if (!next)
            break;
        if (next->get_kind() == token::kind::comma)
            advance();
        else if (next->get_kind() != token::kind::close_paren)
            error(*next, "expected ',' or ')' after expr");
    }

    if (values.size() < 3)
        error(*previous(),
              "\"@extern\" expects the following values: @extern(name, ret, lib, ...args)");

    auto name = std::move(values.at(0));
    auto ret_type = std::move(values.at(1));
    auto lib = std::move(values.at(2));

    // remove name, ret and lib to keep only func params
    if (values.size() >= 3)
        values.erase(values.begin(), values.begin() + 3);

    return ast::make_expr<ast::extern_function_directive_expr>(name, ret_type, lib, values);
}

ast::expr_ref<ast::import_directive_expr> parser::parse_import_directive(void)
{
    auto paren = consume(token::kind::open_paren);
    if (!paren)
        error(*current(), "expected '(' after \"@import\"");

    auto value_expr = parse_expr();

    paren = consume(token::kind::close_paren);
    if (!paren)
        error(*current(), "unclosed import directive");
    return ast::make_expr<ast::import_directive_expr>(value_expr);
}

ast::expr_ref<ast::conditional_expr> parser::parse_cond(ast::conditional_expr::kind kind)
{
    using ck = ast::conditional_expr::kind;
    const auto str = (kind == ck::cond_if) ? "if" : "while";

    consume(token::kind::keyword);
    if (!consume(token::kind::open_paren))
        error(*previous(), "expected '(' after \"{}\".", str);

    auto next = current();
    if (!next || next->get_kind() == token::kind::close_paren)
        error(*previous(), "\"{}\" without condition is not allowed.", str);

    auto cond = parse_expr();

    if (!consume(token::kind::close_paren))
        error(*previous(), "expected ')' after condition.");

    next = current();
    if (!next || !next->is_block_start())
        error(*previous(), "expected a block after \"{}\".", str);

    advance();
    auto block = parse_block();
    if (!block)
        error(*previous(), "invalid block.");

    if (kind == ck::cond_while)
        return ast::make_expr<ast::conditional_expr>(
            kind, std::move(cond), std::move(block), nullptr);

    ast::expr_ref<ast::expr> else_branch = nullptr;
    if (is_keyword("else"))
    {
        advance();

        if (is_keyword("if"))
            else_branch = parse_cond(ck::cond_if);
        else
        {
            next = current();
            if (!next || !next->is_block_start())
                error(*previous(), "expected a block or 'if' after \"else\".");

            advance();
            else_branch = parse_block();
            if (!else_branch)
                error(*previous(), "invalid block.");
        }
    }

    return ast::make_expr<ast::conditional_expr>(
        kind, std::move(cond), std::move(block), std::move(else_branch));
}

ast::expr_ref<ast::conditional_expr> parser::parse_while(void)
{
    return parse_cond(ast::conditional_expr::kind::cond_while);
}

ast::expr_ref<ast::conditional_expr> parser::parse_if(void)
{
    return parse_cond(ast::conditional_expr::kind::cond_if);
}

ast::expr_ref<ast::extern_struct_directive_expr> parser::parse_extern_struct_directive()
{
    advance();

    auto name = parse_expr();
    if (!name)
        error(*previous(), "expected a name after \"struct\".");

    if (auto t = current(); !t || !t->is_block_start())
        error(*previous(), "expected 'do' after the struct name.");
    advance();

    std::vector<ast::extern_struct_directive_expr::field> fields;
    while (true)
    {
        auto t = current();
        if (!t)
            error(*previous(), "unterminated extern struct.");

        if (is_keyword("end") || t->get_kind() == token::kind::close_brace)
        {
            advance();
            break;
        }

        if (!is_keyword("let"))
            error(*t, "expected 'let' in an extern struct.");
        advance();

        auto field_name = parse_expr();
        if (!field_name)
            error(*previous(), "expected a field name.");

        if (!consume(token::kind::colon))
            error(*previous(), "expected ':' after the field name.");

        auto field_type = parse_expr();
        if (!field_type)
            error(*previous(), "expected a field type.");

        fields.push_back({std::move(field_name), std::move(field_type)});
    }

    if (fields.empty())
        error(*previous(), "extern struct has no fields.");

    return ast::make_expr<ast::extern_struct_directive_expr>(std::move(name), std::move(fields));
}

auto parser::parse_array(void) -> ast::expr_ref<ast::array_expr>
{
    advance(); // [

    std::vector<ast::expr_ref<ast::expr>> values;
    while (1)
    {
        auto next = current();
        if (!next)
            error(*previous(), "expected values or ']' (close bracket) after '[' (open bracket)");
        if (next->get_kind() == token::kind::close_bracket)
        {
            advance(); // ]
            break;
        }

        auto expr = parse_expr();
        if (!expr)
            error(*next, "failed to parse expr");
        values.push_back(std::move(expr));

        next = current();
        if (next)
        {
            if (next->get_kind() == token::kind::comma)
                advance(); // ,
            else if (next->get_kind() != token::kind::close_bracket)
                error(*previous(), "expected ',' (comma) or ']'(close bracket) after expr");
        }
    }
    return ast::make_expr<ast::array_expr>(std::move(values));
}

auto parser::parse_index_access(ast::expr_ref<ast::expr> left)
    -> ast::expr_ref<ast::index_access_expr>
{
    advance(); // [

    auto expr = parse_expr();
    if (!expr)
        error(*previous(), "failed to parse expr");

    auto tok = current();
    if (!tok || tok->get_kind() != token::kind::close_bracket)
        error((tok) ? *tok : *previous(), "expected ']' (close bracket) after index");
    advance(); // ]

    return ast::make_expr<ast::index_access_expr>(std::move(left), std::move(expr));
}

} // namespace kpp
