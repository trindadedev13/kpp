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
#include "kpp/ffi/glue.hpp"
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
    /** whoever receives the C++ objects makes the copies */
    bool copied_by_callee = false;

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

/** Where the function is, in the library or in the program. If it only exists in the header it's
 *  compiled: then returns null, and fn.glue is used */
void *resolve(cpp_function &fn, std::shared_ptr<library> const &lib, bool as_base = false);

/** runs C code without the lock; its exceptions become errors of the language */
void run_native(interpreter &in, std::function<void()> const &fn);

/** the type of the value when nobody says which one it should be */
ctype_ref natural_type(object_ref const &v);

/** an object that calls a C function; its address is only resolved when needed */
object_ref make_c_function(cpp_function fn, std::shared_ptr<library> lib);

/** the same for C++ functions with the same name, chosen by their parameters */
object_ref make_overloaded_function(std::vector<cpp_function> fns, std::shared_ptr<library> lib);

/** the type of the language that represents a C struct or a C++ class */
obj::type_object *type_for(ctype_ref const &type);

/** ---- C++ classes (cpp_bridge.cpp) ---- */

/** false when it was built with KPP_CPP=OFF, see no_cpp.cpp */
bool has_cpp();

/** defines constructors and methods in the type */
void bind_class(obj::type_object *type, ctype_ref const &layout, std::shared_ptr<library> lib);
/** if `self` is a struct that inherits from a C++ class, makes its virtual methods visible to C++ */
void install_vtable(interpreter &in, obj::struct_object &self);
/** what has to be called when an object of this class dies, or null */
void (*find_destructor(ctype_ref const &type, std::shared_ptr<library> const &lib))(void *);
/** the address of the `base` subobject */
void *upcast(obj::struct_object const &self, ctype const &base);

/** ---- what only the compiler understands (dynamic.cpp) ---- */

/** Calls `expr`, where $S is the object of type `self_type`, and $0, $1... the arguments.
 *  `self` is kept alive by results that point to it */
object_ref call_dynamic(interpreter &in,
                        cpp_unit &unit,
                        std::string const &expr,
                        std::string const &self_type,
                        void *self_address,
                        object_ref const &self,
                        args_t const &args);
/** a function or class template */
object_ref make_template(std::shared_ptr<cpp_unit> unit, std::string name, bool is_class);
/** `name<args>`, or null if it isn't a template */
object_ref apply_template(object_ref const &o, std::string const &args);
/** the class known only by the compiler, which can be the parent of this one. Or null */
ctype_ref dynamic_part(ctype_ref const &type);
/** templates inside of a class that we know */
object_ref template_method(ctype_ref const &layout, std::string const &name, bool is_static);
void bind_dynamic(obj::type_object *type, ctype_ref const &layout);
/** "$0, $1" */
std::string argument_list(std::size_t count);

/** null, or false, if there isn't a field with this name */
object_ref dynamic_field(obj::struct_object &self, std::string const &name);
bool set_dynamic_field(obj::struct_object &self, std::string const &name, object_ref const &value);

/** calls `step` with each element, until it returns false. Returns false if `o` isn't from C++ */
bool iterate(interpreter &in, object_ref const &o, std::function<bool(object_ref)> const &step);
/** the same, but each call returns the next value, or nothing in the end */
std::function<object_ref()> make_iterator(interpreter &in, object_ref const &o);

} // namespace kpp::ffi
