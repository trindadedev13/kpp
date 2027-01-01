/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
/*
 * Reads C and C++ declarations, so the prototypes of a library can be used as they are in its
 * header (or manual).
 */
#pragma once

#include <filesystem>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "kpp/ffi/cpp.hpp"
#include "kpp/ffi/ctype.hpp"

namespace kpp::ffi
{

struct declarations
{
    /** in which C++ namespace it was declared, empty for C */
    using scope_path = std::vector<std::string>;

    struct function
    {
        scope_path scope;
        cpp_function fn;
    };
    struct variable
    {
        scope_path scope;
        std::string name;
        std::string symbol;
        ctype_ref type;
    };
    struct constant
    {
        scope_path scope;
        std::string name;
        const_value value;
    };
    struct type
    {
        scope_path scope;
        std::string name;
        ctype_ref type;
    };

    /** something that only the compiler understands, used by its name */
    struct dynamic
    {
        enum class kind
        {
            function, // or a function template
            class_,
            class_template
        } type;
        scope_path scope;
        std::string name;
    };

    std::vector<function> functions;
    std::vector<variable> variables;
    std::vector<constant> constants;
    std::vector<type> types;
    std::vector<dynamic> dynamics;
    /** `inline namespace v1`: its contents are also in the parent */
    std::set<scope_path> inline_scopes;
    std::shared_ptr<cpp_unit> unit;
};

struct parse_options
{
    bool cpp = false;
    /** ignore what can't be understood instead of failing, for real headers */
    bool lenient = false;
    /** lets the compiler help with templates and inline functions */
    std::shared_ptr<cpp_unit> unit = nullptr;
};

/** Structs and typedefs are also registered in ffi::types() */
declarations parse_declarations(std::string const &source, parse_options options);

/** `source` is the output of `cc -E -dM`; keeps only the macros that are constants */
void parse_macros(std::string const &source, declarations &out);

/** null if it can't be understood */
ctype_ref parse_cpp_type(std::string const &text, std::shared_ptr<cpp_unit> unit);

/** C++ source code with its own #include lines */
declarations read_source(std::string const &source,
                         std::vector<std::string> const &flags,
                         std::vector<std::filesystem::path> const &dirs);

/** the declarations and constants of a header, using the C compiler to preprocess it */
declarations read_header(std::string const &header,
                         std::vector<std::string> const &flags,
                         std::vector<std::filesystem::path> const &dirs);

} // namespace kpp::ffi
