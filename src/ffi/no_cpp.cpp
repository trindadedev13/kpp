/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
/*
 * Replaces the C++ bridge when it isn't built (KPP_CPP=OFF): everything about C keeps working.
 */
#ifdef KPP_NO_CPP

#include <dlfcn.h>

#include "kpp/ffi/glue.hpp"
#include "kpp/ffi/marshal.hpp"

namespace kpp::ffi
{

[[noreturn]] static void missing()
{
    panic("this kpp was built without C++ (KPP_CPP=OFF)");
}

bool has_cpp()
{
    return false;
}

/** ---- structs that inherit from other ones: the parent is the first field, without a name ---- */

std::optional<std::size_t> base_offset(ctype const &derived, ctype const &base, void const *)
{
    for (auto const *t = &derived; t; t = t->fields.empty() ? nullptr : t->fields[0].type.get())
    {
        if (t == &base)
            return 0;
        if (!t->is_struct() || t->fields.empty() || !t->fields[0].name.empty())
            break;
    }
    return {};
}

std::optional<field_desc> ctype::find_field(std::string_view field, void const *object) const
{
    for (auto const &f : fields)
        if (f.name == field)
            return f;
    /** anonymous structs and unions too */
    for (auto const &f : fields)
        if (f.name.empty() && f.type->is_struct())
            if (auto inner = f.type->find_field(field, object))
            {
                inner->offset += f.offset;
                return inner;
            }
    return {};
}

/** ---- functions ---- */

void *resolve(cpp_function &fn, std::shared_ptr<library> const &lib, bool)
{
    if (!fn.address && !fn.is_local && lib)
        fn.address = lib->find(fn.symbol);
    if (!fn.address && !fn.is_local)
        fn.address = dlsym(RTLD_DEFAULT, fn.symbol.c_str());
    if (!fn.address && fn.has_body)
        panic("{} only exists in the header, and compiling it needs a kpp with C++ (KPP_CPP=ON)",
              fn.source.empty() ? fn.name : fn.source);
    return fn.address;
}

void (*find_destructor(ctype_ref const &, std::shared_ptr<library> const &))(void *)
{
    return nullptr;
}

/** C has no overloads, so they're declarations of the same function */
object_ref make_overloaded_function(std::vector<cpp_function> fns, std::shared_ptr<library> lib)
{
    for (auto &fn : fns)
        if (!fn.has_body)
            return make_c_function(std::move(fn), std::move(lib));
    return make_c_function(std::move(fns[0]), std::move(lib));
}

/** ---- what only exists in C++ ---- */

void bind_class(obj::type_object *, ctype_ref const &, std::shared_ptr<library>)
{
    missing();
}
void bind_dynamic(obj::type_object *, ctype_ref const &)
{
    missing();
}
object_ref make_template(std::shared_ptr<cpp_unit>, std::string, bool)
{
    missing();
}
object_ref apply_template(object_ref const &, std::string const &)
{
    missing();
}
ctype_ref dynamic_part(ctype_ref const &)
{
    return nullptr;
}
ctype_ref dynamic_type(std::shared_ptr<cpp_unit> const &, std::string const &)
{
    missing();
}
bool complete_type(ctype &)
{
    return false;
}
object_ref dynamic_field(obj::struct_object &, std::string const &)
{
    return nullptr;
}
bool set_dynamic_field(obj::struct_object &, std::string const &, object_ref const &)
{
    return false;
}
std::function<object_ref()> make_iterator(interpreter &, object_ref const &)
{
    return nullptr;
}

void layout_class(ctype &, bool)
{
    missing();
}
std::string mangle_function(name_path const &, cpp_function const &, char const *)
{
    missing();
}
std::string mangle_variable(name_path const &)
{
    missing();
}
cpp_operator const *find_operator(std::string const &, std::size_t)
{
    return nullptr;
}
ctype_ref std_string_type()
{
    missing();
}
void add_default_args(name_part &)
{
}
std::string const &std_inline_namespace()
{
    static std::string const nothing;
    return nothing;
}

} // namespace kpp::ffi

#endif
