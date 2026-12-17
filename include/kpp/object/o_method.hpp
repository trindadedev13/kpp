/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#pragma once

#include <format>
#include <string>

#include "kpp/method.hpp"
#include "kpp/object/object.hpp"

namespace kpp::obj
{

template <>
inline method &obj_cast<method &>(object &value);

struct method_object : public object
{
    explicit method_object(method fn)
        : object{get_method_type()},
          m_value(std::move(fn))
    {
    }

    std::string get_name(void) const override
    {
        return m_value.fn.get_name();
    }
    std::string to_str() const override
    {
        return repr();
    }
    std::string repr() const override
    {
        return std::format("<method {}>", get_name());
    }

    method &get_value()
    {
        return m_value;
    }

private:
    method m_value;
};

template <>
inline method &obj_cast<method &>(object &value)
{
    return static_cast<method_object &>(value).get_value();
}

} // namespace kpp::obj