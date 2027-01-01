/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include <cstring>

#include "helpers.hpp"
#include "kpp/ffi/marshal.hpp"
#include "kpp/ffi/objc.hpp"

namespace kpp::builtins
{

/** "int", "struct stat", or a struct of the language */
static ffi::ctype_ref type_arg(object_ref const &v)
{
    if (auto *s = as<obj::string_object>(v))
        return ffi::parse_type(s->value);
    if (auto *t = as<obj::type_object>(v))
    {
        if (t->layout)
            return t->layout;
        if (obj::types().by_name.contains(t->name))
            if (auto c = ffi::builtin(t->name))
                return c;
        panic("{} has no C layout: declare the types of its fields", t->name);
    }
    panic("expected a type, got {}", v->type()->name);
}

static std::shared_ptr<ffi::signature> signature_arg(object_ref const &v)
{
    auto type = type_arg(v);
    if (type->is_pointer())
        type = type->elem;
    if (type->kind != ffi::c_kind::function)
        panic("expected the type of a function, like \"int (int, char *)\", got {}",
              type->declare());
    return type->sig;
}

static object_ref allocate(ffi::ctype_ref const &type, std::size_t count)
{
    if (!type->size || !type->complete)
        panic("{} has no size", type->declare());
    if (count > (std::size_t{1} << 40) / type->size)
        panic("alloc: {} elements is too much", count);
    auto memory = std::make_shared<obj::buffer>(type->size * count);
    auto *address = memory->storage.data();
    /** the memory lives as long as the pointer, or any view of it */
    return obj::make_object<obj::pointer_object>(address, type, obj::make_object<obj::owner_object>(memory));
}

static std::size_t count_arg(char const *name, object_ref const &v)
{
    auto const n = integer_arg(name, v);
    if (n < 0)
        panic("{}: {} is negative", name, n);
    return static_cast<std::size_t>(n);
}

static object_ref cast(object_ref const &v, ffi::ctype_ref const &to)
{
    /** cast(ptr, "int*") is the same as cast(ptr, "int") */
    auto const &elem = to->is_pointer() ? to->elem : to;
    if (auto *p = as<obj::pointer_object>(v))
        return obj::make_object<obj::pointer_object>(p->address, elem, v);
    if (auto *s = as<obj::struct_object>(v); s && s->data)
        return obj::make_object<obj::pointer_object>(s->data, elem, v);
    if (auto *s = as<obj::string_object>(v))
        return obj::make_object<obj::pointer_object>(s->value.data(), elem, v);
    if (v->kind() == object_kind::null)
        return obj::make_object<obj::pointer_object>(nullptr, elem);
    return obj::make_object<obj::pointer_object>(
        reinterpret_cast<void *>(static_cast<std::intptr_t>(integer_arg("cast", v))), elem);
}

static void define_methods()
{
    auto *type = obj::types().pointer;

    /** pointer::alloc("int", 10), pointer::alloc(64) */
    type->define_method(
        "alloc",
        [](interpreter &, object_ref const &, args_t const &args)
        {
            check_args("alloc", args, 1, 2);
            if (args.size() == 1 && args[0]->kind() == object_kind::int_)
                return allocate(ffi::builtin("uchar"), count_arg("alloc", args[0]));
            return allocate(type_arg(args[0]), args.size() > 1 ? count_arg("alloc", args[1]) : 1);
        },
        true);
    /** pointer::new("int", 5) points to a new int */
    type->convert = [](interpreter &in, object_ref const &, args_t const &args)
    {
        check_args("pointer", args, 1, 2);
        if (args.size() == 1)
            return cast(args[0], ffi::builtin("void"));
        auto p = allocate(type_arg(args[0]), 1);
        in.set_index(p, obj::integer(0), args[1]);
        return p;
    };

    using fn_t = std::function<object_ref(
        interpreter &, object_ref const &self, obj::pointer_object &p, args_t const &args)>;
    auto def = [&](char const *name, std::size_t min, std::size_t max, fn_t fn)
    {
        type->define_method(name,
                            [=](interpreter &in, object_ref const &self, args_t const &args)
                            {
                                check_args(name, args, min, max);
                                return fn(in, self, self_as<obj::pointer_object>(self), args);
                            });
    };
    auto move = [](object_ref const &self, obj::pointer_object &p, long long count) -> object_ref
    {
        auto const size = p.elem->size ? p.elem->size : 1;
        return obj::make_object<obj::pointer_object>(
            static_cast<std::byte *>(p.address) + count * static_cast<long long>(size),
            p.elem,
            self);
    };

    def("at",
        1,
        1,
        [](interpreter &in, object_ref const &self, obj::pointer_object &, args_t const &args)
        {
            return in.get_index(self, args[0]);
        });
    def("set_at",
        2,
        2,
        [](interpreter &in, object_ref const &self, obj::pointer_object &, args_t const &args)
        {
            in.set_index(self, args[0], args[1]);
            return args[1];
        });
    def("read",
        0,
        0,
        [](interpreter &in, object_ref const &self, obj::pointer_object &, args_t const &)
        {
            return in.get_index(self, obj::integer(0));
        });
    def("write",
        1,
        1,
        [](interpreter &in, object_ref const &self, obj::pointer_object &, args_t const &args)
        {
            in.set_index(self, obj::integer(0), args[0]);
            return args[0];
        });
    for (auto const *name : {"offset", "plus"})
        def(name,
            1,
            1,
            [name, move](
                interpreter &, object_ref const &self, obj::pointer_object &p, args_t const &args)
            {
                return move(self, p, integer_arg(name, args[0]));
            });
    /** pointer - pointer is the distance, like in C */
    def("minus",
        1,
        1,
        [move](interpreter &, object_ref const &self, obj::pointer_object &p, args_t const &args)
        {
            if (auto *other = as<obj::pointer_object>(args[0]))
            {
                auto const size = static_cast<std::ptrdiff_t>(p.elem->size ? p.elem->size : 1);
                return obj::number((static_cast<std::byte *>(p.address) -
                                    static_cast<std::byte *>(other->address)) /
                                   size);
            }
            return move(self, p, -integer_arg("minus", args[0]));
        });
    def("cast",
        1,
        1,
        [](interpreter &, object_ref const &self, obj::pointer_object &, args_t const &args)
        {
            return cast(self, type_arg(args[0]));
        });
    def("address",
        0,
        0,
        [](interpreter &, object_ref const &, obj::pointer_object &p, args_t const &)
        {
            return obj::long_integer(static_cast<long>(reinterpret_cast<std::intptr_t>(p.address)));
        });
    def("is_null",
        0,
        0,
        [](interpreter &, object_ref const &, obj::pointer_object &p, args_t const &)
        {
            return obj::boolean(!p.address);
        });
    /** str() reads until the \0, str(n) exactly n bytes */
    def("str",
        0,
        1,
        [](interpreter &, object_ref const &, obj::pointer_object &p, args_t const &args)
        {
            if (!p.address)
                panic("null pointer dereference");
            auto const *text = static_cast<char const *>(p.address);
            return obj::string(
                std::string{text, args.empty() ? std::strlen(text) : count_arg("str", args[0])});
        });
    /** to_array(n): the first n elements */
    def("to_array",
        1,
        1,
        [](interpreter &in, object_ref const &self, obj::pointer_object &, args_t const &args)
        {
            args_t out;
            for (std::size_t i = 0, n = count_arg("to_array", args[0]); i < n; ++i)
                out.push_back(in.get_index(self, obj::number(static_cast<long long>(i))));
            return obj::array(std::move(out));
        });
}

void register_pointers(interpreter &in)
{
    static bool defined = false;
    if (!std::exchange(defined, true))
        define_methods();

    in.define_function("sizeof",
                       [](interpreter &, object_ref const &, args_t const &args)
                       {
                           check_args("sizeof", args, 1, 1);
                           auto *s = as<obj::struct_object>(args[0]);
                           auto type = s && s->layout ? s->layout : type_arg(args[0]);
                           if (!type->complete)
                               panic("the size of {} is unknown", type->declare());
                           return obj::number(static_cast<long long>(type->size));
                       });
    /** cast("int*", ptr), or any other C conversion: cast("uchar", 300) is 44 */
    in.define_function(
        "cast",
        [](interpreter &, object_ref const &, args_t const &args) -> object_ref
        {
            check_args("cast", args, 2, 2);
            auto type = type_arg(args[0]);
            if (type->is_pointer() || type->is_struct())
                return cast(args[1], type);
            ffi::conversion conv;
            auto *memory = conv.allocate(type->size);
            ffi::to_c(memory, *type, args[1], conv);
            return ffi::from_c(memory, type);
        });
    /** callback("int (int)", fn): a C function pointer */
    in.define_function(
        "callback",
        [](interpreter &, object_ref const &, args_t const &args) -> object_ref
        {
            check_args("callback", args, 2, 2);
            auto sig = signature_arg(args[0]);
            if (args[1]->kind() != object_kind::function && args[1]->kind() != object_kind::method)
                panic("callback expects a function, got {}", args[1]->type()->name);
            return obj::make_object<obj::pointer_object>(
                ffi::function_pointer(args[1], sig), ffi::function_type(*sig), args[1]);
        });
    in.define_function("objc_block",
                       [](interpreter &, object_ref const &, args_t const &args)
                       {
                           check_args("objc_block", args, 2, 2);
                           return objc::make_block(args[1], signature_arg(args[0]));
                       });
    in.define_function("objc_weak",
                       [](interpreter &, object_ref const &, args_t const &args)
                       {
                           check_args("objc_weak", args, 1, 1);
                           return objc::make_weak(args[0]);
                       });
    in.define_function("autoreleasepool",
                       [](interpreter &i, object_ref const &, args_t const &args)
                       {
                           check_args("autoreleasepool", args, 1, 1);
                           return objc::with_pool(i, args[0]);
                       });
    in.define_function("errno",
                       [](interpreter &i, object_ref const &, args_t const &args)
                       {
                           check_args("errno", args, 0, 0);
                           return obj::integer(i.last_errno);
                       });
}

} // namespace kpp::builtins
