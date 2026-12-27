/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#pragma once

#include <expected>
#include <format>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace kpp
{

struct object;

// invoker depends on object, so we forward declares it
struct invoker;

namespace obj
{

struct type_object;
struct method_object;

template <typename T>
T obj_cast(object &);

template <typename T>
using object_ref = std::shared_ptr<T>;

template <std::derived_from<object> T, typename... Args>
object_ref<T> make_object(Args &&...args)
{
    return std::make_shared<T>(std::forward<Args>(args)...);
}

using native_method_fn = std::function<object_ref<object>(
    object_ref<object> self, std::vector<object_ref<object>> const &args, invoker &visitor)>;

auto make_method(std::string const &name, native_method_fn fn) -> object_ref<object>;
auto make_method(object_ref<object> self, std::string const &name, native_method_fn fn)
    -> object_ref<object>;

/** check if the object is true
 *  it follows almost the same logic as C.
 *  null_object -> false.
 *  0 -> false, and any integer greater than 0 is true.
 *  and if it's a bool_object, we just return the value.
 */
bool is_true(object_ref<object> obj);

} // namespace obj

struct object : public std::enable_shared_from_this<object>
{
    virtual ~object() = default;

    std::unordered_map<std::string, obj::object_ref<object>> methods;
    std::unordered_map<std::string, obj::object_ref<object>> properties;

    virtual std::string get_name() const = 0;
    virtual std::string to_str() const = 0;
    virtual std::string repr() const = 0;

    virtual auto call_method(std::string const &name,
                             std::vector<obj::object_ref<object>> const &args,
                             invoker &inv) -> std::expected<obj::object_ref<object>, std::string>;
    virtual auto get_method(std::string const &name)
        -> std::expected<obj::object_ref<object>, std::string>;
    virtual void define_method(std::string const &name, obj::object_ref<object> m);
    auto find_method(std::string const &name)
        -> std::unordered_map<std::string, obj::object_ref<object>>::iterator;
    auto methods_end() -> std::unordered_map<std::string, obj::object_ref<object>>::iterator;
    virtual auto list_methods() -> std::vector<obj::object_ref<object>>;

    virtual auto get_property(std::string const &name)
        -> std::expected<obj::object_ref<object>, std::string>;
    virtual void define_property(std::string const &name, obj::object_ref<object> value);
    virtual auto set_property(std::string const &name, obj::object_ref<object> &value)
        -> std::expected<void, std::string>;
    auto find_property(std::string const &name)
        -> std::unordered_map<std::string, obj::object_ref<object>>::iterator;
    auto properties_end() -> std::unordered_map<std::string, obj::object_ref<object>>::iterator;

    auto get_type() -> obj::object_ref<obj::type_object>;
    auto get_type_c() const -> obj::object_ref<obj::type_object>;
    void set_type(obj::object_ref<obj::type_object> type_);

protected:
    explicit object(obj::object_ref<obj::type_object>);
    obj::object_ref<obj::type_object> m_type;
};

namespace obj
{

struct type_object : public object
{
    std::string name;
    object_ref<type_object> base;

    std::unordered_map<std::string, object_ref<object>> static_properties;

    type_object(std::string name_,
                object_ref<type_object> meta_,
                object_ref<type_object> base_ = nullptr)
        : object{meta_},
          name{std::move(name_)},
          base{std::move(base_)}
    {
    }

    std::string get_name() const override
    {
        return name;
    }
    std::string to_str() const override
    {
        return get_name();
    }
    std::string repr() const override
    {
        return std::format("<type {}>", get_name());
    }

    auto get_static_property(std::string const &name)
        -> std::expected<object_ref<object>, std::string>;
    void define_static_property(std::string const &name, object_ref<object>);
    auto set_static_property(std::string const &name, object_ref<object>)
        -> std::expected<void, std::string>;

    static void register_methods(object_ref<type_object> to);
};

struct _types
{
    std::unordered_map<std::string, object_ref<type_object>> builtin_types;
    std::unordered_map<std::string, object_ref<type_object>> user_types;

    static auto create() -> _types;
    void init_methods();
};

extern _types deftypes;

static inline auto get_builtin_type(std::string const &name)
    -> std::expected<object_ref<type_object>, std::string>
{
    auto t = deftypes.builtin_types.find(name);
    if (t != deftypes.builtin_types.end())
        return t->second;
    return std::unexpected{std::format("no built-in type named {}", name)};
}

static inline auto get_user_type(std::string const &name)
    -> std::expected<object_ref<type_object>, std::string>
{
    auto t = deftypes.user_types.find(name);
    if (t != deftypes.user_types.end())
        return t->second;
    return std::unexpected{std::format("no user type named {}", name)};
}

static inline object_ref<type_object> get_type_type()
{
    return get_builtin_type("type").value_or(nullptr);
}

static inline object_ref<type_object> get_null_type()
{
    return get_builtin_type("null").value_or(nullptr);
}

static inline object_ref<type_object> get_int_type()
{
    return get_builtin_type("int").value_or(nullptr);
}

static inline object_ref<type_object> get_long_type()
{
    return get_builtin_type("long").value_or(nullptr);
}

static inline object_ref<type_object> get_bool_type()
{
    return get_builtin_type("bool").value_or(nullptr);
}

static inline object_ref<type_object> get_string_type()
{
    return get_builtin_type("string").value_or(nullptr);
}

static inline object_ref<type_object> get_block_type()
{
    return get_builtin_type("block").value_or(nullptr);
}

static inline object_ref<type_object> get_function_type()
{
    return get_builtin_type("function").value_or(nullptr);
}

static inline object_ref<type_object> get_method_type()
{
    return get_builtin_type("method").value_or(nullptr);
}

static inline object_ref<type_object> get_struct_type()
{
    return get_builtin_type("struct").value_or(nullptr);
}

static inline object_ref<type_object> get_array_type()
{
    return get_builtin_type("array").value_or(nullptr);
}

static inline auto get_type(std::string const &name)
    -> std::expected<object_ref<object>, std::string>
{
    if (auto b = get_builtin_type(name))
        return b;
    return get_user_type(name);
}

} // namespace obj
} // namespace kpp

template <>
struct std::formatter<kpp::obj::type_object> : std::formatter<std::string>
{
    auto format(kpp::obj::type_object const &to, format_context &ctx) const
    {
        return std::formatter<std::string>::format(to.repr(), ctx);
    }
};
