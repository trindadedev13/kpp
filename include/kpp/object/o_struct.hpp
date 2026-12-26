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

#include "kpp/ffi/struct.hpp"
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

    std::string to_str() const override
    {
        return to_str(0);
    }

    void define_property(std::string const &name, obj::object_ref<object> value) override;

    auto set_property(std::string const &name, obj::object_ref<object> &value)
        -> std::expected<void, std::string> override;

    auto get_property(std::string const &name)
        -> std::expected<obj::object_ref<object>, std::string> override;

    std::vector<std::string> list_property_names() const;

    void register_methods(void);

    /** turns this object into an extern struct: its fields live in m_buffer */
    void bind_layout(std::shared_ptr<ffi::struct_layout> layout)
    {
        m_buffer.assign(layout->size, std::byte{0});
        m_layout = std::move(layout);
    }

    std::shared_ptr<ffi::struct_layout> const &layout() const
    {
        return m_layout;
    }

    std::byte *data()
    {
        return m_buffer.data();
    }

private:
    std::unordered_map<std::string, obj::object_ref<object>> m_properties;

    std::shared_ptr<ffi::struct_layout> m_layout;
    std::vector<std::byte> m_buffer;
    /** keeps alive the strings pointed to by pointer fields */
    std::unordered_map<std::string, std::deque<std::string>> m_field_strings;

    ffi::field_desc const *find_field(std::string const &name) const;
    void write_field(ffi::field_desc const &f, object_ref<object> const &value);

    std::string to_str(std::size_t indent) const;
};

} // namespace kpp::obj