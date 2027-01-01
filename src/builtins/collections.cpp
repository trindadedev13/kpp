/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include <algorithm>

#include "helpers.hpp"

namespace kpp::builtins
{

/** calls `fn` with the value, and the position too if it has a second parameter */
static object_ref call_item(interpreter &in, object_ref const &fn, object_ref v, std::size_t i)
{
    auto const *f = as<obj::function_object>(fn) ? &static_cast<obj::function_object &>(*fn).fn
                    : as<obj::method_object>(fn) ? &static_cast<obj::method_object &>(*fn).fn()
                                                 : nullptr;
    std::size_t const wanted = fn->kind() == object_kind::method ? 3 : 2;
    if (f && f->expr && f->expr->params.size() >= wanted)
        return in.call(fn, {std::move(v), obj::number(static_cast<long long>(i))});
    return in.call(fn, {std::move(v)});
}

/** std::sort isn't safe when the comparison is wrong, and this one is written by the user */
static void merge_sort(args_t &values, std::function<bool(object_ref const &, object_ref const &)> less)
{
    args_t other(values.size());
    for (std::size_t width = 1; width < values.size(); width *= 2)
    {
        for (std::size_t from = 0; from < values.size(); from += width * 2)
        {
            auto const mid = std::min(from + width, values.size());
            auto const end = std::min(from + width * 2, values.size());
            for (auto a = from, b = mid, out = from; out < end; ++out)
                other[out] = a < mid && (b >= end || !less(values[b], values[a])) ? values[a++]
                                                                                 : values[b++];
        }
        std::swap(values, other);
    }
}

static std::size_t position(char const *name, object_ref const &v, std::size_t size)
{
    auto const i = integer_arg(name, v);
    auto const real = i < 0 ? i + static_cast<long long>(size) : i;
    if (real < 0 || static_cast<std::size_t>(real) >= size)
        panic("index out of bounds: {}, the size is {}", i, size);
    return static_cast<std::size_t>(real);
}

static void register_array()
{
    auto *type = obj::types().array;
    type->allocate = [](obj::type_object *t)
    {
        return obj::make_object<obj::array_object>(args_t{}, t);
    };
    /** array("abc"), array(map), array(anything with size and at) */
    type->convert = [](interpreter &in, object_ref const &, args_t const &args)
    {
        check_args("array", args, 0, 1);
        if (args.empty())
            return obj::array();
        if (auto *a = as<obj::array_object>(args[0]))
            return obj::array(a->values);
        if (args[0]->kind() == object_kind::string)
            return in.call_method(args[0], "chars", {});
        if (args[0]->kind() == object_kind::map)
            return in.call_method(args[0], "keys", {});
        args_t out;
        long long size = 0;
        if (!obj::to_integer(in.call_method(args[0], "size", {}), size))
            panic("size must return an integer");
        for (long long i = 0; i < size; ++i)
            out.push_back(in.get_index(args[0], obj::number(i)));
        return obj::array(std::move(out));
    };

    using fn_t = std::function<object_ref(
        interpreter &, object_ref const &self, args_t &values, args_t const &args)>;
    auto def = [&](char const *name, std::size_t min, std::size_t max, fn_t fn)
    {
        type->define_method(name,
                            [=](interpreter &in, object_ref const &self, args_t const &args)
                            {
                                check_args(name, args, min, max);
                                return fn(
                                    in, self, self_as<obj::array_object>(self).values, args);
                            });
    };

    auto size = [](interpreter &, object_ref const &, args_t &values, args_t const &)
    {
        return obj::number(static_cast<long long>(values.size()));
    };
    def("size", 0, 0, size);
    def("get_len", 0, 0, size);
    auto get = [](interpreter &, object_ref const &, args_t &values, args_t const &args)
    {
        return values[position("get", args[0], values.size())];
    };
    def("get", 1, 1, get);
    def("at", 1, 1, get);
    auto set = [](interpreter &, object_ref const &, args_t &values, args_t const &args)
    {
        auto old = std::exchange(values[position("set", args[0], values.size())], args[1]);
        return args[1];
    };
    def("set", 2, 2, set);
    def("set_at", 2, 2, set);
    auto push = [](interpreter &, object_ref const &self, args_t &values, args_t const &args)
    {
        values.insert(values.end(), args.begin(), args.end());
        return self;
    };
    def("push", 1, SIZE_MAX, push);
    def("plus", 1, 1, push);
    auto mark = [&](char const *name, enum function::known known)
    {
        static_cast<obj::function_object &>(**type->methods.find(name)).fn.known = known;
    };
    mark("size", function::known::array_size);
    mark("push", function::known::array_push);
    def("pop",
        0,
        0,
        [](interpreter &, object_ref const &, args_t &values, args_t const &)
        {
            if (values.empty())
                panic("pop: the array is empty");
            auto last = values.back();
            values.pop_back();
            return last;
        });
    def("insert",
        2,
        2,
        [](interpreter &, object_ref const &self, args_t &values, args_t const &args)
        {
            auto const i = position("insert", args[0], values.size() + 1);
            values.insert(values.begin() + static_cast<std::ptrdiff_t>(i), args[1]);
            return self;
        });
    def("remove",
        1,
        1,
        [](interpreter &, object_ref const &, args_t &values, args_t const &args)
        {
            auto const i = position("remove", args[0], values.size());
            auto removed = values[i];
            values.erase(values.begin() + static_cast<std::ptrdiff_t>(i));
            return removed;
        });
    /** array - index */
    def("minus",
        1,
        1,
        [](interpreter &, object_ref const &self, args_t &values, args_t const &args)
        {
            auto const i = position("minus", args[0], values.size());
            auto removed = values[i];
            values.erase(values.begin() + static_cast<std::ptrdiff_t>(i));
            return self;
        });
    def("clear",
        0,
        0,
        [](interpreter &, object_ref const &self, args_t &values, args_t const &)
        {
            auto old = std::exchange(values, {});
            return self;
        });
    def("concat",
        1,
        1,
        [](interpreter &, object_ref const &, args_t &values, args_t const &args)
        {
            auto out = values;
            auto *other = as<obj::array_object>(args[0]);
            if (!other)
                panic("concat expects an array, got {}", args[0]->type()->name);
            out.insert(out.end(), other->values.begin(), other->values.end());
            return obj::array(std::move(out));
        });

    /** the callbacks may change the array, so these use a copy */
    def("each",
        1,
        1,
        [](interpreter &in, object_ref const &self, args_t &values, args_t const &args)
        {
            auto const copy = values;
            for (std::size_t i = 0; i < copy.size(); ++i)
                call_item(in, args[0], copy[i], i);
            return self;
        });
    def("map",
        1,
        1,
        [](interpreter &in, object_ref const &, args_t &values, args_t const &args)
        {
            auto copy = values;
            for (std::size_t i = 0; i < copy.size(); ++i)
                copy[i] = call_item(in, args[0], copy[i], i);
            return obj::array(std::move(copy));
        });
    def("filter",
        1,
        1,
        [](interpreter &in, object_ref const &, args_t &values, args_t const &args)
        {
            auto const copy = values;
            args_t out;
            for (std::size_t i = 0; i < copy.size(); ++i)
                if (obj::is_true(call_item(in, args[0], copy[i], i)))
                    out.push_back(copy[i]);
            return obj::array(std::move(out));
        });
    def("find",
        1,
        1,
        [](interpreter &in, object_ref const &, args_t &values, args_t const &args)
        {
            auto const copy = values;
            for (std::size_t i = 0; i < copy.size(); ++i)
                if (obj::is_true(call_item(in, args[0], copy[i], i)))
                    return copy[i];
            return obj::null();
        });
    /** reduce(fn), reduce(fn, first) */
    def("reduce",
        1,
        2,
        [](interpreter &in, object_ref const &, args_t &values, args_t const &args)
        {
            auto const copy = values;
            std::size_t i = 0;
            if (args.size() < 2 && copy.empty())
                panic("reduce: the array is empty and there's no initial value");
            auto total = args.size() > 1 ? args[1] : copy[i++];
            for (; i < copy.size(); ++i)
                total = in.call(args[0], {total, copy[i]});
            return total;
        });
    def("join",
        0,
        1,
        [](interpreter &in, object_ref const &, args_t &values, args_t const &args)
        {
            auto const by = args.empty() ? std::string{} : string_arg("join", args[0]);
            auto const copy = values;
            std::string out;
            for (std::size_t i = 0; i < copy.size(); ++i)
                out += (i ? by : "") + in.to_string(copy[i]);
            return obj::string(out);
        });
    def("contains",
        1,
        1,
        [](interpreter &in, object_ref const &, args_t &values, args_t const &args)
        {
            auto const copy = values;
            for (auto const &v : copy)
                if (in.equals(v, args[0]))
                    return obj::boolean(true);
            return obj::boolean(false);
        });
    def("index_of",
        1,
        1,
        [](interpreter &in, object_ref const &, args_t &values, args_t const &args)
        {
            auto const copy = values;
            for (std::size_t i = 0; i < copy.size(); ++i)
                if (in.equals(copy[i], args[0]))
                    return obj::number(static_cast<long long>(i));
            return obj::integer(-1);
        });
    /** in place; sort(fn) uses fn(a, b), true when a comes first */
    def("sort",
        0,
        1,
        [](interpreter &in, object_ref const &self, args_t &values, args_t const &args)
        {
            auto copy = values;
            merge_sort(copy,
                       [&](object_ref const &a, object_ref const &b)
                       {
                           return args.empty() ? in.less_than(a, b)
                                               : obj::is_true(in.call(args[0], {a, b}));
                       });
            values = std::move(copy);
            return self;
        });
    def("reverse",
        0,
        0,
        [](interpreter &, object_ref const &self, args_t &values, args_t const &)
        {
            std::reverse(values.begin(), values.end());
            return self;
        });
    def("slice",
        1,
        2,
        [](interpreter &, object_ref const &, args_t &values, args_t const &args)
        {
            auto const [from, to] = slice_args(args, values.size());
            return obj::array({values.begin() + static_cast<std::ptrdiff_t>(from),
                               values.begin() + static_cast<std::ptrdiff_t>(to)});
        });
    def("first",
        0,
        0,
        [](interpreter &, object_ref const &, args_t &values, args_t const &)
        {
            return values.empty() ? obj::null() : values.front();
        });
    def("last",
        0,
        0,
        [](interpreter &, object_ref const &, args_t &values, args_t const &)
        {
            return values.empty() ? obj::null() : values.back();
        });
}

static void register_map()
{
    auto *type = obj::types().map;
    type->allocate = [](obj::type_object *t)
    {
        return obj::make_object<obj::map_object>(t);
    };

    using fn_t = std::function<object_ref(
        interpreter &, object_ref const &self, obj::map_object &map, args_t const &args)>;
    auto def = [&](char const *name, std::size_t min, std::size_t max, fn_t fn)
    {
        type->define_method(name,
                            [=](interpreter &in, object_ref const &self, args_t const &args)
                            {
                                check_args(name, args, min, max);
                                return fn(in, self, self_as<obj::map_object>(self), args);
                            });
    };
    auto size = [](interpreter &, object_ref const &, obj::map_object &map, args_t const &)
    {
        return obj::number(static_cast<long long>(map.entries().size()));
    };
    def("size", 0, 0, size);
    def("get_len", 0, 0, size);
    /** get(key, value used when it's missing) */
    auto get = [](interpreter &, object_ref const &, obj::map_object &map, args_t const &args)
    {
        if (auto *v = map.find(args[0]))
            return *v;
        return args.size() > 1 ? args[1] : obj::null();
    };
    def("get", 1, 2, get);
    def("at", 1, 1, get);
    auto set = [](interpreter &, object_ref const &, obj::map_object &map, args_t const &args)
    {
        map.set(args[0], args[1]);
        return args[1];
    };
    def("set", 2, 2, set);
    def("set_at", 2, 2, set);
    auto has = [](interpreter &, object_ref const &, obj::map_object &map, args_t const &args)
    {
        return obj::boolean(map.find(args[0]) != nullptr);
    };
    def("has", 1, 1, has);
    def("contains", 1, 1, has);
    def("remove",
        1,
        1,
        [](interpreter &, object_ref const &, obj::map_object &map, args_t const &args)
        {
            auto *v = map.find(args[0]);
            auto old = v ? *v : obj::null();
            map.remove(args[0]);
            return old;
        });
    def("clear",
        0,
        0,
        [](interpreter &, object_ref const &self, obj::map_object &map, args_t const &)
        {
            map.clear();
            return self;
        });
    def("keys",
        0,
        0,
        [](interpreter &, object_ref const &, obj::map_object &map, args_t const &)
        {
            args_t out;
            for (auto const &[k, _] : map.entries())
                out.push_back(k);
            return obj::array(std::move(out));
        });
    def("values",
        0,
        0,
        [](interpreter &, object_ref const &, obj::map_object &map, args_t const &)
        {
            args_t out;
            for (auto const &[_, v] : map.entries())
                out.push_back(v);
            return obj::array(std::move(out));
        });
    def("each",
        1,
        1,
        [](interpreter &in, object_ref const &self, obj::map_object &map, args_t const &args)
        {
            auto const entries = map.entries();
            for (auto const &[k, v] : entries)
                in.call(args[0], {k, v});
            return self;
        });
}

void register_collections()
{
    register_array();
    register_map();
}

} // namespace kpp::builtins
