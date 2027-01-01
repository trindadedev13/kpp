/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include "kpp.h"

#include <optional>

#include "kpp/ffi/decls.hpp"
#include "kpp/interpreter.hpp"

/** kpp_state and kpp_object only exist in C, they're the interpreter and the object */

using kpp::args_t;
using kpp::interpreter;
using kpp::object;
using kpp::object_kind;
using kpp::object_ref;
namespace obj = kpp::obj;

static interpreter &in(kpp_state *k)
{
    return *reinterpret_cast<interpreter *>(k);
}

static object *peek(kpp_object const *o)
{
    return const_cast<object *>(reinterpret_cast<object const *>(o));
}

/** numbers are only objects for C, see obj::box */
static object_ref ref(kpp_object const *o)
{
    return obj::unbox(peek(o));
}

static kpp_object *give(object_ref const &o)
{
    interpreter::lock locked{nullptr};
    auto boxed = obj::box(o);
    boxed.get()->retain();
    return reinterpret_cast<kpp_object *>(boxed.get());
}

static args_t make_args(int argc, kpp_object **argv)
{
    args_t args;
    for (int i = 0; i < argc; ++i)
        args.push_back(ref(argv[i]));
    return args;
}

struct last_error
{
    std::string message;
    std::string trace;
    object_ref value;
};
static thread_local std::optional<last_error> t_error;

/** runs `fn`, keeping the error for kpp_error() */
template <typename Fn>
static auto guard(Fn fn) -> decltype(fn())
{
    try
    {
        return fn();
    }
    catch (kpp::script_error const &e)
    {
        t_error = {e.what(), e.describe(), e.value};
    }
    catch (kpp::exit_request const &e)
    {
        t_error = {"exit(" + std::to_string(e.code) + ")", "exit", nullptr};
    }
    catch (std::exception const &e)
    {
        t_error = {e.what(), e.what(), nullptr};
    }
    return {};
}

kpp_state *kpp_new(void)
{
    return guard(
        []
        {
            return reinterpret_cast<kpp_state *>(new interpreter);
        });
}
void kpp_free(kpp_state *k)
{
    delete &in(k);
}
kpp_state *kpp_current(void)
{
    return reinterpret_cast<kpp_state *>(interpreter::running());
}
void kpp_add_path(kpp_state *k, char const *path)
{
    interpreter::lock locked{in(k)};
    in(k).search_paths.emplace_back(path);
}

kpp_object *kpp_eval(kpp_state *k, char const *source)
{
    return guard(
        [&]
        {
            return give(in(k).eval(source));
        });
}
kpp_object *kpp_eval_file(kpp_state *k, char const *path)
{
    return guard(
        [&]
        {
            return give(in(k).run_file(path));
        });
}

char const *kpp_error(void)
{
    return t_error ? t_error->message.c_str() : nullptr;
}
char const *kpp_error_trace(void)
{
    return t_error ? t_error->trace.c_str() : nullptr;
}
kpp_object *kpp_error_value(void)
{
    return t_error && t_error->value ? give(t_error->value) : nullptr;
}
void kpp_clear_error(void)
{
    t_error.reset();
}

kpp_object *kpp_retain(kpp_object *o)
{
    interpreter::lock locked{nullptr};
    if (o)
        peek(o)->retain();
    return o;
}
void kpp_release(kpp_object *o)
{
    interpreter::lock locked{nullptr};
    if (o)
        peek(o)->release();
}

kpp_object *kpp_null(void)
{
    return give(obj::null());
}
kpp_object *kpp_bool(int v)
{
    return give(obj::boolean(v != 0));
}
kpp_object *kpp_int(long long v)
{
    return give(obj::number(v));
}
kpp_object *kpp_double(double v)
{
    return give(obj::real(v));
}
kpp_object *kpp_string(char const *s)
{
    return give(obj::string(s));
}
kpp_object *kpp_string_len(char const *s, size_t len)
{
    return give(obj::string({s, len}));
}
kpp_object *kpp_array(void)
{
    return give(obj::array());
}
kpp_object *kpp_map(void)
{
    return give(obj::make_object<obj::map_object>());
}
kpp_object *kpp_pointer(kpp_state *k, void *address, char const *type)
{
    return guard(
        [&]
        {
            interpreter::lock locked{in(k)};
            return give(
                obj::make_object<obj::pointer_object>(address, kpp::ffi::parse_type(type)));
        });
}

kpp_object *kpp_function(char const *name, kpp_native_fn fn, void *data)
{
    return give(obj::native_function(
        name,
        [fn, data](interpreter &i, object_ref const &self, args_t const &args) -> object_ref
        {
            std::vector<kpp_object *> argv;
            args_t boxes;
            for (auto const &a : args)
            {
                boxes.push_back(obj::box(a));
                argv.push_back(reinterpret_cast<kpp_object *>(boxes.back().get()));
            }
            boxes.push_back(self ? obj::box(self) : nullptr);
            auto const old = std::exchange(t_error, std::nullopt);
            i.thrown_by_c = false;
            auto *result = fn(reinterpret_cast<kpp_state *>(&i),
                              reinterpret_cast<kpp_object *>(boxes.back().get()),
                              static_cast<int>(argv.size()),
                              argv.data(),
                              data);
            auto const error = std::exchange(t_error, old);
            if (std::exchange(i.thrown_by_c, false) && error)
                throw kpp::script_error{error->message, error->value};
            if (!result)
                return obj::null();
            auto value = ref(result);
            kpp_release(result);
            return value;
        }));
}
/** the exception is only thrown after the C function returns, because C can't be unwound */
kpp_object *kpp_throw(kpp_state *k, char const *message)
{
    t_error = {message, message, nullptr};
    in(k).thrown_by_c = true;
    return nullptr;
}

