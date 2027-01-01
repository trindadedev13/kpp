/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
/*
 * What we need to know about C++: classes, overloads, virtual tables and symbol names.
 * It follows the Itanium C++ ABI, used by GCC and Clang everywhere but on Windows (MSVC).
 */
#pragma once

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "kpp/ffi/ctype.hpp"

namespace kpp::ffi
{

/** one component of a::b<int>::c */
struct name_part
{
    std::string name;
    std::vector<ctype_ref> template_args;
};
using name_path = std::vector<name_part>;

/** a value known when parsing: enum constants, default arguments, macros */
struct const_value
{
    enum class kind
    {
        integer,
        floating,
        string,
        null
    } type = kind::integer;
    long long i = 0;
    double d = 0;
    std::string s;
};

struct cpp_function
{
    enum class kind
    {
        function, // includes static methods
        method,
        constructor,
        destructor
    } type = kind::function;

    /** the name used by the language: operators become "plus", "equals", ... */
    std::string name;
    std::shared_ptr<signature> sig; // doesn't include `this`
    std::vector<std::optional<const_value>> defaults;

    bool is_const = false;
    bool is_virtual = false;
    bool is_deleted = false;
    /** position in the virtual table of the class that declares it */
    int slot = -1;

    /** linker name. Constructors and destructors have a second one, used by subclasses */
    std::string symbol;
    std::string base_symbol;
    void *address = nullptr;

    /** the class where it was declared, null for functions */
    ctype *owner = nullptr;
};

struct cpp_class
{
    struct base_class
    {
        ctype_ref type;
        std::size_t offset;
    };

    name_path path;
    std::vector<base_class> bases;
    std::vector<cpp_function> methods;

    bool is_class = false; // false for enums and C structs seen by C++
    bool has_vptr = false;
    /** its virtual table starts with the one of bases[primary] */
    int primary = -1;
    int slots = 0;
    /** without the padding at the end, which subclasses can reuse */
    std::size_t data_size = 0;
};

/** offset of the base class inside of the derived one */
std::optional<std::size_t> base_offset(ctype const &derived, ctype const &base);

/** the method that `m` overrides in the primary bases (which share the virtual table) */
cpp_function const *find_overridden(cpp_class const &cls, cpp_function const &m);

/** "_ZN3geo6Circle4areaEv" */
std::string mangle_function(name_path const &path, cpp_function const &fn, char const *special);
std::string mangle_variable(name_path const &path);
std::string mangle_vtable(name_path const &path);

/** operator name in C++ -> {mangled, name in the language} */
struct cpp_operator
{
    char const *text;
    char const *mangled;
    char const *name;
};
cpp_operator const *find_operator(std::string const &text, std::size_t params);

/** std::string, passed and returned as a string of the language */
ctype_ref std_string_type();
/** std::vector<int> is std::vector<int, std::allocator<int>> */
void add_default_args(name_part &part);
/** namespaces that the standard library hides between std:: and its names, "__1" for libc++ */
std::string const &std_inline_namespace();

} // namespace kpp::ffi
