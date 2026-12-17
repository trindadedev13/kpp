/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#pragma once

#include <string>

#include "kpp/object/object.hpp"

namespace kpp::obj
{

struct null_object : public object
{
    null_object()
        : object{get_null_type()}
    {
    }

    std::string get_name(void) const override
    {
        return "null";
    }

    std::string to_str() const override
    {
        return repr();
    }

    std::string repr() const override
    {
        return "<null>";
    }
};

template <>
inline std::nullptr_t obj_cast<std::nullptr_t>(object &)
{
    return nullptr;
}

} // namespace kpp::obj