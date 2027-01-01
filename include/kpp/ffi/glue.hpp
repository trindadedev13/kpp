/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
/*
 * Templates and inline functions don't exist in the library, only in the header. To use them, a
 * small C++ file with functions that call them is written and compiled, when they're needed. The
 * results are kept in a cache, so the compiler only runs once for each one.
 */
#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "kpp/ffi/cpp.hpp"

namespace kpp::ffi
{

/** every compiled function: `args` are the addresses of the values, `ret` where the result goes */
using glue_fn = void (*)(void **args, void *ret);

/** What the compiler knows about a type. The glue code has the same struct */
struct glue_info
{
    enum : int
    {
        nothing,
        boolean,
        signed_,
        unsigned_,
        floating,
        string,
        object,
        pointer
    };
    int kind;
    /** only the address is in `ret` */
    int is_reference;
    /** __PRETTY_FUNCTION__ with the type. Of pointers, it's what they point to */
    char const *name;
    std::size_t size;
    std::size_t align;
    void (*destroy)(void *);
};

/** the source code that the glue needs: a header, or what was written in @cppdef */
struct cpp_unit
{
    std::string code;
    std::vector<std::string> flags;
    /** changes when the header (or something included by it) does */
    std::string digest;

    /** a call chosen by the compiler, from the types of the arguments */
    struct call
    {
        glue_fn run = nullptr;
        glue_info info{};
        std::string error; // when it's invalid
    };
    std::unordered_map<std::string, call> calls;

    /** functions which only exist in the header */
    std::vector<cpp_function> functions;
    std::vector<glue_fn> compiled;
    bool tried_all = false;

    /** reading the header is what takes time, so after some calls it's precompiled */
    int compilations = 0;
    std::string precompiled;
};

/** runs the C or C++ compiler; panics if there isn't one. Returns what it has printed */
std::string run_compiler(bool cpp, std::vector<std::string> const &args, bool errors, int &status);

/** a different text for each content */
std::string digest_of(std::string const &text);

/** compiles and loads `body` after the code of the unit. Returns null, with the error, if it's
 *  invalid */
void *compile_glue(cpp_unit &unit, std::string const &body, std::string &error);

/** the call of `expr`, where $S is the object, and $0, $1... the arguments. `types` are C++ types,
 *  starting with the one of S if `has_self` */
cpp_unit::call const *find_call(cpp_unit &unit,
                                std::string const &expr,
                                std::vector<std::string> const &types,
                                bool has_self,
                                std::string const &before = "");

/** a class that sends its virtual methods to the language */
struct cpp_child
{
    /** the methods that C++ will call */
    std::vector<std::string> overrides;
    /** its definition, where it's called kpp_child */
    std::string code;
};
/** `methods` are the ones written in the language; not all of them have to exist in C++ */
cpp_child make_child(ctype const &type, std::vector<std::string> const &methods);
/** what the generated methods call. The results are the same of cpp_unit::call */
using child_callback = bool (*)(void *context,
                                void *self,
                                char const *method, // null when it was destroyed
                                int count,
                                void **args,
                                glue_info const *infos, // the last one is the result
                                void *ret);

/** for functions with known parameters; null if it can't be compiled */
glue_fn function_glue(cpp_unit &unit, int index, std::string &error);
glue_fn method_glue(ctype &type, cpp_function const &fn, std::string &error);
/** destroys any object of this class, null if there's nothing to do */
void (*destructor_glue(ctype &type))(void *);
glue_fn default_constructor_glue(ctype &type, std::string &error);

/** asks the compiler for the size of a class which our parser can't understand */
bool complete_type(ctype &type);
/** a class known only by the compiler: std::vector<int> */
ctype_ref dynamic_type(std::shared_ptr<cpp_unit> const &unit, std::string const &name);
void set_type_info(ctype &type, glue_info const &info);
/** the name inside of __PRETTY_FUNCTION__ */
std::string type_name(glue_info const &info);

} // namespace kpp::ffi
