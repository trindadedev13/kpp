/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#pragma once

#include <format>
#include <memory>
#include <string>

#include "kpp/function.hpp"
#include "kpp/object/object.hpp"

namespace kpp::obj
{

template <>
inline function &obj_cast<function &>(object &value);

struct function_object : public object
{
    explicit function_object(function fn)
        : object{get_function_type()},
          m_value(std::move(fn))
    {
    }

    explicit function_object(std::shared_ptr<native_function> n)
        : object{get_function_type()},
          m_value{function{std::move(n)}}
    {
    }

    std::string get_name(void) const override
    {
        return m_value.get_name();
    }
    std::string to_str() const override
    {
        return repr();
    }
    std::string repr() const override
    {
        return std::format("<function {}>", m_value.get_name());
    }

    function &get_value()
    {
        return m_value;
    }

private:
    function m_value;
};

template <>
inline function &obj_cast<function &>(object &value)
{
    return static_cast<function_object &>(value).get_value();
}

} // namespace kpp::obj