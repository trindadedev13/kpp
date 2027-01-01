/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#pragma once

#include <algorithm>

#include "kpp/interpreter.hpp"

namespace kpp
{

/** the arguments of a directive, by label or position. The names were already changed to text */
struct directive_args
{
    directive_args(ast::directive_expr const &expr,
                   args_t const &given,
                   std::vector<std::string> const &names)
        : values(names.size())
    {
        std::size_t next = 0;
        for (std::size_t i = 0; i < expr.args.size(); ++i)
        {
            auto const &label = expr.args[i].label;
            if (!label.empty())
            {
                auto it = std::find(names.begin(), names.end(), label);
                if (it == names.end())
                    panic("@{} has no argument named {}", expr.name, label);
                values[static_cast<std::size_t>(it - names.begin())] = given[i];
                continue;
            }
            while (next < values.size() && values[next])
                next++;
            if (next < values.size())
                values[next] = given[i];
            else
                rest.push_back(given[i]);
        }
    }

    std::string text(std::size_t i) const
    {
        return values[i] ? values[i]->to_str() : "";
    }

    args_t values;
    args_t rest;
};

} // namespace kpp
