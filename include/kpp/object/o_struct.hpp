/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#pragma once

#include <expected>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "kpp/object/object.hpp"

namespace kpp::obj
{

struct struct_object : object
{
    explicit struct_object(obj::object_ref<obj::type_object> type_)
        : object{std::move(type_)}
    {
        register_methods();
    }

    std::string get_name() const override
    {
        return get_type_c()->get_name();
    }

    std::string repr() const override
    {
        return std::format("<struct {}>", get_name());
    }

    std::string to_str() const override {
        return to_str(0);
    }

    void define_property(std::string const &name, obj::object_ref<object> value) override;

    auto set_property(std::string const &name, obj::object_ref<object> &value)
        -> std::expected<void, std::string> override;

    auto get_property(std::string const &name)
        -> std::expected<obj::object_ref<object>, std::string> override;

    std::vector<std::string> list_property_names() const;

    void register_methods(void);

private:
    std::unordered_map<std::string, obj::object_ref<object>> m_properties;

    std::string to_str(std::size_t indent) const;
};

} // namespace kpp::obj