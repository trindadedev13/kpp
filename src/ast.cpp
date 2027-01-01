/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include "kpp/ast.hpp"

#include <algorithm>

namespace kpp::ast
{

void print_node(std::string &out,
                std::string const &prefix,
                bool is_last,
                std::string const &label,
                std::vector<expr const *> const &children)
{
    out += prefix;
    out += is_last ? "└── " : "├── ";
    out += label + "\n";

    auto child_prefix = prefix + (is_last ? "    " : "│   ");
    auto last = std::find_if(children.rbegin(),
                             children.rend(),
                             [](auto *c)
                             {
                                 return c != nullptr;
                             });
    for (auto &child : children)
        if (child)
            child->print_tree(out, child_prefix, &child == &*last);
}

static std::vector<expr const *> pointers(exprs const &list, expr const *first = nullptr)
{
    std::vector<expr const *> out;
    if (first)
        out.push_back(first);
    for (auto const &e : list)
        out.push_back(e.get());
    return out;
}

std::vector<expr const *> block_expr::children() const
{
    return pointers(body);
}

std::vector<expr const *> call_expr::children() const
{
    return pointers(args, callee.get());
}

std::vector<expr const *> array_expr::children() const
{
    return pointers(values);
}

std::vector<expr const *> map_expr::children() const
{
    std::vector<expr const *> out;
    for (auto const &[k, v] : entries)
    {
        out.push_back(k.get());
        out.push_back(v.get());
    }
    return out;
}

std::vector<expr const *> directive_expr::children() const
{
    std::vector<expr const *> out;
    for (auto const &a : args)
        out.push_back(a.value.get());
    return out;
}

function_expr::function_expr(std::string name_,
                             std::vector<param> params_,
                             type_annotation ret_type_,
                             expr_ref<block_expr> block_,
                             bool uses_super_)
    : name{std::move(name_)},
      params{std::move(params_)},
      ret_type{std::move(ret_type_)},
      block{std::move(block_)},
      uses_super{uses_super_}
{
    for (auto const &p : params)
        if (p.rest || p.default_value)
            simple = false;
        else
            required++;
}

std::string function_expr::label() const
{
    std::string out = "function " + (name.empty() ? "<anonymous>" : name) + "(";
    for (auto const &p : params)
    {
        if (&p != &params.front())
            out += ", ";
        out += (p.rest ? "..." : "") + p.name.str() + (p.type.text.empty() ? "" : ": " + p.type.text);
    }
    return out + ")";
}

using op = binary_expr::op_kind;

char const *binary_expr::op_text(op_kind kind)
{
    static constexpr char const *names[]{
        "+", "-", "*", "/", "%", "&", "|", "^", "<<", ">>", "==", "!=", ">", "<", ">=", "<="};
    return names[static_cast<int>(kind)];
}

symbol binary_expr::op_method(op_kind kind)
{
    /** the comparisons are all built from equals and less_than */
    static symbol const names[]{"plus",
                                "minus",
                                "times",
                                "div",
                                "mod",
                                "bit_and",
                                "bit_or",
                                "bit_xor",
                                "shift_left",
                                "shift_right",
                                "equals",
                                "equals",
                                "less_than",
                                "less_than",
                                "less_than",
                                "less_than"};
    return names[static_cast<int>(kind)];
}

} // namespace kpp::ast
