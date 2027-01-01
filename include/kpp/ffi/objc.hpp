/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
/*
 * Objective-C. Everything is discovered at runtime: classes, methods and their types.
 * The runtime is only loaded when it's used, and it must have Apple's API: objc_msgSend and ARC.
 */
#pragma once

#include <memory>
#include <string>

#include "kpp/object.hpp"

namespace kpp::ffi
{
struct conversion;
}

namespace kpp::objc
{

/** a reference to an Objective-C object, retained while this is alive */
struct id_object : object
{
    static constexpr auto object_kind_value = object_kind::objc;
    /** takes a reference that the caller already has */
    id_object(void *id, obj::type_object *type);
    ~id_object() override;

    std::string to_str() const override;
    std::string repr() const override;
    bool set_property(symbol name, object_ref value) override;

    void *id;
};

/** false when it was built with KPP_OBJC=OFF, see no_objc.cpp */
bool is_built();

/** panics if the class doesn't exist */
obj::type_object *find_class(std::string const &name);

/** the closest Objective-C class that `type` inherits from, or null */
obj::type_object *native_base(obj::type_object *type);

/** registers a struct of the language that inherits from a class as a class too */
void register_subclass(interpreter &in, obj::type_object *type);
/** [[Type alloc] ...], without calling init */
object_ref allocate(obj::type_object *type);

void *id_of(object_ref const &o);
void retain(void *id);
/** strings, numbers, arrays and maps become NSString, NSNumber, NSArray and NSDictionary */
void *to_c(object_ref const &value, bool selector, ffi::conversion &conv);
/** `owned` when the caller already has a reference (+1) */
object_ref from_c(void *id, bool selector, bool owned);

/** a __weak reference: get() gives the object, or null when it's gone */
object_ref make_weak(object_ref const &o);
/** calls `fn` inside of an @autoreleasepool */
object_ref with_pool(interpreter &in, object_ref const &fn);

/** a block (^) that calls a function of the language */
object_ref make_block(object_ref const &fn, std::shared_ptr<ffi::signature> sig);

} // namespace kpp::objc
