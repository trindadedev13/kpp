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

struct cpp_unit;

enum class access_kind
{
    public_,
    protected_,
    private_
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
    /** `= default`, or not even written */
    bool is_defaulted = false;
    /** position in the virtual table of the class that declares it */
    int slot = -1;

    /** linker name. Constructors and destructors have a second one, used by subclasses */
    std::string symbol;
    std::string base_symbol;
    void *address = nullptr;

    /** the class where it was declared, null for functions */
    ctype *owner = nullptr;

    /** ---- to compile a call of it, when it isn't in the library (see glue.hpp) ---- */

    /** how it's written in C++, with the namespaces if it isn't a method */
    std::string source;
    access_kind access = access_kind::public_;
    bool is_pure = false;
    /** the header has its code: inline functions */
    bool has_body = false;
    /** static in the header, so a symbol with this name is another thing */
    bool is_local = false;
    std::shared_ptr<cpp_unit> unit;
    int unit_index = -1;
    void (*glue)(void **args, void *ret) = nullptr;
};

struct cpp_class
{
    struct base_class
    {
        ctype_ref type;
        /** only for the ones that aren't virtual */
        std::size_t offset = 0;
        bool is_virtual = false;
    };
    struct virtual_base
    {
        ctype_ref type;
        /** in an object of exactly this class */
        std::size_t offset;
        /** in the virtual table, where the offset for any other object is */
        std::ptrdiff_t table_position;
    };

    name_path path;
    std::vector<base_class> bases;
    /** all of them, including the ones from the bases */
    std::vector<virtual_base> vbases;
    std::vector<cpp_function> methods;

    bool is_class = false; // false for enums and C structs seen by C++
    bool has_vptr = false;
    /** its virtual table starts with the one of this base (that can be an indirect one) */
    ctype *primary = nullptr;
    bool primary_virtual = false;
    int slots = 0;
    /** without the virtual bases and the padding at the end, which subclasses can reuse */
    std::size_t data_size = 0;
    std::size_t base_align = 1;

    /** where it was declared, null when it can't be compiled */
    std::shared_ptr<cpp_unit> unit;
    /** only the compiler knows what's inside, std::vector<int> */
    bool dynamic = false;
    /** methods that the compiler has to choose: templates, or with `auto` */
    std::vector<std::string> dynamic_methods;
    /** some field has a default value, so creating it needs the constructor */
    bool has_default_values = false;
    void (*destroy)(void *) = nullptr;
    void *glue = nullptr;
    bool tried_all = false;
    bool tried_destroy = false;
    bool tried_complete = false;
};

/** Offset of the base class inside of the derived one. The place of virtual bases is read from
 *  `object`, without it it's assumed to be exactly a `derived` */
std::optional<std::size_t>
base_offset(ctype const &derived, ctype const &base, void const *object = nullptr);

/** places the bases, fields and virtual methods */
void layout_class(ctype &type, bool pod);
/** how many words its virtual table has before the methods */
std::size_t vtable_prefix_size(ctype const &type, bool is_virtual);

/** the same name and parameters */
bool same_method(cpp_function const &a, cpp_function const &b);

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