kpp_kind kpp_kind_of(kpp_object const *o)
{
    switch (ref(o)->kind())
    {
    case object_kind::null:
        return KPP_NULL;
    case object_kind::boolean:
        return KPP_BOOL;
    case object_kind::int_:
    case object_kind::long_:
        return KPP_INT;
    case object_kind::double_:
        return KPP_DOUBLE;
    case object_kind::string:
        return KPP_STRING;
    case object_kind::array:
        return KPP_ARRAY;
    case object_kind::map:
        return KPP_MAP;
    case object_kind::function:
    case object_kind::method:
    case object_kind::block:
        return KPP_FUNCTION;
    case object_kind::type:
        return KPP_TYPE;
    case object_kind::struct_:
        return KPP_STRUCT;
    case object_kind::pointer:
        return KPP_POINTER;
    default:
        return KPP_OTHER;
    }
}
int kpp_is_null(kpp_object const *o)
{
    return !o || ref(o)->kind() == object_kind::null;
}
int kpp_to_bool(kpp_object const *o)
{
    return o && obj::is_true(ref(o));
}
long long kpp_to_int(kpp_object const *o)
{
    auto const value = ref(o);
    if (value->is(object_kind::double_))
    {
        auto const d = value->as_double();
        return d >= -9223372036854775808.0 && d < 9223372036854775808.0 ? static_cast<long long>(d)
                                                                        : 0;
    }
    long long v = 0;
    return obj::to_integer(value, v) ? v : 0;
}
double kpp_to_double(kpp_object const *o)
{
    double v = 0;
    return o && obj::to_real(ref(o), v) ? v : 0;
}
char const *kpp_to_string(kpp_object const *o, size_t *len)
{
    auto *s = obj::as<obj::string_object>(peek(o));
    if (len)
        *len = s ? s->value.size() : 0;
    return s ? s->value.c_str() : nullptr;
}
kpp_object *kpp_describe(kpp_state *k, kpp_object *o)
{
    return guard(
        [&]
        {
            return give(obj::string(in(k).to_string(ref(o))));
        });
}
void *kpp_data(kpp_object const *o)
{
    if (auto *s = obj::as<obj::struct_object>(peek(o)))
        return s->data;
    if (auto *p = obj::as<obj::pointer_object>(peek(o)))
        return p->address;
    return nullptr;
}

kpp_object *kpp_get_global(kpp_state *k, char const *name)
{
    return guard(
        [&]() -> kpp_object *
        {
            auto v = in(k).get_global(name);
            if (!v)
                kpp::panic("there's no global named {}", name);
            return give(v);
        });
}
void kpp_set_global(kpp_state *k, char const *name, kpp_object *value)
{
    in(k).set_global(name, ref(value));
}

kpp_object *kpp_call(kpp_state *k, kpp_object *fn, int argc, kpp_object **argv)
{
    return guard(
        [&]
        {
            return give(in(k).call(ref(fn), make_args(argc, argv)));
        });
}
kpp_object *
kpp_call_method(kpp_state *k, kpp_object *o, char const *name, int argc, kpp_object **argv)
{
    return guard(
        [&]
        {
            return give(in(k).call_method(ref(o), name, make_args(argc, argv)));
        });
}
kpp_object *kpp_instantiate(kpp_state *k, kpp_object *type, int argc, kpp_object **argv)
{
    return guard(
        [&]
        {
            auto *t = obj::as<obj::type_object>(peek(type));
            if (!t)
                kpp::panic("kpp_instantiate expects a type");
            return give(in(k).instantiate(t, make_args(argc, argv)));
        });
}
int kpp_is_a(kpp_object *o, kpp_object *type)
{
    auto *t = obj::as<obj::type_object>(peek(type));
    return o && t && peek(o)->type()->is_a(t);
}

kpp_object *kpp_get(kpp_state *k, kpp_object *o, char const *field)
{
    return guard(
        [&]
        {
            return give(in(k).get_member(ref(o), field));
        });
}
int kpp_set(kpp_state *k, kpp_object *o, char const *field, kpp_object *value)
{
    return guard(
        [&]
        {
            in(k).set_member(ref(o), field, ref(value));
            return 1;
        });
}
kpp_object *kpp_get_index(kpp_state *k, kpp_object *o, kpp_object *index)
{
    return guard(
        [&]
        {
            return give(in(k).get_index(ref(o), ref(index)));
        });
}
int kpp_set_index(kpp_state *k, kpp_object *o, kpp_object *index, kpp_object *value)
{
    return guard(
        [&]
        {
            in(k).set_index(ref(o), ref(index), ref(value));
            return 1;
        });
}
size_t kpp_len(kpp_object const *o)
{
    interpreter::lock locked{nullptr};
    if (auto *s = obj::as<obj::string_object>(peek(o)))
        return s->value.size();
    if (auto *a = obj::as<obj::array_object>(peek(o)))
        return a->values.size();
    if (auto *m = obj::as<obj::map_object>(peek(o)))
        return m->entries().size();
    return 0;
}
int kpp_push(kpp_object *array, kpp_object *value)
{
    interpreter::lock locked{nullptr};
    auto *a = obj::as<obj::array_object>(peek(array));
    if (a)
        a->values.push_back(ref(value));
    return a != nullptr;
}
