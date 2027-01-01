/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace kpp::obj
{
struct type_object;
}

namespace kpp::ffi
{

struct ctype;
struct cpp_class;

/** unit of the memory allocated for C values: always zeroed, and aligned for any type */
struct alignas(std::max_align_t) memory_block
{
    std::byte bytes[alignof(std::max_align_t)]{};
};
using ctype_ref = std::shared_ptr<ctype>;

enum class c_kind
{
    void_,
    bool_,
    i8,
    u8,
    i16,
    u16,
    i32,
    u32,
    i64,
    u64,
    f32,
    f64,
    long_double,
    pointer,
    array,
    struct_, // and union
    function,
    /** kpp_object *, any object of the language as an opaque handle (see kpp.h) */
    object,
    /** Objective-C id / Class and SEL */
    objc_id,
    objc_sel,
};

struct field_desc
{
    std::string name;
    ctype_ref type;
    std::size_t offset = 0;
    /** only for bit-fields */
    unsigned bit_width = 0;
    unsigned bit_offset = 0;
};

struct signature
{
    ctype_ref ret;
    std::vector<ctype_ref> params;
    bool variadic = false;
};

/** Any C (or C++) type. Scalars are unique, so they can be compared by pointer */
struct ctype
{
    c_kind kind{};
    std::size_t size = 0;
    std::size_t align = 1;
    std::string name;

    /** pointer: what it points to. array: the element */
    ctype_ref elem;
    std::size_t count = 0;
    /** `const T *`, only matters for C++ names */
    bool elem_const = false;
    /** C++ `T &` and `T &&`: pointers under the hood */
    enum class ref_kind
    {
        none,
        lvalue,
        rvalue
    } ref = ref_kind::none;

    std::shared_ptr<signature> sig;

    /** structs */
    std::vector<field_desc> fields;
    bool is_union = false;
    bool complete = true;
    bool packed = false;
    /** C++ classes with a copy constructor or destructor are always passed by address */
    bool by_address = false;
    bool is_std_string = false;
    std::shared_ptr<cpp_class> cls;
    /** the type of the language that represents this struct, created when needed */
    obj::type_object *script_type = nullptr;

    /** the "pointer" of @extern: numbers and arrays are given as text, so puts(5) works */
    bool accepts_text = false;

    bool is_integer() const
    {
        return kind >= c_kind::bool_ && kind <= c_kind::u64;
    }
    bool is_floating() const
    {
        return kind >= c_kind::f32 && kind <= c_kind::long_double;
    }
    bool is_struct() const
    {
        return kind == c_kind::struct_;
    }
    bool is_pointer() const
    {
        return kind == c_kind::pointer;
    }
    bool is_char() const
    {
        return size == 1 && name == "char";
    }
    /** char *: converted from and to strings */
    bool is_c_string() const
    {
        return is_pointer() && elem->is_char();
    }

    /** also looks inside of anonymous structs and base classes; the offset is from the start of
     *  this type. Virtual bases need the address of the object */
    std::optional<field_desc> find_field(std::string_view name, void const *object = nullptr) const;
    /** C source for a declaration of this type, "int (*name)(int)" */
    std::string declare(std::string const &name = "") const;
};

/** "int", "unsigned long", ... and the short names of the language: "uchar", "pointer" */
ctype_ref builtin(std::string_view name);
ctype_ref pointer_to(ctype_ref elem, bool elem_const = false);
ctype_ref reference_to(ctype_ref elem, bool elem_const, bool rvalue);
ctype_ref array_of(ctype_ref elem, std::size_t count);
ctype_ref function_type(signature sig);

/** Computes size, alignment and field offsets, just like the C compiler does.
 *  `start` is where the first field may go (after the base classes or the vtable pointer).
 *  Returns the size without the padding at the end. */
std::size_t compute_layout(ctype &type, std::size_t start = 0, std::size_t start_align = 1);
std::size_t align_up(std::size_t value, std::size_t align);

/** compares the types structurally; structs only match themselves */
bool same_type(ctype const &a, ctype const &b);
bool same_signature(signature const &a, signature const &b);
/** a struct that isn't registered anywhere */
ctype_ref new_struct(std::string name, bool is_union = false);

/** typedefs, structs and classes, by name ("Color", "struct stat", "geo::Shape") */
struct type_registry
{
    ctype_ref find(std::string const &name) const;
    void define(std::string const &name, ctype_ref type);

private:
    std::unordered_map<std::string, ctype_ref> m_types;
};
type_registry &types();

/** parses any type written in C, "const char *", "int (*)(int, void *)", "Color*", "int[4]".
 *  Panics when it's invalid. */
ctype_ref parse_type(std::string const &text);

/** a call signature from separated types, the last one may be "..." */
signature make_signature(std::string const &ret, std::vector<std::string> const &params);

} // namespace kpp::ffi
