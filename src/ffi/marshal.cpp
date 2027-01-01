/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include "kpp/ffi/marshal.hpp"

#include <cerrno>
#include <climits>
#include <cstring>
#include <format>
#include <new>

#include "kpp/error.hpp"
#include "kpp/ffi/objc.hpp"
#include "kpp/interpreter.hpp"

namespace kpp::ffi
{

using obj::as;

conversion::~conversion()
{
    for (auto it = cleanup.rbegin(); it != cleanup.rend(); ++it)
        (*it)();
}

void *conversion::allocate(std::size_t size)
{
    return buffers.emplace_back(size / sizeof(memory_block) + 1).data();
}

template <typename T>
static void put(void *dst, auto value)
{
    T v = static_cast<T>(value);
    std::memcpy(dst, &v, sizeof v);
}

template <typename T>
static T get(void const *src)
{
    T v;
    std::memcpy(&v, src, sizeof v);
    return v;
}

[[noreturn]] static void cannot_convert(object_ref const &v, ctype const &type)
{
    panic("can't convert {} to {}", v->type()->name, type.declare());
}

static void write_integer(void *dst, c_kind kind, long long v)
{
    switch (kind)
    {
    case c_kind::bool_:
        return put<bool>(dst, v != 0);
    case c_kind::i8:
    case c_kind::u8:
        return put<std::uint8_t>(dst, v);
    case c_kind::i16:
    case c_kind::u16:
        return put<std::uint16_t>(dst, v);
    case c_kind::i32:
    case c_kind::u32:
        return put<std::uint32_t>(dst, v);
    default:
        return put<std::uint64_t>(dst, v);
    }
}

static long long read_integer(void const *src, c_kind kind)
{
    switch (kind)
    {
    case c_kind::bool_:
        return get<std::uint8_t>(src) != 0;
    case c_kind::i8:
        return get<std::int8_t>(src);
    case c_kind::u8:
        return get<std::uint8_t>(src);
    case c_kind::i16:
        return get<std::int16_t>(src);
    case c_kind::u16:
        return get<std::uint16_t>(src);
    case c_kind::i32:
        return get<std::int32_t>(src);
    case c_kind::u32:
        return get<std::uint32_t>(src);
    default:
        return get<std::int64_t>(src);
    }
}

/** the C type of a value when nobody tells us which one it should be: variadic functions,
 *  void pointers... */
ctype_ref natural_type(object_ref const &v)
{
    switch (v->kind())
    {
    case object_kind::boolean:
    case object_kind::int_:
        return builtin("int");
    case object_kind::long_:
        return builtin("long");
    case object_kind::double_:
        return builtin("double");
    case object_kind::string:
        return builtin("string");
    case object_kind::struct_:
        if (auto *s = as<obj::struct_object>(v); s->layout)
            return s->layout;
        return builtin("pointer");
    case object_kind::objc:
        return builtin("id");
    default:
        return builtin("pointer");
    }
}

/** the type of the elements when an array goes to a void * */
static ctype_ref element_type(obj::array_object const &arr)
{
    ctype_ref type;
    for (auto const &v : arr.values)
    {
        auto t = natural_type(v);
        if (!type || t->kind == c_kind::f64 || (type->kind == c_kind::i32 && t->kind == c_kind::i64))
            type = t;
    }
    return type ? type : builtin("int");
}

static void *array_to_c(object_ref const &v, ctype_ref const &elem, bool is_const, conversion &conv)
{
    auto &arr = static_cast<obj::array_object &>(*v);
    auto const size = elem->size;
    auto *mem = static_cast<std::byte *>(conv.allocate(size * (arr.values.size() + 1)));
    for (std::size_t i = 0; i < arr.values.size(); ++i)
        to_c(mem + i * size, *elem, arr.values[i], conv);
    conv.objects.push_back(v);

    if (!is_const && !elem->is_c_string())
    {
        auto *before = static_cast<std::byte *>(conv.allocate(size * arr.values.size()));
        std::memcpy(before, mem, size * arr.values.size());
        conv.after.push_back(
            [v, mem, before, elem]
            {
                auto &values = static_cast<obj::array_object &>(*v).values;
                for (std::size_t i = 0; i < values.size(); ++i)
                {
                    auto const at = i * elem->size;
                    if (std::memcmp(mem + at, before + at, elem->size) == 0)
                        continue;
                    /** the struct that was there sees the changes too */
                    if (auto *s = as<obj::struct_object>(values[i]); s && s->layout == elem)
                        std::memcpy(s->data, mem + at, elem->size);
                    else
                        values[i] = from_c(mem + at, elem);
                }
            });
    }
    return mem;
}

static void *to_pointer(ctype const &type, object_ref const &v, conversion &conv)
{
    auto const &elem = type.elem;
    bool const any = elem->kind == c_kind::void_;
    auto as_text = [&]
    {
        auto text = obj::string(interpreter::current().to_string(v));
        conv.objects.push_back(text);
        return static_cast<obj::string_object &>(*text).value.data();
    };

    switch (v->kind())
    {
    case object_kind::null:
        if (type.ref != ctype::ref_kind::none)
            panic("a C++ reference can't be null");
        return nullptr;

    case object_kind::pointer:
    {
        auto &p = static_cast<obj::pointer_object &>(*v);
        conv.objects.push_back(v);
        if (p.address && elem->is_struct() && p.elem->is_struct() && p.elem != elem)
            if (auto off = base_offset(*p.elem, *elem, p.address))
                return static_cast<std::byte *>(p.address) + *off;
        return p.address;
    }

    case object_kind::struct_:
    {
        auto &s = static_cast<obj::struct_object &>(*v);
        conv.objects.push_back(v);
        if (s.layout && elem->is_struct())
        {
            if (auto off = base_offset(*s.layout, *elem, s.data))
                return s.data + *off;
            panic("expected a {}, got {}", type.declare(), v->type()->name);
        }
        /** the first field has the same address as the struct */
        if (s.layout)
            return s.data;
        if (any)
            return type.accepts_text ? as_text() : static_cast<void *>(v.get());
        cannot_convert(v, type);
    }

    case object_kind::string:
    {
        auto &s = static_cast<obj::string_object &>(*v);
        if (elem->is_std_string)
            break;
        if (any || elem->size == 1)
        {
            conv.objects.push_back(v);
            return s.value.data();
        }
        cannot_convert(v, type);
    }

    case object_kind::array:
    {
        if (type.accepts_text)
            return as_text();
        auto const &arr = static_cast<obj::array_object &>(*v);
        if (elem->kind == c_kind::function || (elem->is_struct() && !elem->complete))
            cannot_convert(v, type);
        return array_to_c(v, any ? element_type(arr) : elem, type.elem_const, conv);
    }

    case object_kind::reference:
    {
        auto &r = static_cast<obj::reference_object &>(*v);
        auto current = r.get();
        /** &x when x is already something in memory */
        if ((current->kind() == object_kind::struct_ || current->kind() == object_kind::array) &&
            !elem->is_pointer())
            return to_pointer(type.accepts_text ? *pointer_to(elem) : type, current, conv);
        if (current->kind() == object_kind::string && elem->size == 1)
            return to_pointer(type, current, conv);

        auto target = any ? natural_type(current) : elem;
        auto *mem = conv.allocate(target->size);
        if (target->is_std_string)
        {
            new (mem) std::string{current->to_str()};
            conv.cleanup.push_back(
                [mem]
                {
                    std::destroy_at(static_cast<std::string *>(mem));
                });
        }
        else if (current->kind() != object_kind::null || target->is_pointer())
            to_c(mem, *target, current, conv);
        conv.objects.push_back(v);
        conv.objects.push_back(current);
        conv.after.push_back(
            [v, mem, target]
            {
                static_cast<obj::reference_object &>(*v).set(from_c(mem, target));
            });
        return mem;
    }

    case object_kind::int_:
    case object_kind::long_:
    case object_kind::boolean:
    case object_kind::double_:
        if (type.ref != ctype::ref_kind::none)
            break;
        if (type.accepts_text)
            return as_text();
        if (v->kind() == object_kind::int_ || v->kind() == object_kind::long_)
        {
            long long address = 0;
            obj::to_integer(v, address);
            return reinterpret_cast<void *>(static_cast<std::intptr_t>(address));
        }
        cannot_convert(v, type);

    case object_kind::function:
    case object_kind::method:
        conv.objects.push_back(v);
        if (elem->kind == c_kind::function)
            return function_pointer(v, elem->sig);
        if (any)
        {
            auto const &fn = v->kind() == object_kind::function
                                 ? static_cast<obj::function_object &>(*v).fn
                                 : static_cast<obj::method_object &>(*v).fn();
            return function_pointer(v, interpreter::current().annotated_signature(fn));
        }
        cannot_convert(v, type);

    case object_kind::objc:
        conv.objects.push_back(v);
        return objc::id_of(v);

    default:
        /** anything else is an opaque handle, usable with kpp.h */
        if (type.accepts_text && v->kind() == object_kind::map)
            return as_text();
        if (any)
        {
            conv.objects.push_back(v);
            return v.get();
        }
        cannot_convert(v, type);
    }

    /** const T & with a temporary */
    if (type.ref == ctype::ref_kind::none)
        cannot_convert(v, type);
    auto *mem = conv.allocate(elem->size);
    to_c(mem, *elem, v, conv);
    return mem;
}

static void struct_to_c(void *dst, ctype const &type, object_ref const &v, conversion &conv)
{
    if (type.is_std_string)
    {
        if (v->kind() != object_kind::string)
            cannot_convert(v, type);
        new (dst) std::string{static_cast<obj::string_object &>(*v).value};
        conv.cleanup.push_back(
            [dst]
            {
                std::destroy_at(static_cast<std::string *>(dst));
            });
        return;
    }
    if (!type.complete && !complete_type(const_cast<ctype &>(type)))
        panic("{} is an incomplete type", type.declare());

    if (auto *p = as<obj::pointer_object>(v); p && p->address && p->elem.get() == &type)
    {
        std::memcpy(dst, p->address, type.size);
        return;
    }

    if (auto *s = as<obj::struct_object>(v))
    {
        if (s->layout)
            if (auto off = base_offset(*s->layout, type, s->data))
            {
                if (type.by_address && !conv.copied_by_callee)
                    panic("{} can't be copied, pass it by pointer or reference", type.name);
                std::memcpy(dst, s->data + *off, type.size);
                conv.objects.push_back(v);
                return;
            }
    }
    else if (auto *arr = as<obj::array_object>(v))
    {
        /** [1, 2] is a Vec2 */
        if (arr->values.size() != type.fields.size())
            panic("{} has {} fields, got {}", type.name, type.fields.size(), arr->values.size());
        for (std::size_t i = 0; i < type.fields.size(); ++i)
            conv.cleanup.push_back(
                [keep = write_field(dst, type.fields[i], arr->values[i])]
                {
                });
        return;
    }
    else if (!as<obj::map_object>(v))
        cannot_convert(v, type);

    /** any object with the same fields */
    for (auto const &f : type.fields)
    {
        object_ref value;
        if (auto *m = as<obj::map_object>(v))
        {
            if (auto *found = m->find(obj::string(f.name)))
                value = *found;
        }
        else
            value = v->get_property(f.name);
        if (!value)
            panic("missing field {} for struct {}", f.name, type.name);
        conv.cleanup.push_back(
            [keep = write_field(dst, f, value)]
            {
            });
    }
}

void to_c(void *dst, ctype const &type, object_ref const &v, conversion &conv)
{
    switch (type.kind)
    {
    case c_kind::void_:
    case c_kind::function:
        panic("{} isn't a value", type.declare());

    case c_kind::f32:
    case c_kind::f64:
    case c_kind::long_double:
    {
        double d = 0;
        if (!obj::to_real(v, d))
            cannot_convert(v, type);
        if (type.kind == c_kind::f32)
            return put<float>(dst, d);
        if (type.kind == c_kind::f64)
            return put<double>(dst, d);
        return put<long double>(dst, d);
    }

    case c_kind::pointer:
        return put<void *>(dst, to_pointer(type, v, conv));

    case c_kind::object:
        conv.objects.push_back(v);
        return put<void *>(dst, v.get());

    case c_kind::objc_id:
    case c_kind::objc_sel:
        return put<void *>(dst, objc::to_c(v, type.kind == c_kind::objc_sel, conv));

    case c_kind::struct_:
        return struct_to_c(dst, type, v, conv);

    case c_kind::array:
    {
        if (auto *s = as<obj::string_object>(v); s && type.elem->size == 1)
        {
            /** char name[16], always with the final zero */
            if (s->value.size() >= type.count)
                panic("string is too big for {}", type.declare());
            std::memset(dst, 0, type.size);
            std::memcpy(dst, s->value.data(), s->value.size());
            return;
        }
        if (auto *p = as<obj::pointer_object>(v); p && p->address)
        {
            std::memmove(dst, p->address, type.size);
            return;
        }
        auto *arr = as<obj::array_object>(v);
        if (!arr)
            cannot_convert(v, type);
        if (arr->values.size() > type.count)
            panic("array is too big for {}", type.declare());
        for (std::size_t i = 0; i < arr->values.size(); ++i)
            to_c(static_cast<std::byte *>(dst) + i * type.elem->size,
                 *type.elem,
                 arr->values[i],
                 conv);
        return;
    }

    case c_kind::bool_:
        return put<bool>(dst, obj::is_true(v));

    default:
    {
        long long i = 0;
        if (!obj::to_integer(v, i))
        {
            /** 'a' doesn't exist in the language */
            auto *s = as<obj::string_object>(v);
            auto *p = as<obj::pointer_object>(v);
            if (s && type.size == 1 && s->value.size() == 1)
                i = s->value[0];
            else if (p && type.size == sizeof(void *))
                i = reinterpret_cast<std::intptr_t>(p->address);
            else
                cannot_convert(v, type);
        }
        return write_integer(dst, type.kind, i);
    }
    }
}

object_ref from_c(void const *src, ctype_ref const &type, object_ref owner)
{
    switch (type->kind)
    {
    case c_kind::void_:
        return obj::null();
    case c_kind::bool_:
        return obj::boolean(get<std::uint8_t>(src) != 0);
    case c_kind::f32:
        return obj::real(get<float>(src));
    case c_kind::f64:
        return obj::real(get<double>(src));
    case c_kind::long_double:
        return obj::real(static_cast<double>(get<long double>(src)));
    case c_kind::i64:
    case c_kind::u64:
        return obj::long_integer(static_cast<long>(get<std::int64_t>(src)));

    case c_kind::pointer:
    {
        auto *p = get<void *>(src);
        if (type->ref != ctype::ref_kind::none)
            return from_c(p, type->elem, type->elem->is_struct() ? obj::null() : nullptr);
        if (!p)
            return obj::null();
        if (type->is_c_string())
            return obj::string(static_cast<char const *>(p));
        if (type->elem->kind == c_kind::function)
        {
            cpp_function fn;
            fn.name = "<C function>";
            fn.sig = type->elem->sig;
            fn.address = p;
            return make_c_function(std::move(fn), nullptr);
        }
        return obj::make_object<obj::pointer_object>(p, type->elem);
    }

    case c_kind::object:
    {
        auto *o = get<object *>(src);
        return o ? o->shared_from_this() : obj::null();
    }

    case c_kind::objc_id:
    case c_kind::objc_sel:
        return objc::from_c(get<void *>(src), type->kind == c_kind::objc_sel, false);

    case c_kind::struct_:
    {
        if (type->is_std_string)
            return obj::string(*static_cast<std::string const *>(src));
        if (!type->complete)
            return obj::make_object<obj::pointer_object>(const_cast<void *>(src), type);
        auto *script_type = type_for(type);
        if (owner)
        {
            /** it may be one of ours */
            auto &known = interpreter::current().by_address;
            if (auto it = known.find(const_cast<void *>(src)); it != known.end())
                if (auto o = it->second.lock(); o && as<obj::struct_object>(o) &&
                                                o->type()->is_a(script_type))
                    return o;
            return obj::make_object<obj::struct_object>(
                script_type, type, const_cast<void *>(src), std::move(owner));
        }
        auto s = obj::make_object<obj::struct_object>(script_type);
        std::memcpy(s->data, src, type->size);
        return s;
    }

    case c_kind::array:
    {
        if (type->elem->is_char())
        {
            auto const *s = static_cast<char const *>(src);
            return obj::string({s, strnlen(s, type->count)});
        }
        /** arrays decay to pointers, so writing to them works */
        if (owner)
            return obj::make_object<obj::pointer_object>(
                const_cast<void *>(src), type->elem, std::move(owner));
        args_t values;
        for (std::size_t i = 0; i < type->count; ++i)
            values.push_back(
                from_c(static_cast<std::byte const *>(src) + i * type->elem->size, type->elem));
        return obj::array(std::move(values));
    }

    case c_kind::function:
        panic("{} isn't a value", type->declare());

    default:
        return obj::number(read_integer(src, type->kind));
    }
}

std::shared_ptr<void> store(void *dst, ctype const &type, object_ref const &value)
{
    auto conv = std::make_shared<conversion>();
    if (type.is_std_string) // already constructed
    {
        *static_cast<std::string *>(dst) = value->to_str();
        return nullptr;
    }
    if (type.is_struct() && type.by_address)
        panic("{} can't be copied", type.name);
    to_c(dst, type, value, *conv);
    return conv;
}

object_ref read_field(void *base, field_desc const &f, object_ref owner)
{
    auto *src = static_cast<std::byte *>(base) + f.offset;
    if (!f.bit_width)
        return from_c(src, f.type, std::move(owner));

    std::uint64_t raw = 0;
    std::memcpy(&raw, src, (f.bit_offset + f.bit_width + 7) / 8);
    raw >>= f.bit_offset;
    if (f.bit_width == 64)
        return obj::long_integer(static_cast<long>(raw));
    raw &= (std::uint64_t{1} << f.bit_width) - 1;
    auto v = static_cast<long long>(raw);
    bool const is_signed = f.type->kind == c_kind::i8 || f.type->kind == c_kind::i16 ||
                           f.type->kind == c_kind::i32 || f.type->kind == c_kind::i64;
    if (is_signed && (raw >> (f.bit_width - 1)) & 1)
        v -= 1LL << f.bit_width;
    return f.type->kind == c_kind::bool_ ? obj::boolean(v != 0) : obj::number(v);
}

std::shared_ptr<void> write_field(void *base, field_desc const &f, object_ref const &value)
{
    auto *dst = static_cast<std::byte *>(base) + f.offset;
    if (!f.bit_width)
        return store(dst, *f.type, value);

    long long v = 0;
    if (!obj::to_integer(value, v))
        cannot_convert(value, *f.type);
    auto const bytes = (f.bit_offset + f.bit_width + 7) / 8;
    std::uint64_t const mask =
        (f.bit_width == 64 ? ~std::uint64_t{0} : (std::uint64_t{1} << f.bit_width) - 1)
        << f.bit_offset;
    std::uint64_t raw = 0;
    std::memcpy(&raw, dst, bytes);
    raw = (raw & ~mask) | ((static_cast<std::uint64_t>(v) << f.bit_offset) & mask);
    std::memcpy(dst, &raw, bytes);
    return nullptr;
}

int conversion_score(object_ref const &v, ctype const &type)
{
    auto const &target = type.ref != ctype::ref_kind::none ? *type.elem : type;
    if (target.is_std_string)
        return v->kind() == object_kind::string ? 9 : 0;

    switch (v->kind())
    {
    case object_kind::boolean:
        return target.kind == c_kind::bool_ ? 10 : target.is_integer() ? 4 : 0;
    case object_kind::int_:
        if (target.kind == c_kind::i32 && target.name == "int")
            return 10;
        if (target.kind == c_kind::bool_)
            return 2;
        return target.is_integer() ? 7 : target.is_floating() ? 5 : type.is_pointer() ? 1 : 0;
    case object_kind::long_:
        if (target.kind == c_kind::i64)
            return 10;
        return target.is_integer() ? 6 : target.is_floating() ? 4 : type.is_pointer() ? 1 : 0;
    case object_kind::double_:
        return target.kind == c_kind::f64   ? 10
               : target.is_floating()       ? 9
               : target.is_integer()        ? 2
                                            : 0;
    case object_kind::string:
        if (target.is_c_string())
            return 10;
        return target.is_pointer() && target.elem->kind == c_kind::void_ ? 3
               : target.is_pointer() && target.elem->size == 1           ? 5
               : target.is_char()                                        ? 1
                                                                         : 0;
    case object_kind::null:
        return type.is_pointer() && type.ref == ctype::ref_kind::none ? 8 : 0;
    case object_kind::struct_:
    {
        auto &s = static_cast<obj::struct_object &>(*v);
        auto const &pointee = type.is_pointer() ? *type.elem : type;
        if (s.layout && pointee.is_struct())
        {
            if (s.layout.get() == &pointee)
                return 10;
            return base_offset(*s.layout, pointee) ? 8 : 0;
        }
        return type.is_pointer() && pointee.kind == c_kind::void_ ? 3 : type.is_struct() ? 1 : 0;
    }
    case object_kind::pointer:
    {
        if (!type.is_pointer())
            return 0;
        auto &p = static_cast<obj::pointer_object &>(*v);
        if (same_type(*p.elem, *type.elem))
            return 10;
        if (p.elem->is_struct() && type.elem->is_struct())
            return base_offset(*p.elem, *type.elem) ? 8 : 0;
        return 3;
    }
    case object_kind::function:
    case object_kind::method:
        return type.is_pointer() && type.elem->kind == c_kind::function ? 10
               : type.is_pointer() && type.elem->kind == c_kind::void_  ? 3
                                                                        : 0;
    case object_kind::reference:
        return type.is_pointer() ? 8 : 0;
    case object_kind::array:
        return type.is_pointer() ? 6 : type.is_struct() ? 2 : 0;
    case object_kind::map:
        return type.is_struct() ? 4 : 1;
    default:
        return type.kind == c_kind::object || type.is_pointer() ? 3 : 1;
    }
}

void run_callback(interpreter &in,
                  object_ref const &fn,
                  object_ref const &self,
                  signature const &sig,
                  void *const *args,
                  std::size_t skip,
                  void *ret)
{
    interpreter::lock locked{in};
    /** an earlier callback already failed: don't run anything until C returns */
    if (in.pending_error)
        return;
    try
    {
        args_t values;
        for (std::size_t i = skip; i < sig.params.size(); ++i)
            values.push_back(from_c(args[i], sig.params[i]));
        auto result = self ? in.call_function(fn, self, std::move(values))
                           : in.call(fn, std::move(values));
        if (sig.ret->kind == c_kind::void_)
            return;
        /** C has to receive something valid, so the temporaries stay with the function */
        auto keep = std::make_shared<conversion>();
        if (sig.ret->is_std_string)
            new (ret) std::string{result->to_str()};
        else if (result->kind() != object_kind::null || sig.ret->is_pointer() ||
                 sig.ret->kind == c_kind::objc_id)
            to_c(ret, *sig.ret, result, *keep);
        if (sig.ret->kind == c_kind::object)
            result->c_retain(); // a new reference, like the functions of kpp.h
        if (sig.ret->kind == c_kind::objc_id)
            objc::retain(get<void *>(ret));
        if (sig.ret->kind == c_kind::object || sig.ret->kind == c_kind::objc_id)
            return;
        static thread_local std::deque<std::shared_ptr<conversion>> recent;
        if (!keep->buffers.empty() || !keep->objects.empty())
        {
            recent.push_back(std::move(keep));
            if (recent.size() > 64)
                recent.pop_front();
        }
    }
    catch (...)
    {
        in.pending_error = std::current_exception();
    }
}

void *function_pointer(object_ref const &fn, std::shared_ptr<signature> const &sig)
{
    auto &closures = fn->kind() == object_kind::function
                         ? static_cast<obj::function_object &>(*fn).closures
                         : static_cast<obj::method_object &>(*fn).closures;
    for (auto const &[s, c] : closures)
        if (s == sig || same_signature(*s, *sig))
            return c->code();

    std::weak_ptr<object> weak = fn;
    auto &in = interpreter::current();
    auto c = std::make_unique<closure>(sig,
                                       [&in, weak, sig](void *const *args, void *ret)
                                       {
                                           if (auto target = weak.lock())
                                               run_callback(
                                                   in, target, nullptr, *sig, args, 0, ret);
                                       });
    auto *code = c->code();
    closures.emplace_back(sig, std::move(c));
    return code;
}

void run_native(interpreter &in, std::function<void()> const &fn)
{
    std::string error;
    bool failed = false;
    {
        interpreter::unlock unlocked{in};
        errno = 0;
        try
        {
            fn();
        }
        catch (std::exception const &e)
        {
            failed = true;
            error = e.what();
        }
        catch (...)
        {
            failed = true;
            error = "unknown C++ (or Objective-C) exception";
        }
        in.last_errno = errno;
    }
    /** it only passed through C++ */
    in.check_pending_error();
    if (failed)
        panic("{}", error);
}

object_ref call_c(interpreter &in,
                  cpp_function const &fn,
                  void *address,
                  std::vector<void *> prefix,
                  args_t const &args)
{
    auto const &sig = *fn.sig;
    auto const count = sig.params.size();

    /** missing arguments use the default ones */
    std::size_t required = count;
    while (required > 0 && required <= fn.defaults.size() && fn.defaults[required - 1])
        required--;
    if (args.size() < required || (args.size() > count && !sig.variadic))
        panic("{} expects {}{} argument{}, got {}",
              fn.name,
              sig.variadic || required != count ? "at least " : "",
              required,
              required == 1 ? "" : "s",
              args.size());

    bool const compiled = !address && fn.glue;
    conversion conv;
    conv.copied_by_callee = compiled;
    std::vector<ctype const *> types;
    std::vector<void *> values;
    std::vector<ctype_ref> extra;
    for (auto &p : prefix)
    {
        types.push_back(builtin("pointer").get());
        values.push_back(&p);
    }
    for (std::size_t i = 0; i < std::max(count, args.size()); ++i)
    {
        object_ref v;
        if (i < args.size())
            v = args[i];
        else
        {
            auto const &d = *fn.defaults[i];
            v = d.type == const_value::kind::integer    ? obj::number(d.i)
                : d.type == const_value::kind::floating ? obj::real(d.d)
                : d.type == const_value::kind::string   ? obj::string(d.s)
                                                        : obj::null();
            /** `void *p = 0` */
            if (d.type == const_value::kind::integer && d.i == 0 && sig.params[i]->is_pointer() &&
                sig.params[i]->ref == ctype::ref_kind::none)
                v = obj::null();
        }
        if (i >= count)
            extra.push_back(natural_type(v));
        auto const &type = i < count ? sig.params[i] : extra.back();
        if (type->is_struct())
            complete_type(*type);
        auto *mem = conv.allocate(type->size);
        try
        {
            to_c(mem, *type, v, conv);
        }
        catch (script_error const &e)
        {
            panic("{}, in argument {} of {}", e.what(), i + 1, fn.name);
        }
        types.push_back(type.get());
        values.push_back(mem);
    }

    if (sig.ret->is_struct())
        complete_type(*sig.ret);
    else if (sig.ret->is_pointer() && sig.ret->elem->is_struct() &&
             (sig.ret->ref != ctype::ref_kind::none || sig.ret->elem->name.ends_with('>')))
        complete_type(*sig.ret->elem);

    /** structs are written directly in their new object */
    std::shared_ptr<obj::struct_object> result_struct;
    void *ret;
    if (sig.ret->is_struct() && !sig.ret->is_std_string)
    {
        if (!sig.ret->complete)
            panic("{} returns an incomplete type", fn.name);
        result_struct = obj::make_object<obj::struct_object>(type_for(sig.ret));
        ret = result_struct->data;
    }
    else
        ret = conv.allocate(sig.ret->size);

    auto const fixed = count + prefix.size();
    run_native(in,
               [&]
               {
                   if (compiled)
                       fn.glue(values.data(), ret);
                   else
                       call(address, *sig.ret, types, fixed, sig.variadic, values.data(), ret);
               });

    if (sig.ret->is_std_string)
        conv.cleanup.push_back(
            [ret]
            {
                std::destroy_at(static_cast<std::string *>(ret));
            });
    in.check_pending_error();
    for (auto &f : conv.after)
        f();

    if (result_struct)
    {
        if (auto destroy = find_destructor(sig.ret, nullptr))
            result_struct->destructor = destroy;
        return result_struct;
    }
    auto result = from_c(ret, sig.ret);
    if (sig.ret->kind == c_kind::object && get<void *>(ret))
        result->c_release(); // it was a new reference
    return result;
}

object_ref make_c_function(cpp_function fn, std::shared_ptr<library> lib)
{
    function f;
    f.name = fn.name;
    f.sig = fn.sig;
    f.is_static = true;
    f.native = [fn = std::move(fn), lib](interpreter &in, object_ref const &, args_t const &args) mutable
    {
        auto *address = resolve(fn, lib);
        if (!address && !fn.glue)
            panic("no symbol {} in library {}", fn.symbol, lib ? lib->name : "");
        return call_c(in, fn, address, {}, args);
    };
    return obj::make_object<obj::function_object>(std::move(f));
}

obj::type_object *type_for(ctype_ref const &type)
{
    if (type->script_type)
        return type->script_type;

    auto *base = obj::types().object;
    auto *t = obj::make_type(type->name.empty() ? "<anonymous struct>" : type->name, base);
    t->layout = type;
    t->is_extern = true;
    type->script_type = t;
    if (type->cls && type->cls->dynamic)
        bind_dynamic(t, type);
    else if (type->cls && type->cls->is_class)
        bind_class(t, type, nullptr);
    return t;
}

} // namespace kpp::ffi
