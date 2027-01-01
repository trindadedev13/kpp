/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include "kpp/parser.hpp"

#include <cerrno>
#include <climits>
#include <cstdlib>
#include <optional>

#include "kpp/symbol.hpp"

namespace kpp
{

using tk = token::kind;
using ast::make_expr;

/** sets a member and restores it when leaving the scope */
template <typename T>
struct restore
{
    restore(T &ref_, T value)
        : ref{ref_},
          old{std::exchange(ref_, value)}
    {
    }
    ~restore()
    {
        ref = old;
    }
    T &ref;
    T old;
};

source_pos parser::position(token const &t) const
{
    return {m_filename,
            static_cast<std::uint32_t>(t.get_line()),
            static_cast<std::uint32_t>(t.get_column())};
}

token const &parser::advance()
{
    auto const &t = current();
    if (m_pos < m_fd->tokens.size())
        m_pos++;
    return t;
}

bool parser::accept(token::kind kind)
{
    if (!check(kind))
        return false;
    advance();
    return true;
}

bool parser::accept_keyword(char const *word)
{
    if (!is_keyword(word))
        return false;
    advance();
    return true;
}

static std::string describe(token const &t)
{
    if (t.get_kind() == tk::eof)
        return "end of file";
    if (t.get_kind() == tk::string_lit)
        return "string \"" + t.get_value() + "\"";
    return "'" + t.get_value() + "'";
}

token const &parser::expect(token::kind kind, char const *what)
{
    if (!check(kind))
        error(current(), "expected {}, got {}", what, describe(current()));
    return advance();
}

std::string parser::expect_member_name(char const *after)
{
    if (!check(tk::identifier) && !check(tk::keyword) && !check(tk::star))
        error(current(), "expected a name after '{}', got {}", after, describe(current()));
    return advance().get_value();
}

ast::program parser::parse(file_data const &fi)
{
    m_fd = &fi;
    m_filename = &symbol{fi.filename}.str();
    m_pos = 0;
    m_nesting = 0;

    ast::program program;
    while (!check(tk::eof))
    {
        if (record)
            record->statements.push_back(m_pos);
        program.body.push_back(parse_expr());
    }
    return program;
}

parser::expr_ptr parser::parse_expr()
{
    return parse_assignment();
}

parser::expr_ptr parser::parse_assignment()
{
    auto pos = here();
    auto left = parse_range();

    std::optional<binary_op> op;
    switch (current().get_kind())
    {
    case tk::equals:
        break;
    case tk::plus_equals:
        op = binary_op::add;
        break;
    case tk::minus_equals:
        op = binary_op::sub;
        break;
    case tk::star_equals:
        op = binary_op::mul;
        break;
    case tk::slash_equals:
        op = binary_op::div;
        break;
    case tk::percent_equals:
        op = binary_op::mod;
        break;
    case tk::and_equals:
        op = binary_op::bit_and;
        break;
    case tk::or_equals:
        op = binary_op::bit_or;
        break;
    case tk::xor_equals:
        op = binary_op::bit_xor;
        break;
    default:
        return left;
    }

    if (!dynamic_cast<ast::identifier_expr *>(left.get()) &&
        !dynamic_cast<ast::member_access_expr *>(left.get()) &&
        !dynamic_cast<ast::namespace_access_expr *>(left.get()) &&
        !dynamic_cast<ast::index_access_expr *>(left.get()))
        error(current(), "can't assign to this expression");

    advance();
    auto right = parse_assignment();
    return make_expr<ast::assignment_expr>(pos, std::move(left), std::move(right), op);
}

parser::expr_ptr parser::parse_range()
{
    auto pos = here();
    auto left = parse_or();
    if (!accept(tk::dot_dot))
        return left;
    return make_expr<ast::range_expr>(pos, std::move(left), parse_or());
}

parser::expr_ptr parser::parse_or()
{
    auto pos = here();
    auto left = parse_and();
    while (accept(tk::or_or))
        left = make_expr<ast::logical_expr>(pos, std::move(left), parse_and(), false);
    return left;
}

parser::expr_ptr parser::parse_and()
{
    auto pos = here();
    auto left = parse_binary(1);
    while (accept(tk::and_and))
        left = make_expr<ast::logical_expr>(pos, std::move(left), parse_binary(1), true);
    return left;
}

struct binary_info
{
    ast::binary_expr::op_kind op;
    int precedence;
};

/** unlike C, bitwise operators bind tighter than comparisons: `flags & 1 == 1` just works */
static std::optional<binary_info> to_binary(token::kind kind)
{
    using op = ast::binary_expr::op_kind;
    switch (kind)
    {
    case tk::equals_equals:
        return binary_info{op::equals, 1};
    case tk::bang_equals:
        return binary_info{op::not_equals, 1};
    case tk::less_than:
        return binary_info{op::less_than, 2};
    case tk::greater_than:
        return binary_info{op::greater_than, 2};
    case tk::less_equal:
        return binary_info{op::less_than_or_equal, 2};
    case tk::greater_equal:
        return binary_info{op::greater_than_or_equal, 2};
    case tk::pipe:
        return binary_info{op::bit_or, 3};
    case tk::caret:
        return binary_info{op::bit_xor, 4};
    case tk::ampersand:
        return binary_info{op::bit_and, 5};
    case tk::shift_left:
        return binary_info{op::shift_left, 6};
    case tk::shift_right:
        return binary_info{op::shift_right, 6};
    case tk::plus:
        return binary_info{op::add, 7};
    case tk::minus:
        return binary_info{op::sub, 7};
    case tk::star:
        return binary_info{op::mul, 8};
    case tk::slash:
        return binary_info{op::div, 8};
    case tk::percent:
        return binary_info{op::mod, 8};
    default:
        return {};
    }
}

parser::expr_ptr parser::parse_binary(int min_precedence)
{
    auto left = parse_unary();
    while (true)
    {
        auto info = to_binary(current().get_kind());
        if (!info || info->precedence < min_precedence)
            return left;
        /** these are unary operators as well */
        if ((check(tk::minus) || check(tk::ampersand)) && !continues_expression())
            return left;

        auto pos = here();
        advance();
        auto right = parse_binary(info->precedence + 1);
        left = make_expr<ast::binary_expr>(pos, std::move(left), std::move(right), info->op);
    }
}

parser::expr_ptr parser::parse_unary()
{
    using op = ast::unary_expr::op_kind;
    op kind;
    switch (current().get_kind())
    {
    case tk::bang:
        kind = op::logical_not;
        break;
    case tk::minus:
        kind = op::negate;
        break;
    case tk::tilde:
        kind = op::bit_not;
        break;
    case tk::ampersand:
        kind = op::address_accessor;
        break;
    default:
        return parse_postfix();
    }
    auto pos = here();
    advance();
    return make_expr<ast::unary_expr>(pos, kind, parse_unary());
}

parser::expr_ptr parser::parse_postfix()
{
    auto expr = parse_primary();
    while (true)
    {
        auto pos = here();
        switch (current().get_kind())
        {
        case tk::open_paren:
        {
            if (!continues_expression())
                return expr;
            advance();
            auto args = parse_list(tk::close_paren, "argument");
            expr = make_expr<ast::call_expr>(pos, std::move(expr), std::move(args));
            break;
        }
        case tk::open_bracket:
        {
            if (!continues_expression())
                return expr;
            advance();
            restore nested{m_nesting, 1};
            auto index = parse_expr();
            expect(tk::close_bracket, "']' after the index");
            expr = make_expr<ast::index_access_expr>(pos, std::move(expr), std::move(index));
            break;
        }
        case tk::less_than:
        {
            /** only names can be templates */
            if (!dynamic_cast<ast::identifier_expr *>(expr.get()) &&
                !dynamic_cast<ast::member_access_expr *>(expr.get()) &&
                !dynamic_cast<ast::namespace_access_expr *>(expr.get()))
                return expr;
            auto args = parse_template_args(false);
            if (!args)
                return expr;
            expr = make_expr<ast::template_expr>(pos, std::move(expr), std::move(*args));
            break;
        }
        case tk::dot:
            advance();
            expr = make_expr<ast::member_access_expr>(
                pos, std::move(expr), expect_member_name("."));
            break;
        case tk::colon:
            if (current(1).get_kind() != tk::colon)
                return expr;
            advance();
            advance();
            expr = make_expr<ast::namespace_access_expr>(
                pos, std::move(expr), expect_member_name("::"));
            break;
        default:
            return expr;
        }
    }
}

std::vector<parser::expr_ptr> parser::parse_list(token::kind close, char const *what)
{
    restore nested{m_nesting, 1};
    std::vector<expr_ptr> values;
    while (!accept(close))
    {
        values.push_back(parse_expr());
        if (!accept(tk::comma) && !check(close))
            error(current(),
                  "expected ',' or '{}' after {}, got {}",
                  close == tk::close_paren ? ")" : "]",
                  what,
                  describe(current()));
    }
    return values;
}

parser::expr_ptr parser::parse_primary()
{
    auto pos = here();
    auto const &t = current();

    switch (t.get_kind())
    {
    case tk::open_brace:
        return parse_block();
    case tk::open_paren:
    {
        advance();
        restore nested{m_nesting, 1};
        auto inner = parse_expr();
        expect(tk::close_paren, "')' after expression");
        return inner;
    }
    case tk::identifier:
        return make_expr<ast::identifier_expr>(pos, advance().get_value());
    case tk::directive:
        return parse_directive();
    case tk::bool_lit:
        return make_expr<ast::literal_expr<bool>>(pos, advance().get_value() == "true");
    case tk::string_lit:
    {
        auto value = advance().get_value();
        /** "a" "b" is "ab", like C */
        while (check(tk::string_lit))
            value += advance().get_value();
        return make_expr<ast::literal_expr<std::string>>(pos, std::move(value));
    }
    case tk::number_lit:
        return parse_number();
    case tk::open_bracket:
        return parse_brackets();
    case tk::keyword:
        return parse_keyword();
    default:
        error(t, "unexpected {}", describe(t));
    }
}

parser::expr_ptr parser::parse_number()
{
    auto pos = here();
    auto const &t = advance();
    auto text = t.get_value();

    bool const is_long = text.ends_with('L');
    if (is_long)
        text.pop_back();

    int base = 10;
    if (text.size() > 2 && text[0] == '0')
    {
        if (text[1] == 'x' || text[1] == 'X')
            base = 16;
        else if (text[1] == 'b' || text[1] == 'B')
            base = 2;
        else if (text[1] == 'o' || text[1] == 'O')
            base = 8;
        if (base != 10)
            text.erase(0, 2);
    }

    if (base == 10 && text.find_first_of(".eE") != std::string::npos)
        return make_expr<ast::literal_expr<double>>(pos, std::strtod(text.c_str(), nullptr));

    errno = 0;
    char *end = nullptr;
    auto value = std::strtoull(text.c_str(), &end, base);
    if (*end || text.empty())
        error(t, "invalid number {}", t.get_value());
    if (errno == ERANGE || (base == 10 && value > static_cast<unsigned long long>(LLONG_MAX)))
        error(t, "number {} is too big", t.get_value());

    if (!is_long && value <= INT_MAX)
        return make_expr<ast::literal_expr<int>>(pos, static_cast<int>(value));
    return make_expr<ast::literal_expr<long>>(pos, static_cast<long>(value));
}

parser::expr_ptr parser::parse_brackets()
{
    auto pos = here();
    advance(); // [
    restore nested{m_nesting, 1};

    /** [:] is an empty map */
    if (check(tk::colon) && current(1).get_kind() == tk::close_bracket)
    {
        advance();
        advance();
        return make_expr<ast::map_expr>(pos, std::vector<std::pair<expr_ptr, expr_ptr>>{});
    }
    if (accept(tk::close_bracket))
        return make_expr<ast::array_expr>(pos, ast::exprs{});

    auto first = parse_expr();
    if (!accept(tk::colon))
    {
        ast::exprs values;
        values.push_back(std::move(first));
        if (accept(tk::comma))
        {
            for (auto &v : parse_list(tk::close_bracket, "array value"))
                values.push_back(std::move(v));
        }
        else
            expect(tk::close_bracket, "',' or ']' after array value");
        return make_expr<ast::array_expr>(pos, std::move(values));
    }

    std::vector<std::pair<expr_ptr, expr_ptr>> entries;
    while (true)
    {
        auto value = parse_expr();
        entries.emplace_back(std::move(first), std::move(value));
        if (accept(tk::comma) && !check(tk::close_bracket))
        {
            first = parse_expr();
            expect(tk::colon, "':' after map key");
            continue;
        }
        expect(tk::close_bracket, "',' or ']' after map value");
        break;
    }
    return make_expr<ast::map_expr>(pos, std::move(entries));
}

parser::expr_ptr parser::parse_keyword()
{
    auto pos = here();
    auto const &t = current();
    auto const &word = t.get_value();

    if (word == "do")
        return parse_block();
    if (word == "work")
        return parse_function();
    if (word == "let")
        return parse_var_decl();
    if (word == "return")
        return parse_return();
    if (word == "struct" || word == "union")
        return parse_struct(false);
    if (word == "namespace")
        return parse_namespace();
    if (word == "if")
        return parse_if();
    if (word == "while")
        return parse_while();
    if (word == "for")
        return parse_for();
    if (word == "try")
        return parse_try();
    if (word == "super")
        return parse_super();
    if (word == "break" || word == "continue")
    {
        advance();
        return make_expr<ast::loop_control_expr>(pos, word == "break");
    }
    if (word == "throw")
    {
        advance();
        return make_expr<ast::throw_expr>(pos, parse_expr());
    }
    if (word == "null")
    {
        advance();
        return make_expr<ast::literal_expr<std::nullptr_t>>(pos, nullptr);
    }
    error(t, "unexpected keyword: {}", word);
}

ast::expr_ref<ast::block_expr> parser::parse_block()
{
    auto pos = here();
    bool const braces = advance().get_kind() == tk::open_brace;
    return parse_statements(m_pos - 1, pos, braces, {});
}

ast::expr_ref<ast::block_expr> parser::parse_body(std::size_t header, char const *after, stop_words stop_at)
{
    if (current().is_block_start())
    {
        auto pos = here();
        bool const braces = check(tk::open_brace);
        if (!braces && record)
            record->optional_do.push_back(m_pos);
        advance();
        return parse_statements(header, pos, braces, stop_at);
    }

    /** `if x then y end` in one line */
    bool const then = check(tk::identifier) && !current().starts_statement() &&
                      current().get_value() == "then";
    if (then)
        advance();
    else if (!current().starts_statement() && !previous().is_keyword("else") &&
             !previous().is_keyword("try") && previous().get_kind() != tk::close_paren &&
             !current().is_block_end())
        error(current(),
              "expected a line break after {}, got {}",
              after,
              describe(current()));
    return parse_statements(header, position(previous()), false, stop_at);
}

ast::expr_ref<ast::block_expr>
parser::parse_statements(std::size_t header, source_pos pos, bool braces, stop_words stop_at)
{
    restore nested{m_nesting, 0};
    int const declarations = m_declarations;
    auto const open = m_pos - 1;
    auto finish = [&](ast::exprs body, bool stopped)
    {
        m_stopped = stopped;
        if (record)
            record->blocks.push_back({header, open, m_pos});
        return make_expr<ast::block_expr>(pos, std::move(body), m_declarations != declarations);
    };

    ast::exprs body;
    while (!current().is_block_end())
    {
        if (!braces)
            for (auto const *word : stop_at)
                if (is_keyword(word))
                    return finish(std::move(body), true);
        if (check(tk::eof))
            error(current(),
                  "expected '{}' to close the block opened at line {}",
                  braces ? "}" : "end",
                  pos.line);
        if (record)
            record->statements.push_back(m_pos);
        body.push_back(parse_expr());
    }
    if (braces != check(tk::close_brace))
        error(current(),
              "the block opened at line {} must be closed with '{}', not '{}'",
              pos.line,
              braces ? "}" : "end",
              current().get_value());
    auto block = finish(std::move(body), false);
    advance();
    return block;
}

parser::expr_ptr parser::parse_condition()
{
    /** the line break matters even if the whole `if` is an argument of a call.
     *  Without parentheses, `{` always starts the block */
    restore nested{m_nesting, 0};
    return parse_expr();
}

/** the types until the '>'. `extra` are the ones from a `>>` that also closes the outer list */
bool parser::scan_template_args(std::size_t &at, std::string &out, int &extra) const
{
    auto kind = [&](std::size_t offset = 0)
    {
        return current(at + offset).get_kind();
    };
    while (true)
    {
        bool has_name = false;
        for (bool done = false; !done;)
        {
            /** `a < b` in a line, and the rest in other ones, is a comparison */
            if (current(at).starts_statement() && m_nesting == 0)
                return false;
            switch (kind())
            {
            case tk::identifier:
                if (has_name && !out.ends_with("::"))
                    out += " "; // unsigned int
                out += current(at++).get_value();
                has_name = true;
                break;
            case tk::colon:
                if (!has_name || kind(1) != tk::colon || kind(2) != tk::identifier)
                    return false;
                out += "::";
                at += 2;
                break;
            case tk::number_lit:
            case tk::bool_lit:
                if (has_name)
                    return false;
                out += current(at++).get_value();
                has_name = true;
                done = true;
                break;
            case tk::minus:
                if (has_name || kind(1) != tk::number_lit)
                    return false;
                out += "-";
                at++;
                break;
            case tk::star:
            case tk::ampersand:
                if (!has_name)
                    return false;
                out += kind() == tk::star ? "*" : "&";
                at++;
                break;
            case tk::less_than:
                if (!has_name)
                    return false;
                out += "<";
                at++;
                if (!scan_template_args(at, out, extra))
                    return false;
                out += ">";
                done = extra > 0;
                break;
            default:
                done = true;
            }
        }
        if (!has_name)
            return false;
        if (extra > 0)
        {
            extra--;
            return true;
        }
        if (kind() == tk::comma)
        {
            out += ", ";
            at++;
            continue;
        }
        if (kind() == tk::shift_right)
            extra = 1;
        else if (kind() != tk::greater_than)
            return false;
        at++;
        return true;
    }
}

std::optional<std::string> parser::parse_template_args(bool is_type)
{
    std::size_t at = 1;
    std::string out;
    int extra = 0;
    if (!scan_template_args(at, out, extra) || extra)
        return {};
    /** `a < b > (c)` isn't useful as a comparison, but `a < b > c` keeps being one */
    if (!is_type)
    {
        auto const &next = current(at);
        switch (next.get_kind())
        {
        case tk::open_paren:
        case tk::close_paren:
        case tk::close_bracket:
        case tk::close_brace:
        case tk::colon:
        case tk::comma:
        case tk::dot:
        case tk::eof:
            break;
        default:
            if (!next.starts_statement())
                return {};
        }
    }
    m_pos += at;
    return out;
}

ast::type_annotation parser::parse_type()
{
    ast::type_annotation type;
    if (current().is_block_start())
    {
        type.computed = parse_block();
        return type;
    }
    if (check(tk::string_lit))
    {
        type.text = advance().get_value();
        return type;
    }

    /** struct Node*, unsigned int, char[16], geo::Point */
    if (check(tk::keyword) && (is_keyword("struct") || is_keyword("union")))
        type.text = advance().get_value() + " ";
    type.text += expect(tk::identifier, "a type").get_value();
    while (true)
    {
        if (check(tk::identifier) && !current().starts_statement())
            type.text += " " + advance().get_value();
        else if (check(tk::colon) && current(1).get_kind() == tk::colon)
        {
            advance();
            advance();
            type.text += "::" + expect(tk::identifier, "a type").get_value();
        }
        else if (check(tk::less_than))
        {
            auto args = parse_template_args(true);
            if (!args)
                error(current(), "expected the types of the template after '<'");
            type.text += "<" + *args + ">";
        }
        else if (accept(tk::star))
            type.text += "*";
        else if (type.text.ends_with('>') && accept(tk::ampersand))
            type.text += "&";
        else if (check(tk::open_bracket) && !current().starts_statement())
        {
            advance();
            type.text += "[" + expect(tk::number_lit, "the array size").get_value() + "]";
            expect(tk::close_bracket, "']'");
        }
        else
            return type;
    }
}

std::vector<ast::param> parser::parse_params()
{
    expect(tk::open_paren, "'(' before the parameters");
    restore nested{m_nesting, 1};

    std::vector<ast::param> params;
    while (!accept(tk::close_paren))
    {
        if (!params.empty() && params.back().rest)
            error(current(), "'...' must be the last parameter");
        bool const rest = accept(tk::ellipsis);
        ast::param p{.name = expect(tk::identifier, "a parameter name").get_value(),
                     .type = {},
                     .default_value = nullptr,
                     .rest = rest};
        if (accept(tk::colon))
            p.type = parse_type();
        if (accept(tk::equals))
            p.default_value = parse_expr();
        else if (!rest && !params.empty() && params.back().default_value)
            error(current(), "parameter {} needs a default value too", p.name.str());
        params.push_back(std::move(p));

        if (!accept(tk::comma) && !check(tk::close_paren))
            error(current(), "expected ',' or ')' after parameter, got {}", describe(current()));
    }
    return params;
}

parser::expr_ptr parser::parse_function()
{
    auto const header = m_pos;
    auto pos = here();
    advance(); // work

    std::string name;
    bool const same_line = !current().starts_statement();
    if (same_line && (check(tk::identifier) || (check(tk::keyword) && !is_keyword("end") &&
                                                !current().is_block_start())))
    {
        name = advance().get_value();
        m_declarations++;
    }

    bool const outer_super = std::exchange(m_uses_super, false);
    /** the parentheses are optional without parameters */
    bool const no_params = current().starts_statement() || current().is_block_start() ||
                           current().is_block_end() || check(tk::arrow);
    auto params = no_params ? decltype(parse_params()){} : parse_params();
    ast::type_annotation ret_type;
    if (accept(tk::arrow))
        ret_type = parse_type();
    auto block = parse_body(header, "the parameters");

    /** a function inside a method can use the super of the method */
    bool const uses_super = m_uses_super;
    m_uses_super = outer_super || uses_super;

    return make_expr<ast::function_expr>(
        pos, std::move(name), std::move(params), std::move(ret_type), std::move(block), uses_super);
}

parser::expr_ptr parser::parse_var_decl()
{
    auto pos = here();
    advance(); // let
    m_declarations++;

    expr_ptr computed;
    std::string name;
    if (current().is_block_start())
        computed = parse_block();
    else if (check(tk::star))
        name = advance().get_value();
    else
        name = expect(tk::identifier, "a variable name after \"let\"").get_value();

    ast::type_annotation type;
    if (accept(tk::colon))
        type = parse_type();

    expr_ptr value;
    if (accept(tk::equals))
        value = parse_expr();
    else if (!type)
        error(current(), "variable {} needs a value or a type", name);

    auto node = make_expr<ast::var_decl_expr>(pos, name, std::move(type), std::move(value));
    node->computed_name = std::move(computed);
    return node;
}

parser::expr_ptr parser::parse_return()
{
    auto pos = here();
    advance(); // return
    if (current().starts_statement() || current().is_block_end() || check(tk::eof))
        return make_expr<ast::return_expr>(pos, nullptr);
    return make_expr<ast::return_expr>(pos, parse_expr());
}

parser::expr_ptr parser::parse_struct(bool is_extern)
{
    auto const header = m_pos;
    auto pos = here();
    bool const is_union = advance().get_value() == "union";
    m_declarations++;

    std::string name;
    expr_ptr computed;
    if (check(tk::identifier))
        name = advance().get_value();
    else if (is_extern && current().is_block_start())
        computed = parse_block();
    else
        error(current(), "expected a name after struct keyword, got {}", describe(current()));

    expr_ptr base;
    if (accept(tk::colon))
        base = parse_postfix();

    auto block = parse_body(header, "the name of the struct");
    for (auto const &e : block->body)
        if (!dynamic_cast<ast::var_decl_expr *>(e.get()) &&
            !dynamic_cast<ast::function_expr *>(e.get()))
            throw syntax_error{"only 'let' and 'work' are allowed inside a struct", e->pos};

    return make_expr<ast::struct_expr>(pos,
                                       std::move(name),
                                       std::move(computed),
                                       std::move(base),
                                       std::move(block),
                                       is_extern,
                                       is_union);
}

parser::expr_ptr parser::parse_namespace()
{
    auto const header = m_pos;
    auto pos = here();
    advance();
    m_declarations++;
    auto name = expect(tk::identifier, "a name after namespace").get_value();
    return make_expr<ast::namespace_expr>(pos, name, parse_body(header, "the name of the namespace"));
}

parser::expr_ptr parser::parse_if()
{
    auto const header = m_pos;
    using ck = ast::conditional_expr::kind;
    auto pos = here();
    advance(); // if, or elsif

    auto cond = parse_condition();
    auto block = parse_body(header, "the condition", {"else", "elsif"});
    bool const closed = !m_stopped;

    /** if x ... elsif y ... else ... end: all of them share the same `end` */
    expr_ptr else_branch;
    /** after an `end`, what comes in the next line belongs to the `if` that is outside */
    bool const finished =
        closed && previous().is_keyword("end") && current().starts_statement();
    if (finished)
        ;
    else if (is_keyword("elsif"))
        else_branch = parse_if();
    else if (accept_keyword("else"))
    {
        /** in another line, it's an `if` with an `end` of its own */
        if (is_keyword("if") && (closed || !current().starts_statement()))
            else_branch = parse_if();
        else
            else_branch = parse_body(m_pos - 1, "else");
    }
    return make_expr<ast::conditional_expr>(
        pos, ck::cond_if, std::move(cond), std::move(block), std::move(else_branch));
}

parser::expr_ptr parser::parse_while()
{
    auto const header = m_pos;
    auto pos = here();
    advance(); // while
    auto cond = parse_condition();
    auto block = parse_body(header, "the condition");
    return make_expr<ast::conditional_expr>(
        pos, ast::conditional_expr::kind::cond_while, std::move(cond), std::move(block), nullptr);
}

parser::expr_ptr parser::parse_for()
{
    auto const header = m_pos;
    auto pos = here();
    advance(); // for
    bool const paren = accept(tk::open_paren);
    restore nested{m_nesting, paren ? 1 : 0};

    symbol var = expect(tk::identifier, "a variable name after \"for\"").get_value();
    std::optional<symbol> second;
    if (accept(tk::comma))
        second = expect(tk::identifier, "a second variable name").get_value();
    if (!accept_keyword("in"))
        error(current(), "expected 'in', got {}", describe(current()));

    auto iterable = parse_expr();
    if (paren)
        expect(tk::close_paren, "')'");
    auto block = parse_body(header, "the for");
    return make_expr<ast::for_expr>(pos, var, second, std::move(iterable), std::move(block));
}

parser::expr_ptr parser::parse_try()
{
    auto const header = m_pos;
    auto pos = here();
    advance(); // try
    auto block = parse_body(header, "try", {"catch"});
    if (!accept_keyword("catch"))
        error(current(), "expected 'catch', got {}", describe(current()));

    auto const catch_at = m_pos - 1;
    std::optional<symbol> var;
    if (accept(tk::open_paren))
    {
        var = expect(tk::identifier, "the error variable").get_value();
        expect(tk::close_paren, "')'");
    }
    else if (check(tk::identifier) && !current().starts_statement() &&
             current().get_value() != "then")
        var = advance().get_value(); // catch e
    auto handler = parse_body(catch_at, "catch");
    return make_expr<ast::try_expr>(pos, std::move(block), var, std::move(handler));
}

parser::expr_ptr parser::parse_super()
{
    auto pos = here();
    advance(); // super
    m_uses_super = true;
    /** super(args) is super.initialize(args) */
    if (check(tk::open_paren))
        return make_expr<ast::super_expr>(pos, symbol{"initialize"});
    expect(tk::dot, "'.' or '(' after super");
    return make_expr<ast::super_expr>(pos, expect_member_name("super."));
}

parser::expr_ptr parser::parse_directive()
{
    auto pos = here();
    auto name = advance().get_value();
    m_declarations++;

    if (name == "extern" && (is_keyword("struct") || is_keyword("union")))
        return parse_struct(true);

    if (!check(tk::open_paren))
        error(current(), "expected '(' after \"@{}\"", name);
    advance();
    restore nested{m_nesting, 1};

    std::vector<ast::directive_expr::arg> args;
    while (!accept(tk::close_paren))
    {
        ast::directive_expr::arg arg;
        if (check(tk::identifier) && current(1).get_kind() == tk::equals)
        {
            arg.label = advance().get_value();
            advance();
        }
        arg.value = parse_expr();
        args.push_back(std::move(arg));
        if (!accept(tk::comma) && !check(tk::close_paren))
            error(current(), "expected ',' or ')', got {}", describe(current()));
    }
    return make_expr<ast::directive_expr>(pos, std::move(name), std::move(args));
}

} // namespace kpp
