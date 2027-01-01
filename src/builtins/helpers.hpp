/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
/*
 * Shared by the files that define the built-in types and functions.
 */
#pragma once

#include "kpp/interpreter.hpp"
#include "kpp/object.hpp"

namespace kpp::builtins
{

using obj::as;

void register_objects();
void register_numbers(interpreter &in);
void register_strings();
void register_collections();
void register_pointers(interpreter &in);
void register_globals(interpreter &in);

/** `self` as a T. Type::method(x) can be called with anything, so it's always checked */
template <typename T>
T &self_as(object_ref const &self)
{
    if (auto *s = as<T>(self))
        return *s;
    panic("the first argument can't be {}", self->repr());
}

inline long long integer_arg(char const *name, object_ref const &v)
{
    long long i = 0;
    if ((v->kind() != object_kind::int_ && v->kind() != object_kind::long_) ||
        !obj::to_integer(v, i))
        panic("{} expects an integer, got {}", name, v->type()->name);
    return i;
}

inline std::string const &string_arg(char const *name, object_ref const &v)
{
    auto *s = as<obj::string_object>(v);
    if (!s)
        panic("{} expects a string, got {}", name, v->type()->name);
    return s->value;
}

/** start and end of a slice, negative values are counted from the end */
inline std::pair<std::size_t, std::size_t> slice_args(args_t const &args, std::size_t size)
{
    check_args("slice", args, 1, 2);
    auto const count = static_cast<long long>(size);
    auto position = [&](object_ref const &v)
    {
        auto i = integer_arg("slice", v);
        if (i < 0)
            i += count;
        return std::min(std::max(i, 0LL), count);
    };
    auto const from = position(args[0]);
    auto const to = args.size() > 1 ? position(args[1]) : count;
    return {static_cast<std::size_t>(from), static_cast<std::size_t>(std::max(from, to))};
}

} // namespace kpp::builtins
