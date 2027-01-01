/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include "kpp/ffi/ctype.hpp"

#include <algorithm>
#include <climits>
#include <format>

#include "kpp/error.hpp"

namespace kpp::ffi
{

std::size_t align_up(std::size_t value, std::size_t align)
{
    return (value + align - 1) / align * align;
}

template <typename T>
static ctype_ref scalar(char const *name, c_kind kind)
{
    auto t = std::make_shared<ctype>();
    t->name = name;
    t->kind = kind;
    t->size = sizeof(T);
    t->align = alignof(T);
    return t;
}

template <typename T>
static ctype_ref integer(char const *name)
{
    constexpr bool sign = static_cast<T>(-1) < static_cast<T>(0);
    constexpr c_kind kind = sizeof(T) == 1   ? (sign ? c_kind::i8 : c_kind::u8)
                            : sizeof(T) == 2 ? (sign ? c_kind::i16 : c_kind::u16)
                            : sizeof(T) == 4 ? (sign ? c_kind::i32 : c_kind::u32)
                                             : (sign ? c_kind::i64 : c_kind::u64);
    return scalar<T>(name, kind);
}

static std::unordered_map<std::string, ctype_ref> make_builtins()
{
    std::unordered_map<std::string, ctype_ref> t;

    auto void_ = std::make_shared<ctype>();
    void_->kind = c_kind::void_;
    void_->name = "void";
    t["void"] = void_;

    t["bool"] = t["_Bool"] = scalar<bool>("bool", c_kind::bool_);
    t["char"] = integer<char>("char");
    t["signed char"] = integer<signed char>("signed char");
    t["unsigned char"] = t["uchar"] = integer<unsigned char>("unsigned char");
    t["short"] = integer<short>("short");
    t["unsigned short"] = t["ushort"] = integer<unsigned short>("unsigned short");
    t["int"] = integer<int>("int");
    t["unsigned int"] = t["uint"] = integer<unsigned int>("unsigned int");
    t["long"] = integer<long>("long");
    t["unsigned long"] = t["ulong"] = integer<unsigned long>("unsigned long");
    t["long long"] = t["longlong"] = integer<long long>("long long");
    t["unsigned long long"] = t["ulonglong"] = integer<unsigned long long>("unsigned long long");
    t["wchar_t"] = integer<wchar_t>("wchar_t");
    t["char8_t"] = integer<unsigned char>("char8_t");
    t["char16_t"] = integer<char16_t>("char16_t");
    t["char32_t"] = integer<char32_t>("char32_t");

    t["float"] = scalar<float>("float", c_kind::f32);
    t["double"] = scalar<double>("double", c_kind::f64);
    t["long double"] = scalar<long double>(
        "long double", sizeof(long double) == sizeof(double) ? c_kind::f64 : c_kind::long_double);

    t["int8_t"] = t["signed char"];
    t["uint8_t"] = t["unsigned char"];
    t["int16_t"] = t["short"];
    t["uint16_t"] = t["unsigned short"];
    t["int32_t"] = t["int"];
    t["uint32_t"] = t["unsigned int"];
    /** long on Linux, long long on macOS */
    t["int64_t"] = std::is_same_v<std::int64_t, long> ? t["long"] : t["long long"];
    t["uint64_t"] =
        std::is_same_v<std::uint64_t, unsigned long> ? t["unsigned long"] : t["unsigned long long"];
    for (auto name : {"size_t", "uintptr_t"})
        t[name] = t["unsigned long"];
    for (auto name : {"ssize_t", "ptrdiff_t", "intptr_t"})
        t[name] = t["long"];

    t["pointer"] = std::make_shared<ctype>(*pointer_to(void_));
    t["pointer"]->accepts_text = true;
    t["string"] = pointer_to(t["char"], true);

    t["object"] = scalar<void *>("object", c_kind::object);
    t["id"] = scalar<void *>("id", c_kind::objc_id);
    t["Class"] = scalar<void *>("Class", c_kind::objc_id);
    t["instancetype"] = t["id"];
    t["SEL"] = scalar<void *>("SEL", c_kind::objc_sel);
    return t;
}

ctype_ref builtin(std::string_view name)
{
    static auto const table = make_builtins();
    auto it = table.find(std::string{name});
    return it == table.end() ? nullptr : it->second;
}

ctype_ref pointer_to(ctype_ref elem, bool elem_const)
{
    /** the objects of the language, in kpp.h */
    if (elem->is_struct() && elem->name == "kpp_object")
        return builtin("object");
    auto t = std::make_shared<ctype>();
    t->kind = c_kind::pointer;
    t->size = sizeof(void *);
    t->align = alignof(void *);
    t->elem = std::move(elem);
    t->elem_const = elem_const;
    return t;
}

ctype_ref reference_to(ctype_ref elem, bool elem_const, bool rvalue)
{
    auto t = pointer_to(std::move(elem), elem_const);
    t->ref = rvalue ? ctype::ref_kind::rvalue : ctype::ref_kind::lvalue;
    return t;
}

ctype_ref array_of(ctype_ref elem, std::size_t count)
{
    if (elem->size == 0)
        panic("array of incomplete type {}", elem->declare());
    if (count > PTRDIFF_MAX / elem->size)
        panic("array is too big");
    auto t = std::make_shared<ctype>();
    t->kind = c_kind::array;
    t->size = elem->size * count;
    t->align = elem->align;
    t->elem = std::move(elem);
    t->count = count;
    return t;
}

ctype_ref function_type(signature sig)
{
    auto t = std::make_shared<ctype>();
    t->kind = c_kind::function;
    t->sig = std::make_shared<signature>(std::move(sig));
    return t;
}

ctype_ref new_struct(std::string name, bool is_union)
{
    auto t = std::make_shared<ctype>();
    t->kind = c_kind::struct_;
    t->name = std::move(name);
    t->is_union = is_union;
    t->complete = false;
    return t;
}

std::optional<field_desc> ctype::find_field(std::string_view field) const
{
    for (auto const &f : fields)
        if (f.name == field)
            return f;
    for (auto const &f : fields)
        if (f.name.empty() && f.type->is_struct())
            if (auto inner = f.type->find_field(field))
            {
                inner->offset += f.offset;
                return inner;
            }
    return {};
}

std::size_t compute_layout(ctype &type, std::size_t start, std::size_t start_align)
{
    /** counted in bits, because of bit-fields */
    std::size_t bits = start * CHAR_BIT;
    std::size_t max_align = start_align;
    std::size_t max_size = start;

    for (auto &f : type.fields)
    {
        if (!f.type || (f.type->size == 0 && f.type->kind != c_kind::array &&
                        !(f.type->is_struct() && f.type->complete)))
            panic("invalid type for field {}.{}", type.name, f.name);

        std::size_t const align = type.packed ? 1 : f.type->align;
        std::size_t const size_bits = f.type->size * CHAR_BIT;
        if (type.is_union)
            bits = 0;

        if (f.bit_width)
        {
            if (f.bit_width > size_bits)
                panic("bit-field {}.{} is wider than its type", type.name, f.name);
            /** it can't cross the boundaries of its type */
            if (!type.packed && bits / size_bits != (bits + f.bit_width - 1) / size_bits)
                bits = align_up(bits, size_bits);
            auto const unit = type.packed ? bits / CHAR_BIT : bits / size_bits * f.type->size;
            f.offset = unit;
            f.bit_offset = static_cast<unsigned>(bits - unit * CHAR_BIT);
            if (f.bit_offset + f.bit_width > 64)
                panic("unsupported packed bit-field {}.{}", type.name, f.name);
            bits += f.bit_width;
        }
        else
        {
            bits = align_up(bits, align * CHAR_BIT);
            f.offset = bits / CHAR_BIT;
            bits += size_bits;
        }
        /** `int : 0` was already turned into alignment by the parser */
        max_align = std::max(max_align, align);
        max_size = std::max(max_size, align_up(bits, CHAR_BIT) / CHAR_BIT);
    }

    type.align = max_align;
    type.size = align_up(max_size, max_align);
    type.complete = true;
    return max_size;
}

bool same_signature(signature const &a, signature const &b)
{
    if (a.variadic != b.variadic || a.params.size() != b.params.size() ||
        !same_type(*a.ret, *b.ret))
        return false;
    for (std::size_t i = 0; i < a.params.size(); ++i)
        if (!same_type(*a.params[i], *b.params[i]))
            return false;
    return true;
}

bool same_type(ctype const &a, ctype const &b)
{
    if (&a == &b)
        return true;
    if (a.kind != b.kind)
        return false;
    switch (a.kind)
    {
    case c_kind::pointer:
        return a.ref == b.ref && a.elem_const == b.elem_const && same_type(*a.elem, *b.elem);
    case c_kind::array:
        return a.count == b.count && same_type(*a.elem, *b.elem);
    case c_kind::function:
        return same_signature(*a.sig, *b.sig);
    case c_kind::struct_:
        return false;
    default:
        return a.name == b.name;
    }
}

std::string ctype::declare(std::string const &decl) const
{
    auto with_name = [&](std::string const &base)
    {
        return decl.empty() ? base : base + " " + decl;
    };

    switch (kind)
    {
    case c_kind::pointer:
    {
        std::string const mark = ref == ref_kind::lvalue   ? "&"
                                 : ref == ref_kind::rvalue ? "&&"
                                                           : "*";
        auto inner = mark + decl;
        if (elem->kind == c_kind::array || elem->kind == c_kind::function)
            inner = "(" + inner + ")";
        if (elem_const && elem->is_pointer())
            return elem->declare("const " + inner);
        return (elem_const ? "const " : "") + elem->declare(inner);
    }
    case c_kind::array:
        return elem->declare(std::format("{}[{}]", decl, count));
    case c_kind::function:
    {
        std::string params;
        for (auto const &p : sig->params)
            params += (params.empty() ? "" : ", ") + p->declare();
        if (sig->variadic)
            params += ", ...";
        else if (params.empty())
            params = "void";
        return sig->ret->declare(decl + "(" + params + ")");
    }
    case c_kind::object:
        return with_name("kpp_object *");
    default:
        return with_name(name.empty() ? "<anonymous struct>" : name);
    }
}

type_registry &types()
{
    static type_registry registry;
    return registry;
}

ctype_ref type_registry::find(std::string const &name) const
{
    if (auto it = m_types.find(name); it != m_types.end())
        return it->second;
    return builtin(name);
}

void type_registry::define(std::string const &name, ctype_ref type)
{
    m_types[name] = std::move(type);
}

} // namespace kpp::ffi
