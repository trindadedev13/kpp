/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#pragma once

#include <format>
#include <string>

#include "kpp/error.hpp"
#include "kpp/object/o_int.hpp"
#include "kpp/object/object.hpp"

namespace kpp::obj
{

template <>
inline std::vector<object_ref<object>> obj_cast<std::vector<object_ref<object>>>(object &);

struct array_object : public object
{
    explicit array_object(std::vector<object_ref<object>> value)
        : object{get_array_type()},
          m_value(value)
    {
        register_methods();
    }

    std::string get_name(void) const override
    {
        return "array";
    }

    std::string to_str(std::size_t indent) const
    {
        std::string padding(indent, ' ');
        std::string child_padding(indent + 4, ' ');
        std::string res = get_name() + " {\n";

        for (auto const &value : m_value)
        {
            res += child_padding + value->get_name() + " = ";

            if (auto const *obj = dynamic_cast<array_object *>(value.get()))
                res += obj->to_str(indent + 4);
            else
                res += value->to_str();

            res += "\n";
        }

        res += padding + "}";
        return res;
    }

    std::string to_str() const override
    {
        return to_str(0);
    }

    std::string repr() const override
    {
        return std::format("<array {}>", m_value.size());
    }

    std::vector<object_ref<object>> &get_value()
    {
        return m_value;
    }

private:
    using args_t = std::vector<object_ref<object>>;

    static std::vector<object_ref<object>> &items(object_ref<object> const &self)
    {
        return static_cast<array_object &>(*self).m_value;
    }

    static void arity(args_t const &args, std::size_t n, char const *name)
    {
        if (args.size() != n)
            panic("array.{} expects {} argument(s), got {}", name, n, args.size());
    }

    static std::size_t index(object_ref<object> const &arg, std::size_t limit)
    {
        if (arg->get_type() != get_int_type())
            panic("array index must be an int");
        int i = obj_cast<int>(*arg);
        if (i < 0 || static_cast<std::size_t>(i) >= limit)
            panic("array index out of bounds: {}", i);
        return static_cast<std::size_t>(i);
    }

    void add(std::string const &name, native_method_fn fn)
    {
        define_method(name, make_method(name, std::move(fn)));
    }

    void register_methods()
    {
        add("size",
            [](auto self, auto const &args, invoker &) -> object_ref<object>
            {
                arity(args, 0, "size");
                return make_object<int_object>(static_cast<int>(items(self).size()));
            });

        add("get",
            [](auto self, auto const &args, invoker &) -> object_ref<object>
            {
                arity(args, 1, "get");
                auto &v = items(self);
                return v[index(args[0], v.size())];
            });

        add("set",
            [](auto self, auto const &args, invoker &) -> object_ref<object>
            {
                arity(args, 2, "set");
                auto &v = items(self);
                v[index(args[0], v.size())] = args[1];
                return args[1];
            });

        add("push",
            [](auto self, auto const &args, invoker &) -> object_ref<object>
            {
                arity(args, 1, "push");
                items(self).push_back(args[0]);
                return make_object<null_object>();
            });

        add("pop",
            [](auto self, auto const &args, invoker &) -> object_ref<object>
            {
                arity(args, 0, "pop");
                auto &v = items(self);
                if (v.empty())
                    panic("array.pop on empty array");
                auto last = v.back();
                v.pop_back();
                return last;
            });

        add("insert",
            [](auto self, auto const &args, invoker &) -> object_ref<object>
            {
                arity(args, 2, "insert");
                auto &v = items(self);
                auto i = index(args[0], v.size() + 1);
                v.insert(v.begin() + i, args[1]);
                return make_object<null_object>();
            });

        add("remove",
            [](auto self, auto const &args, invoker &) -> object_ref<object>
            {
                arity(args, 1, "remove");
                auto &v = items(self);
                auto i = index(args[0], v.size());
                auto removed = v[i];
                v.erase(v.begin() + i);
                return removed;
            });

        add("clear",
            [](auto self, auto const &args, invoker &) -> object_ref<object>
            {
                arity(args, 0, "clear");
                items(self).clear();
                return make_object<null_object>();
            });
    }

    std::vector<object_ref<object>> m_value;
};

template <>
inline std::vector<object_ref<object>> obj_cast<std::vector<object_ref<object>>>(object &value)
{
    return static_cast<array_object &>(value).get_value();
}

} // namespace kpp::obj
