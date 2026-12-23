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

#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "kpp/ffi/fn.hpp"
#include "kpp/invoker.hpp"
#include "kpp/object/object.hpp"

namespace kpp
{

namespace ast
{
struct function_expr;
}

struct native_function
{
    using fn_type = obj::native_method_fn;
    using callback_type = std::function<obj::object_ref<object>(
        obj::object_ref<object> self, std::vector<obj::object_ref<object>> const &args)>;

    std::string name;
    fn_type m_fn = nullptr;
    std::shared_ptr<ffi::fn> m_ffi_fn;
    std::optional<ffi::c_type> m_ret;
    callback_type m_callback;

    explicit native_function(std::string name_, fn_type fn = nullptr)
        : name{std::move(name_)},
          m_fn{std::move(fn)}
    {
    }

    native_function(std::string name_, std::shared_ptr<ffi::fn> f, ffi::c_type ret)
        : name{std::move(name_)},
          m_ffi_fn{std::move(f)},
          m_ret{ret}
    {
    }

    std::string get_name() const
    {
        return name;
    }

    auto get_ffi_fn() const -> std::optional<std::shared_ptr<ffi::fn>>
    {
        if (m_ffi_fn)
            return m_ffi_fn;
        return std::nullopt;
    }

    auto get_callback() const -> std::optional<callback_type>
    {
        if (m_callback)
            return m_callback;
        return std::nullopt;
    }

    void set_ffi_fn(std::shared_ptr<ffi::fn> f)
    {
        m_ffi_fn = std::move(f);
    }
    void set_callback(callback_type cb)
    {
        m_callback = std::move(cb);
    }
};

struct function
{
    using value_type = std::variant<ast::function_expr const *, std::shared_ptr<native_function>>;

    value_type m_value;

    explicit function(ast::function_expr const *expr)
        : m_value{expr}
    {
    }
    explicit function(std::shared_ptr<native_function> fn)
        : m_value{std::move(fn)}
    {
    }

    bool is_common() const
    {
        return std::holds_alternative<ast::function_expr const *>(m_value);
    }
    bool is_native() const
    {
        return !is_common();
    }

    ast::function_expr const *as_common() const
    {
        return std::get<ast::function_expr const *>(m_value);
    }
    std::shared_ptr<native_function> as_native() const
    {
        return std::get<std::shared_ptr<native_function>>(m_value);
    }

    std::string get_name(void) const;
    std::vector<std::string> const &get_params(void) const;

    obj::object_ref<object> operator()(obj::object_ref<object> self,
                                       std::vector<obj::object_ref<object>> const &args,
                                       invoker &v) const
    {
        return as_native()->m_fn(self, args, v);
    }
};

} // namespace kpp