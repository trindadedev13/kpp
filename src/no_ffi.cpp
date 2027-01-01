/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
/*
 * What the language asks from the FFI, which comes in the next part. Then this file is removed.
 */
#include "builtins/helpers.hpp"
#include "kpp/ffi/marshal.hpp"
#include "kpp/ffi/objc.hpp"
#include "kpp/interpreter.hpp"

namespace kpp
{

[[noreturn]] static void missing()
{
    panic("this version of kpp can't use C");
}

object_ref interpreter::directive_extern(ast::directive_expr const &, args_t const &)
{
    missing();
}
object_ref interpreter::directive_include(ast::directive_expr const &, args_t const &)
{
    missing();
}
object_ref interpreter::directive_declarations(ast::directive_expr const &, args_t const &)
{
    missing();
}

void builtins::register_pointers(interpreter &)
{
}

namespace ffi
{

/** ---- there are no types ---- */

ctype_ref builtin(std::string_view)
{
    return nullptr;
}
ctype_ref parse_type(std::string const &)
{
    missing();
}
signature make_signature(std::string const &, std::vector<std::string> const &)
{
    missing();
}
ctype_ref pointer_to(ctype_ref, bool)
{
    missing();
}
ctype_ref new_struct(std::string, bool)
{
    missing();
}
std::size_t compute_layout(ctype &, std::size_t, std::size_t)
{
    missing();
}
bool complete_type(ctype &)
{
    missing();
}
std::string ctype::declare(std::string const &) const
{
    missing();
}
std::optional<field_desc> ctype::find_field(std::string_view, void const *) const
{
    return {};
}
ctype_ref type_registry::find(std::string const &) const
{
    return nullptr;
}
void type_registry::define(std::string const &, ctype_ref)
{
}
type_registry &types()
{
    static type_registry registry;
    return registry;
}
obj::type_object *type_for(ctype_ref const &)
{
    missing();
}

/** ---- nor values of C ---- */

object_ref from_c(void const *, ctype_ref const &, object_ref)
{
    missing();
}
std::shared_ptr<void> store(void *, ctype const &, object_ref const &)
{
    missing();
}
object_ref read_field(void *, field_desc const &, object_ref)
{
    missing();
}
std::shared_ptr<void> write_field(void *, field_desc const &, object_ref const &)
{
    missing();
}
object_ref dynamic_field(obj::struct_object &, std::string const &)
{
    return nullptr;
}
bool set_dynamic_field(obj::struct_object &, std::string const &, object_ref const &)
{
    return false;
}
ctype_ref dynamic_part(ctype_ref const &)
{
    return nullptr;
}
std::function<object_ref()> make_iterator(interpreter &, object_ref const &)
{
    return nullptr;
}
object_ref apply_template(object_ref const &, std::string const &)
{
    missing();
}
object_ref call_c(interpreter &,
                  cpp_function const &,
                  void *,
                  std::vector<void *>,
                  args_t const &)
{
    missing();
}
closure::~closure() = default;
std::shared_ptr<library> library::load(std::string const &,
                                       std::vector<std::filesystem::path> const &)
{
    missing();
}

} // namespace ffi

namespace objc
{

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

} // namespace objc
} // namespace kpp
