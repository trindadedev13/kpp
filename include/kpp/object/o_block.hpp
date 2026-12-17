/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#pragma once

#include <string>

#include "kpp/ast.hpp"
#include "kpp/object/object.hpp"

namespace kpp::obj
{

struct block_object : public object
{
    explicit block_object(ast::block_expr const *block)
        : object{get_block_type()},
          m_value(block)
    {
    }

    std::string get_name(void) const override
    {
        return "block";
    }

    std::string to_str() const override
    {
        return repr();
    }

    std::string repr() const override
    {
        return "<block>";
    }

    ast::block_expr const *get_value() const
    {
        return m_value;
    }

private:
    ast::block_expr const *m_value;
};

template <>
inline ast::block_expr const *obj_cast<ast::block_expr const *>(object &value)
{
    return static_cast<block_object &>(value).get_value();
}

} // namespace kpp::obj