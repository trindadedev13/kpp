/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#pragma once

#include <cstddef>
#include <deque>
#include <expected>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "kpp/ast.hpp"
#include "kpp/scope.hpp"
#include "kpp/ffi/struct.hpp"
#include "kpp/object/object.hpp"

namespace kpp::obj
{

struct module_object : public object
{
    module_object(std::string path_)
        : object{obj::get_type_type()},
          path{std::move(path_)}
    {
    }

    std::string get_name() const override
    {
        return "module";
    }

    std::string to_str() const override
    {
        return repr();
    }

    std::string repr() const override
    {
        return std::format("<module {}>", path);
    }

    std::string path;
    scope globals;
    ast::program program; // functions point into this AST
    bool loading = true;
};

} // namespace kpp::obj