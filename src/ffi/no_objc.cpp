/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
/*
 * Replaces the Objective-C bridge when it isn't built (KPP_OBJC=OFF).
 */
#ifdef KPP_NO_OBJC

#include "kpp/ffi/objc.hpp"

namespace kpp::objc
{

[[noreturn]] static void missing()
{
    panic("this kpp was built without Objective-C (KPP_OBJC=OFF)");
}

bool is_built()
{
    return false;
}

obj::type_object *find_class(std::string const &)
{
    missing();
}
obj::type_object *native_base(obj::type_object *)
{
    return nullptr;
}
void register_subclass(interpreter &, obj::type_object *)
{
    missing();
}
object_ref allocate(obj::type_object *)
{
    missing();
}
void *id_of(object_ref const &)
{
    return nullptr;
}
void retain(void *)
{
}
void *to_c(object_ref const &, bool, ffi::conversion &)
{
    missing();
}
object_ref from_c(void *, bool, bool)
{
    missing();
}
object_ref make_weak(object_ref const &)
{
    missing();
}
object_ref with_pool(interpreter &, object_ref const &)
{
    missing();
}
object_ref make_block(object_ref const &, std::shared_ptr<ffi::signature>)
{
    missing();
}

} // namespace kpp::objc

#endif
