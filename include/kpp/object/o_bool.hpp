/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#pragma once

#include <format>
#include <string>

#include "kpp/object/object.hpp"

namespace kpp::obj
{

template <>
inline bool obj_cast<bool>(object &value);

struct bool_object : public object
{
    explicit bool_object(bool value)
        : object{get_bool_type()},
          m_value(value)
    {
    }

    std::string get_name(void) const override
    {
        return "bool";
    }
    std::string to_str() const override
    {
        return std::to_string(m_value);
    }
    std::string repr() const override
    {
        return std::format("<bool {}>", m_value);
    }

    bool get_value()
    {
        return m_value;
    }

private:
    bool m_value;
};

template <>
inline bool obj_cast<bool>(object &value)
{
    return static_cast<bool_object &>(value).get_value();
}

} // namespace kpp::obj
