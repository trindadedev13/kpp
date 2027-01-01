/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include <algorithm>

#include "helpers.hpp"

namespace kpp
{

void check_args(char const *name, args_t const &args, std::size_t min, std::size_t max)
{
    if (args.size() >= min && args.size() <= max)
        return;
    if (min == max)
        panic("{} expects {} argument{}, got {}", name, min, min == 1 ? "" : "s", args.size());
    if (args.size() < min)
        panic("{} expects at least {} argument{}, got {}",
              name,
              min,
              min == 1 ? "" : "s",
              args.size());
    panic("{} expects at most {} argument{}, got {}", name, max, max == 1 ? "" : "s", args.size());
}

void register_builtins(interpreter &in)
{
    /** the types are shared by all the interpreters */
    static bool const once = []
    {
        builtins::register_objects();
        builtins::register_strings();
        builtins::register_collections();
        return true;
    }();
    (void)once;
    static bool numbers = false;
    if (!std::exchange(numbers, true))
        builtins::register_numbers(in);
    builtins::register_pointers(in);
    builtins::register_globals(in);
}

} // namespace kpp

namespace kpp::builtins
{

/** the methods of a type and its bases, without the overridden ones */
static args_t list_methods(obj::type_object *type)
{
    args_t out;
    symbol_map<bool> seen;
    for (auto *t = type; t; t = t->base)
        for (auto const &[name, m] : t->methods)
            if (!seen.find(name))
            {
                seen.set(name, true);
                out.push_back(m);
            }
    return out;
}

void register_objects()
{
    auto *object = obj::types().object;
    auto def = [&](char const *name, std::size_t min, std::size_t max, native_fn fn)
    {
        object->define_method(name,
                              [=](interpreter &in, object_ref const &self, args_t const &args)
                              {
                                  check_args(name, args, min, max);
                                  return fn(in, self, args);
                              });
    };

    object->define_method(
        "new",
        [](interpreter &in, object_ref const &self, args_t const &args)
        {
            return in.instantiate(&self_as<obj::type_object>(self), args);
        },
        true);

    def("get_type",
        0,
        0,
        [](interpreter &, object_ref const &self, args_t const &)
        {
            return self->type()->shared_from_this();
        });
    def("to_str",
        0,
        0,
        [](interpreter &in, object_ref const &self, args_t const &)
        {
            return obj::string(in.default_string(self));
        });
    def("repr",
        0,
        0,
        [](interpreter &in, object_ref const &self, args_t const &)
        {
            return obj::string(self->kind() == object_kind::string ? self->repr()
                                                                   : in.to_string(self));
        });
    def("get_name",
        0,
        0,
        [](interpreter &, object_ref const &self, args_t const &)
        {
            if (auto *t = as<obj::type_object>(self))
                return obj::string(t->name);
            if (auto *f = as<obj::function_object>(self))
                return obj::string(f->fn.name);
            if (auto *m = as<obj::method_object>(self))
                return obj::string(m->fn().name);
            if (auto *m = as<obj::module_object>(self))
                return obj::string(m->path);
            return obj::string(self->type()->name);
        });
    def("get_methods",
        0,
        0,
        [](interpreter &, object_ref const &self, args_t const &)
        {
            auto *t = as<obj::type_object>(self);
            return obj::array(list_methods(t ? t : self->type()));
        });
    def("is_a",
        1,
        1,
        [](interpreter &, object_ref const &self, args_t const &args)
        {
            auto *other = as<obj::type_object>(args[0]);
            if (!other)
                panic("is_a expects a type, got {}", args[0]->type()->name);
            auto *t = as<obj::type_object>(self);
            return obj::boolean((t ? t : self->type())->is_a(other));
        });
    def("get_property",
        1,
        1,
        [](interpreter &, object_ref const &self, args_t const &args)
        {
            auto v = self->get_property(string_arg("get_property", args[0]));
            return v ? v : obj::null();
        });
    def("set_property",
        2,
        2,
        [](interpreter &in, object_ref const &self, args_t const &args)
        {
            in.set_member(self, string_arg("set_property", args[0]), args[1]);
            return args[1];
        });
    def("has_property",
        1,
        1,
        [](interpreter &, object_ref const &self, args_t const &args)
        {
            return obj::boolean(
                self->get_property(string_arg("has_property", args[0])) != nullptr);
        });
    def("has_method",
        1,
        1,
        [](interpreter &, object_ref const &self, args_t const &args)
        {
            auto const &name = string_arg("has_method", args[0]);
            auto *t = as<obj::type_object>(self);
            return obj::boolean((t ? t : self->type())->find_method(name) != nullptr);
        });
    def("list_properties",
        0,
        0,
        [](interpreter &, object_ref const &self, args_t const &)
        {
            args_t out;
            for (auto const &name : self->list_properties())
                out.push_back(obj::string(name));
            return obj::array(std::move(out));
        });

    /** ---- type ---- */
    obj::types().type->define_method("get_base",
                                     [](interpreter &, object_ref const &self, args_t const &args)
                                     {
                                         check_args("get_base", args, 0, 0);
                                         auto *base = self_as<obj::type_object>(self).base;
                                         return base ? base->shared_from_this() : obj::null();
                                     });
    obj::types().boolean->convert = [](interpreter &, object_ref const &, args_t const &args)
    {
        check_args("bool", args, 1, 1);
        return obj::boolean(obj::is_true(args[0]));
    };

    /** ---- functions ---- */
    auto call = [](interpreter &in, object_ref const &self, args_t const &args)
    {
        return in.call(self, args);
    };
    obj::types().function->define_method("call", call);
    obj::types().method->define_method("call", call);
    obj::types().block->define_method("call", call);

    /** ---- references: &variable ---- */
    obj::types().reference->define_method(
        "get",
        [](interpreter &, object_ref const &self, args_t const &args)
        {
            check_args("get", args, 0, 0);
            return self_as<obj::reference_object>(self).get();
        });
    obj::types().reference->define_method(
        "set",
        [](interpreter &, object_ref const &self, args_t const &args)
        {
            check_args("set", args, 1, 1);
            self_as<obj::reference_object>(self).set(args[0]);
            return args[0];
        });

    /** ---- errors ---- */
    auto *error = obj::types().error;
    error->allocate = [](obj::type_object *type)
    {
        return obj::make_object<obj::error_object>(
            type->name, std::vector<std::string>{}, type);
    };
    error->convert = [error](interpreter &in, object_ref const &, args_t const &args)
    {
        return in.instantiate(error, args);
    };
    error->define_method("initialize",
                         [](interpreter &in, object_ref const &self, args_t const &args)
                         {
                             check_args("error.initialize", args, 0, 1);
                             if (!args.empty())
                                 self_as<obj::error_object>(self).message = in.to_string(args[0]);
                             return obj::null();
                         });
    error->define_method("get_trace",
                         [](interpreter &, object_ref const &self, args_t const &args)
                         {
                             check_args("get_trace", args, 0, 0);
                             args_t out;
                             for (auto const &line : self_as<obj::error_object>(self).trace)
                                 out.push_back(obj::string(line));
                             return obj::array(std::move(out));
                         });
}

} // namespace kpp::builtins
