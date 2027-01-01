/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
/*
 * Converts objects to C values and back.
 */
#pragma once

#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "kpp/ffi/cpp.hpp"
#include "kpp/ffi/ctype.hpp"
#include "kpp/ffi/library.hpp"
#include "kpp/object.hpp"

namespace kpp::ffi
{

/** temporaries needed by the values given to C */
struct conversion
{
    std::vector<object_ref> objects;
    std::deque<std::vector<memory_block>> buffers;
    /** run after the C function returns, to copy back what it has written */
    std::vector<std::function<void()>> after;
    /** always run, even when the function throws */
    std::vector<std::function<void()>> cleanup;

    conversion() = default;
    conversion(conversion const &) = delete;
    ~conversion();

    void *allocate(std::size_t size);
};

/** writes `value` in `dst` as a `type`; panics if it can't be converted */
void to_c(void *dst, ctype const &type, object_ref const &value, conversion &conv);

/** Reads a `type` from `src`. Structs are views of that memory if there's an owner, and copies
 *  otherwise */
object_ref from_c(void const *src, ctype_ref const &type, object_ref owner = nullptr);

/** to_c for memory that outlives the conversion: whoever owns it must keep the returned value */
std::shared_ptr<void> store(void *dst, ctype const &type, object_ref const &value);

/** knows about bit-fields; `base` is the start of the struct */
object_ref read_field(void *base, field_desc const &field, object_ref owner);
std::shared_ptr<void> write_field(void *base, field_desc const &field, object_ref const &value);

/** how well `value` fits in a parameter, to choose between overloads. 0 is impossible */
int conversion_score(object_ref const &value, ctype const &type);

/** a C function pointer for a function of the language, alive while the function is */
void *function_pointer(object_ref const &fn, std::shared_ptr<signature> const &sig);

/** runs `fn` from a closure: converts the arguments, and keeps any error for later */
void run_callback(interpreter &in,
                  object_ref const &fn,
                  object_ref const &self,
                  signature const &sig,
                  void *const *args,
                  std::size_t skip,
                  void *ret);

/** Calls a function with objects. `prefix` are pointers passed before the arguments: the `this`
 *  of C++, or the receiver and selector of Objective-C */
object_ref call_c(interpreter &in,
                  cpp_function const &fn,
                  void *address,
                  std::vector<void *> prefix,
                  args_t const &args);

/** an object that calls a C function; its address is only resolved when needed */
object_ref make_c_function(cpp_function fn, std::shared_ptr<library> lib);

/** the same for C++ functions with the same name, chosen by their parameters */
object_ref make_overloaded_function(std::vector<cpp_function> fns, std::shared_ptr<library> lib);

/** the type of the language that represents a C struct or a C++ class */
obj::type_object *type_for(ctype_ref const &type);

/** ---- C++ classes (cpp_bridge.cpp) ---- */

/** defines constructors and methods in the type */
void bind_class(obj::type_object *type, ctype_ref const &layout, std::shared_ptr<library> lib);
/** if `self` is a struct that inherits from a C++ class, makes its virtual methods visible to C++ */
void install_vtable(interpreter &in, obj::struct_object &self);
/** the address of the `base` subobject */
void *upcast(obj::struct_object const &self, ctype const &base);

} // namespace kpp::ffi
