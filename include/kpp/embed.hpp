/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
/*
 * Runs Kilate++ from C++ with normal C++ types:
 *
 *     kpp::engine k;
 *     k.set("add", [](int a, int b) { return a + b; });
 *     k.set("name", "world");
 *     int n = k.eval<int>("add(1, 2)");
 *
 * Everything throws kpp::script_error. For more control, k.in is the interpreter.
 */
#pragma once

#include <concepts>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "kpp/interpreter.hpp"

namespace kpp
{

template <typename T>
struct converter;

/** C++ value -> object */
template <typename T>
object_ref to_object(T &&v)
{
    return converter<std::decay_t<T>>::to(std::forward<T>(v));
}
/** object -> C++ value, throws if it isn't one */
template <typename T>
T from_object(object_ref const &o)
{
    return converter<std::decay_t<T>>::from(o);
}

template <>
struct converter<object_ref>
{
    static object_ref to(object_ref v)
    {
        return v ? v : obj::null();
    }
    static object_ref from(object_ref const &o)
    {
        return o;
    }
};

template <>
struct converter<bool>
{
    static object_ref to(bool v)
    {
        return obj::boolean(v);
    }
    static bool from(object_ref const &o)
    {
        return obj::is_true(o);
    }
};

template <std::integral T>
struct converter<T>
{
    static object_ref to(T v)
    {
        return obj::number(static_cast<long long>(v));
    }
    static T from(object_ref const &o)
    {
        long long v = 0;
        if (!obj::to_integer(o, v))
            panic("expected an integer, got {}", o->type()->name);
        return static_cast<T>(v);
    }
};

template <std::floating_point T>
struct converter<T>
{
    static object_ref to(T v)
    {
        return obj::real(static_cast<double>(v));
    }
    static T from(object_ref const &o)
    {
        double v = 0;
        if (!obj::to_real(o, v))
            panic("expected a number, got {}", o->type()->name);
        return static_cast<T>(v);
    }
};

template <>
struct converter<std::string>
{
    static object_ref to(std::string v)
    {
        return obj::string(std::move(v));
    }
    static std::string from(object_ref const &o)
    {
        auto *s = obj::as<obj::string_object>(o);
        if (!s)
            panic("expected a string, got {}", o->type()->name);
        return s->value;
    }
};
template <>
struct converter<char const *>
{
    static object_ref to(char const *v)
    {
        return v ? obj::string(v) : obj::null();
    }
};
template <>
struct converter<std::string_view>
{
    static object_ref to(std::string_view v)
    {
        return obj::string(std::string{v});
    }
};

template <typename T>
struct converter<std::vector<T>>
{
    static object_ref to(std::vector<T> const &v)
    {
        args_t values;
        for (auto const &i : v)
            values.push_back(to_object(static_cast<T>(i)));
        return obj::array(std::move(values));
    }
    static std::vector<T> from(object_ref const &o)
    {
        auto *a = obj::as<obj::array_object>(o);
        if (!a)
            panic("expected an array, got {}", o->type()->name);
        std::vector<T> out;
        for (auto const &i : a->values)
            out.push_back(from_object<T>(i));
        return out;
    }
};

/** nothing is null */
template <typename T>
struct converter<std::optional<T>>
{
    static object_ref to(std::optional<T> const &v)
    {
        return v ? to_object(*v) : obj::null();
    }
    static std::optional<T> from(object_ref const &o)
    {
        if (o->kind() == object_kind::null)
            return std::nullopt;
        return from_object<T>(o);
    }
};

/** any function or lambda, except generic ones */
template <typename Ret, typename... Args>
object_ref make_function(std::string const &name, std::function<Ret(Args...)> fn)
{
    return obj::native_function(
        name,
        [name, fn = std::move(fn)](
            interpreter &, object_ref const &, args_t const &args) -> object_ref
        {
            check_args(name.c_str(), args, sizeof...(Args), sizeof...(Args));
            return [&]<std::size_t... I>(std::index_sequence<I...>) -> object_ref
            {
                (void)args;
                if constexpr (std::is_void_v<Ret>)
                {
                    fn(from_object<Args>(args[I])...);
                    return obj::null();
                }
                else
                    return to_object(fn(from_object<Args>(args[I])...));
            }(std::index_sequence_for<Args...>{});
        },
        true);
}

struct engine
{
    interpreter in;

    template <typename T = object_ref>
    T eval(std::string const &source)
    {
        return result<T>(in.eval(source));
    }
    template <typename T = object_ref>
    T run_file(std::string const &path)
    {
        return result<T>(in.run_file(path));
    }
    template <typename T = object_ref>
    T get(std::string const &name)
    {
        auto v = in.get_global(name);
        if (!v)
            panic("there's no global named {}", name);
        return result<T>(v);
    }
    /** a value or a function */
    template <typename T>
    void set(std::string const &name, T &&v)
    {
        if constexpr (requires { std::function{std::forward<T>(v)}; })
            in.set_global(name, make_function(name, std::function{std::forward<T>(v)}));
        else
            in.set_global(name, to_object(std::forward<T>(v)));
    }
    /** calls a function of the language: k.call<int>("add", 1, 2) */
    template <typename T = object_ref, typename... Args>
    T call(std::string const &name, Args &&...args)
    {
        return result<T>(in.call(get(name), {to_object(std::forward<Args>(args))...}));
    }

private:
    template <typename T>
    static T result(object_ref const &o)
    {
        if constexpr (!std::is_void_v<T>)
            return from_object<T>(o);
    }
};

} // namespace kpp
