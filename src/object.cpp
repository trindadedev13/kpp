/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include "kpp/object/object.hpp"

#include <memory>
#include <print>
#include <string>
#include <vector>

#include "kpp/ast.hpp"
#include "kpp/function.hpp"
#include "kpp/method.hpp"
#include "kpp/object/o_method.hpp"
#include "kpp/object/o_string.hpp"

namespace kpp
{

auto obj::make_method(std::string const &name, obj::native_method_fn fn) -> obj::object_ref<object>
{
    return obj::make_method(nullptr, name, fn);
}

auto obj::make_method(obj::object_ref<object> self,
                      std::string const &name,
                      obj::native_method_fn fn) -> obj::object_ref<object>
{
    auto n = std::make_shared<native_function>(name, fn);
    auto f = function{n};
    auto m = method{self, f};
    return obj::make_object<obj::method_object>(m);
}

bool obj::is_true(obj::object_ref<object> obj)
{
    if (obj->get_type() == obj::get_null_type())
        return false;

    if (obj->get_type() == obj::get_bool_type())
        return obj::obj_cast<bool>(*obj);

    /** 0 -> false, 1 or greater -> true */
    if (obj->get_type() == obj::get_int_type())
        return obj::obj_cast<int>(*obj) != 0;
    return true;
}

/**** struct object ****/
object::object(obj::object_ref<obj::type_object> type_)
    : m_type{type_}
{
}

auto object::call_method(std::string const &name,
                         std::vector<obj::object_ref<object>> const &args,
                         invoker &visitor) -> std::expected<obj::object_ref<object>, std::string>
{
    obj::object_ref<object> found;
    if (auto it = methods.find(name); it != methods.end())
        found = it->second;
    else
        for (auto ty = m_type; ty; ty = ty->base)
            if (auto it = ty->methods.find(name); it != ty->methods.end())
            {
                found = it->second;
                break;
            }

    if (!found)
        return std::unexpected{std::format("undefined method: {}", name)};

    auto &m = obj::obj_cast<method &>(*found);
    return visitor.invoke_function(m.fn, shared_from_this(), args);
}

auto object::get_method(std::string const &name)
    -> std::expected<obj::object_ref<object>, std::string>
{
    obj::object_ref<object> found;

    if (auto it = methods.find(name); it != methods.end())
        found = it->second;
    else
        for (auto ty = m_type; ty; ty = ty->base)
            if (auto it = ty->methods.find(name); it != ty->methods.end())
            {
                found = it->second;
                break;
            }

    if (!found)
        return std::unexpected{std::format("undefined method: {}", name)};

    auto &m = obj::obj_cast<method &>(*found);
    method rebound{shared_from_this(), m.fn};
    return obj::make_object<obj::method_object>(std::move(rebound));
}

void object::define_method(std::string const &name, obj::object_ref<object> m)
{
    methods[name] = m;
}

auto object::find_method(std::string const &name)
    -> std::unordered_map<std::string, obj::object_ref<object>>::iterator
{
    return methods.find(name);
}

auto object::methods_end() -> std::unordered_map<std::string, obj::object_ref<object>>::iterator
{
    return methods.end();
}

auto object::list_methods(void) const -> std::vector<std::string>
{
    std::vector<std::string> vec;
    for (auto const &[_, v] : methods)
        vec.push_back(v->get_name());
    return vec;
}

void object::define_property(std::string const &name, obj::object_ref<object> value)
{
    properties[name] = value;
}

auto object::get_property(std::string const &name)
    -> std::expected<obj::object_ref<object>, std::string>
{
    if (auto it = properties.find(name); it != properties.end())
        return it->second;

    for (auto ty = m_type; ty; ty = ty->base)
        if (auto it = ty->properties.find(name); it != ty->properties.end())
            return it->second;

    return std::unexpected{std::format("undefined property: {}", name)};
}

auto object::set_property(std::string const &name, obj::object_ref<object> &value)
    -> std::expected<void, std::string>
{
    auto it = properties.find(name);
    if (it == properties.end())
        return std::unexpected{std::format("property {} not defined", name)};
    it->second = value;
    return {};
}

auto object::find_property(std::string const &name)
    -> std::unordered_map<std::string, obj::object_ref<object>>::iterator
{
    return properties.find(name);
}

auto object::properties_end() -> std::unordered_map<std::string, obj::object_ref<object>>::iterator
{
    return properties.end();
}

auto object::get_type(void) -> obj::object_ref<obj::type_object>
{
    return m_type;
}
auto object::get_type_c(void) const -> obj::object_ref<obj::type_object>
{
    return m_type;
}
void object::set_type(obj::object_ref<obj::type_object> type_)
{
    m_type = type_;
}

/**** struct type_object ****/
auto obj::type_object::get_static_property(std::string const &name)
    -> std::expected<obj::object_ref<object>, std::string>
{
    if (auto it = static_properties.find(name); it != static_properties.end())
        return it->second;
    if (base)
        return base->get_static_property(name);
    return std::unexpected{std::format("static property {} not defined", name)};
}

void obj::type_object::define_static_property(std::string const &name, obj::object_ref<object> p)
{
    static_properties[name] = p;
}

auto obj::type_object::set_static_property(std::string const &name, obj::object_ref<object> value)
    -> std::expected<void, std::string>
{
    auto it = static_properties.find(name);
    if (it == static_properties.end())
        return std::unexpected{std::format("property {} not defined", name)};
    it->second = value;
    return {};
}

static std::string join(std::vector<std::string> const &strs, std::string const &delimiter)
{
    std::string res;
    for (auto const &s : strs)
    {
        if (!res.empty())
            res += delimiter;
        res += s;
    }
    return res;
}

void obj::type_object::register_methods(obj::object_ref<type_object> to)
{
    to->define_method(
        "get_type",
        make_method("get_type",
                    [](object_ref<object> self, auto const &, invoker &) -> object_ref<object>
                    {
                        return self->get_type();
                    }));

    to->define_method(
        "to_str",
        make_method("to_str",
                    [](object_ref<object> self, auto const &, invoker &) -> object_ref<object>
                    {
                        return make_object<string_object>(self->to_str());
                    }));

    to->define_method(
        "get_name",
        make_method("get_name",
                    [](object_ref<object> self, auto const &, invoker &) -> object_ref<object>
                    {
                        return make_object<string_object>(self->get_name());
                    }));

    to->define_method(
        "repr",
        make_method("repr",
                    [](object_ref<object> self, auto const &, invoker &) -> object_ref<object>
                    {
                        return make_object<string_object>(self->repr());
                    }));

    to->define_method(
        "print_methods",
        make_method("print_methods",
                    [](object_ref<object> self, auto const &, invoker &) -> object_ref<object>
                    {
                        /** `Type::print_methods()` lists Type's methods; `value.print_methods()`
                         *  lists the methods of value's type. */
                        auto ty = std::dynamic_pointer_cast<type_object>(self);
                        if (!ty)
                            ty = self->get_type();
                        auto ms = ty->list_methods();
                        std::println("{} methods: ", ty->get_name());
                        for (auto const &m : ms)
                            std::println("  {}", m);
                        return make_object<string_object>(join(ms, ", "));
                    }));
}

obj::_types obj::deftypes = _types::create();

namespace
{
struct _bootstrap_methods
{
    _bootstrap_methods()
    {
        obj::deftypes.init_methods();
    }
} _bootstrap_methods_instance;
} // namespace

obj::_types obj::_types::create()
{
    static auto _cr =
        [](auto const &name, auto meta, auto base_ = nullptr) -> object_ref<type_object>
    {
        return make_object<type_object>(name, meta, base_);
    };

    _types ts;

    auto &meta_base = ts.builtin_types["type"] = _cr("type", nullptr, nullptr);
    meta_base->set_type(meta_base);

    ts.builtin_types["null"] = _cr("null", meta_base, meta_base);
    ts.builtin_types["int"] = _cr("int", meta_base, meta_base);
    ts.builtin_types["long"] = _cr("long", meta_base, meta_base);
    ts.builtin_types["bool"] = _cr("bool", meta_base, meta_base);
    ts.builtin_types["string"] = _cr("string", meta_base, meta_base);
    ts.builtin_types["block"] = _cr("block", meta_base, meta_base);
    ts.builtin_types["function"] = _cr("function", meta_base, meta_base);
    ts.builtin_types["method"] = _cr("method", meta_base, meta_base);
    ts.builtin_types["struct"] = _cr("struct", meta_base, meta_base);

    return ts;
}

void obj::_types::init_methods()
{
    for (auto &[_, t] : builtin_types)
        type_object::register_methods(t);
}

} // namespace kpp
