/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include <algorithm>
#include <cstring>
#include <dlfcn.h>

#include "kpp/error.hpp"
#include "kpp/ffi/marshal.hpp"
#include "kpp/interpreter.hpp"

namespace kpp::ffi
{

using obj::as;
using fn_kind = cpp_function::kind;

void *upcast(obj::struct_object const &self, ctype const &base)
{
    auto off = self.layout ? base_offset(*self.layout, base, self.data) : std::nullopt;
    if (!off)
        panic("{} isn't a {}", self.type()->name, base.name);
    return self.data + *off;
}

bool has_cpp()
{
    return true;
}

static void *find_symbol(std::shared_ptr<library> const &lib, std::string const &symbol)
{
    if (symbol.empty())
        return nullptr;
    if (lib)
        if (auto *p = lib->find(symbol))
            return p;
    return dlsym(RTLD_DEFAULT, symbol.c_str());
}

/** C++ objects given by value have to be copied by C++ */
static bool needs_copies(cpp_function const &fn)
{
    return std::any_of(fn.sig->params.begin(),
                       fn.sig->params.end(),
                       [](auto const &p)
                       {
                           return p->is_struct() && !p->is_std_string &&
                                  (p->by_address || !p->complete);
                       });
}

/** compiles a call of a function that the library doesn't have */
static void find_glue(cpp_function &fn, std::string &error)
{
    if (fn.owner && fn.owner->cls)
        fn.glue = method_glue(*fn.owner, fn, error);
    else if (fn.unit)
        fn.glue = function_glue(*fn.unit, fn.unit_index, error);
}

void *resolve(cpp_function &fn, std::shared_ptr<library> const &lib, bool as_base)
{
    if (fn.glue)
        return nullptr;
    std::string error;
    if (needs_copies(fn))
        find_glue(fn, error);
    if (fn.glue)
        return nullptr;
    if (!fn.is_local)
    {
        if (as_base && !fn.base_symbol.empty())
            if (auto *p = find_symbol(lib, fn.base_symbol))
                return p;
        if (!fn.address)
            fn.address = find_symbol(lib, fn.symbol);
        if (!fn.address)
            fn.address = find_symbol(lib, fn.base_symbol);
        if (fn.address)
            return fn.address;
    }
    find_glue(fn, error);
    if (!fn.glue && !error.empty())
        panic("{} only exists in the header, and it can't be compiled:\n      {}",
              fn.owner ? fn.owner->name + "::" + fn.source : fn.source,
              error);
    return nullptr;
}

void (*find_destructor(ctype_ref const &type, std::shared_ptr<library> const &lib))(void *)
{
    if (!type->cls || !type->by_address || type->cls->destroy)
        return type->cls ? type->cls->destroy : nullptr;
    for (auto &m : type->cls->methods)
        if (m.type == fn_kind::destructor && !m.address)
        {
            /** without virtual bases both are the same, but in abstract classes the first one may
             *  only have a trap */
            if (type->cls->vbases.empty())
                m.address = find_symbol(lib, m.base_symbol);
            if (!m.address)
                m.address = find_symbol(lib, m.symbol);
        }
    for (auto const &m : type->cls->methods)
        if (m.type == fn_kind::destructor && m.address)
            return type->cls->destroy = reinterpret_cast<void (*)(void *)>(m.address);
    return destructor_glue(*type);
}

static cpp_function &choose_overload(std::vector<cpp_function *> const &options, args_t const &args)
{
    cpp_function *best = nullptr;
    int best_score = -1;
    for (auto *fn : options)
    {
        auto const &params = fn->sig->params;
        if (fn->is_deleted || (args.size() > params.size() && !fn->sig->variadic))
            continue;
        int score = args.size() == params.size() ? 1 : 0;
        bool possible = true;
        for (std::size_t i = 0; i < params.size() && possible; ++i)
        {
            if (i < args.size())
            {
                int const s = conversion_score(args[i], *params[i]);
                possible = s > 0;
                score += s * 2;
            }
            else
                possible = i < fn->defaults.size() && fn->defaults[i].has_value();
        }
        if (possible && score > best_score)
        {
            best = fn;
            best_score = score;
        }
    }
    if (best)
        return *best;
    if (options.size() == 1)
        return *options[0]; // the error about the arguments will be better

    std::string list;
    for (auto const *fn : options)
        list += "\n      " + function_type(*fn->sig)->declare(fn->name);
    panic("no overload of {} accepts these arguments:{}", options[0]->name, list);
}

object_ref make_overloaded_function(std::vector<cpp_function> fns, std::shared_ptr<library> lib)
{
    function f;
    f.name = fns.front().name;
    f.is_static = true;
    f.native = [fns = std::move(fns), lib](
                   interpreter &in, object_ref const &, args_t const &args) mutable
    {
        std::vector<cpp_function *> options;
        for (auto &fn : fns)
            options.push_back(&fn);
        auto &fn = choose_overload(options, args);
        auto *address = resolve(fn, lib);
        if (!address && !fn.glue)
            panic("no symbol {} in library {}", fn.symbol, lib ? lib->name : "");
        return call_c(in, fn, address, {}, args);
    };
    return obj::make_object<obj::function_object>(std::move(f));
}

/** calls the destructor when the object dies */
static void set_destructor(obj::struct_object &self,
                           ctype_ref const &layout,
                           std::shared_ptr<library> const &lib)
{
    auto const offset = *base_offset(*self.layout, *layout);
    if (auto destroy = find_destructor(layout, lib))
        self.destructor = [destroy, offset](void *data)
        {
            destroy(static_cast<std::byte *>(data) + offset);
        };
}

static object_ref construct(interpreter &in,
                            obj::struct_object &self,
                            ctype_ref const &layout,
                            cpp_function &ctor,
                            std::shared_ptr<library> const &lib,
                            args_t const &args)
{
    bool const subclass = self.layout != layout || self.type() != layout->script_type;
    /** the version for subclasses expects that somebody else creates the virtual bases */
    auto *address = resolve(ctor, lib, subclass && layout->cls->vbases.empty());
    if (!address && !ctor.glue)
        panic("the library doesn't export the constructor of {} ({})", layout->name, ctor.symbol);
    call_c(in, ctor, address, {upcast(self, *layout)}, args);
    set_destructor(self, layout, lib);
    if (subclass)
        install_vtable(in, self);
    return obj::null();
}

/** classes with virtual methods, but without a constructor written by the user */
static object_ref construct_default(interpreter &in,
                                    obj::struct_object &self,
                                    ctype_ref const &layout,
                                    std::shared_ptr<library> const &lib)
{
    cpp_function ctor;
    ctor.type = fn_kind::constructor;
    ctor.name = "initialize";
    ctor.owner = layout.get();
    ctor.sig = std::make_shared<signature>(signature{builtin("void"), {}});
    auto path = layout->cls->path;
    path.push_back(path.back());
    ctor.symbol = mangle_function(path, ctor, "C1");
    ctor.base_symbol = mangle_function(path, ctor, "C2");
    if (find_symbol(lib, ctor.symbol) || find_symbol(lib, ctor.base_symbol))
        return construct(in, self, layout, ctor, lib, {});
    std::string error;
    ctor.glue = default_constructor_glue(*layout, error);
    if (ctor.glue)
        return construct(in, self, layout, ctor, lib, {});
    if (!error.empty())
        panic("can't create a {}:\n      {}", layout->name, error);

    bool simple = layout->cls->vbases.empty();
    for (auto const &b : layout->cls->bases)
        if (b.type.get() != layout->cls->primary)
            simple = simple && !(b.type->cls && b.type->cls->has_vptr);
    auto *table = static_cast<void **>(find_symbol(lib, mangle_vtable(layout->cls->path)));
    if (!simple || !table)
        panic("can't create a {}: the library doesn't export its constructor", layout->name);
    void *first_method = table + 2;
    std::memcpy(upcast(self, *layout), &first_method, sizeof first_method);
    set_destructor(self, layout, lib);
    if (self.type() != layout->script_type)
        install_vtable(in, self);
    return obj::null();
}

static object_ref call_cpp(interpreter &in,
                           object_ref const &self,
                           std::vector<cpp_function *> const &options,
                           ctype_ref const &layout,
                           std::shared_ptr<library> const &lib,
                           args_t const &args)
{
    bool const super = std::exchange(in.calling_super, false);
    auto &fn = choose_overload(options, args);

    if (fn.type == fn_kind::function)
    {
        auto *address = resolve(fn, lib);
        if (!address && !fn.glue)
            panic("the library doesn't export {}::{} ({})", layout->name, fn.name, fn.symbol);
        return call_c(in, fn, address, {}, args);
    }

    auto *s = as<obj::struct_object>(self);
    if (!s || !s->layout)
        panic("{} needs an instance of {}", fn.name, layout->name);
    if (fn.type == fn_kind::constructor)
        return construct(in, *s, layout, fn, lib, args);

    void *this_ptr = upcast(*s, *fn.owner);
    void *address = nullptr;
    /** the glue calls exactly this version, and the object may have other */
    if (fn.is_virtual && !super && !needs_copies(fn))
    {
        void **table;
        std::memcpy(&table, this_ptr, sizeof table);
        if (!table)
            panic("{} wasn't constructed: call super.initialize(...) first", layout->name);
        address = table[fn.slot];
    }
    else
        address = resolve(fn, lib);
    if (!address && !fn.glue)
        panic("the library doesn't export {}::{} ({}). Is it pure virtual?",
              layout->name,
              fn.name,
              fn.symbol);
    return call_c(in, fn, address, {this_ptr}, args);
}

void bind_class(obj::type_object *type, ctype_ref const &layout, std::shared_ptr<library> lib)
{
    auto cls = layout->cls;
    type->layout = layout;
    type->is_extern = true;
    layout->script_type = type;
    for (std::size_t i = 0; i < cls->bases.size(); ++i)
    {
        auto *base = type_for(cls->bases[i].type);
        if (i == 0)
            type->base = base;
        else
            type->extra_bases.push_back(base);
    }

    std::vector<std::pair<std::string, std::vector<cpp_function *>>> groups;
    for (auto &m : cls->methods)
    {
        if (m.type == fn_kind::destructor)
            continue;
        auto it = std::find_if(groups.begin(),
                               groups.end(),
                               [&](auto const &g)
                               {
                                   return g.first == m.name;
                               });
        if (it == groups.end())
            groups.push_back({m.name, {&m}});
        else
            it->second.push_back(&m);
    }

    /** templates, and what our parser couldn't understand */
    for (auto const &name : cls->dynamic_methods)
    {
        std::erase_if(groups,
                      [&](auto const &g)
                      {
                          return g.first == name;
                      });
        bool const constructor = name == "initialize";
        auto call = [layout, name, constructor, lib](
                        interpreter &in, object_ref const &self, args_t const &args)
        {
            auto const list = argument_list(args.size());
            auto *s = as<obj::struct_object>(self);
            if (!s)
                return call_dynamic(in,
                                    *layout->cls->unit,
                                    layout->name + "::" + name + "(" + list + ")",
                                    "",
                                    nullptr,
                                    nullptr,
                                    args);
            auto *address = upcast(*s, *layout);
            if (!constructor)
                return call_dynamic(in,
                                    *layout->cls->unit,
                                    "$S." + name + "(" + list + ")",
                                    layout->name + " &",
                                    address,
                                    self,
                                    args);
            call_dynamic(in,
                         *layout->cls->unit,
                         "(void)::new ((void *)$S) " + layout->name + "(" + list + ")",
                         "void *",
                         address,
                         self,
                         args);
            set_destructor(*s, layout, lib);
            if (s->type() != layout->script_type)
                install_vtable(in, *s);
            return obj::null();
        };
        type->define_method(name, call);
    }

    if (!cls->dynamic_methods.empty())
        type->dynamic_method = [layout](symbol name, bool is_static) -> object_ref
        {
            auto const &text = name.str();
            auto const &known = layout->cls->dynamic_methods;
            auto const open = text.find('<');
            if (open == 0 || open == std::string::npos ||
                std::find(known.begin(), known.end(), text.substr(0, open)) == known.end())
                return nullptr;
            return template_method(layout, text, is_static);
        };

    for (auto &[name, options] : groups)
    {
        bool const is_static = std::all_of(options.begin(),
                                           options.end(),
                                           [](auto *m)
                                           {
                                               return m->type == fn_kind::function;
                                           });
        type->define_method(
            name,
            [options, layout, cls, lib](
                interpreter &in, object_ref const &self, args_t const &args)
            {
                return call_cpp(in, self, options, layout, lib, args);
            },
            is_static);
    }

    bool const needs_constructor =
        cls->has_vptr || (cls->unit && (layout->by_address || cls->has_default_values));
    if (needs_constructor && !type->methods.find("initialize"))
        type->define_method(
            "initialize",
            [layout, lib](interpreter &in, object_ref const &self, args_t const &args)
            {
                auto &s = static_cast<obj::struct_object &>(*self);
                construct_default(in, s, layout, lib);
                if (args.empty())
                    return obj::null();
                /** like `point{1, 2}` */
                auto const fields = s.list_properties();
                if (args.size() != fields.size() || layout->cls->has_vptr)
                    check_args("initialize", args, 0, layout->cls->has_vptr ? 0 : fields.size());
                for (std::size_t i = 0; i < args.size(); ++i)
                    s.set_property(fields[i], args[i]);
                return obj::null();
            });
}

/** ---- virtual methods written in the language ---- */

struct patched_vtables
{
    struct table
    {
        std::size_t offset; // where the vtable pointer is
        std::size_t header; // the words before the methods
        std::vector<void *> words;
    };
    std::vector<table> tables;
    std::vector<std::unique_ptr<closure>> closures;
};

static object_ref find_instance(interpreter &in, void *this_ptr, std::size_t offset)
{
    auto it = in.by_address.find(static_cast<std::byte *>(this_ptr) - offset);
    return it == in.by_address.end() ? nullptr : it->second.lock();
}

static object_ref find_override(obj::type_object *type, obj::type_object *native, symbol name)
{
    for (auto *t = type; t != native; t = t->base)
        if (auto *m = t->methods.find(name))
            return *m;
    return nullptr;
}

static void patch_table(interpreter &in,
                        obj::type_object *type,
                        obj::type_object *native,
                        ctype const &layout,
                        std::size_t offset,
                        bool is_virtual,
                        obj::struct_object const &self,
                        patched_vtables &out)
{
    /** the same pointer may be shared by many bases */
    for (auto const &t : out.tables)
        if (t.offset == offset)
            return;
    auto const header = vtable_prefix_size(layout, is_virtual);
    void **original;
    std::memcpy(&original, self.data + offset, sizeof original);
    auto const count = static_cast<std::size_t>(layout.cls->slots);
    patched_vtables::table table{
        offset, header, std::vector<void *>(original - header, original + count)};

    for (auto const *c = &layout; c;)
    {
        for (auto const &m : c->cls->methods)
        {
            if (!m.is_virtual)
                continue;
            auto const slot = static_cast<std::size_t>(m.slot) + header;

            if (m.type == fn_kind::destructor)
            {
                /** `delete object` in C++: run the destructor, but the memory is ours */
                auto sig = std::make_shared<signature>(
                    signature{builtin("void"), {builtin("pointer")}});
                out.closures.push_back(std::make_unique<closure>(
                    sig,
                    [&in, offset](void *const *args, void *)
                    {
                        interpreter::lock locked{in};
                        auto o = find_instance(in, *static_cast<void **>(args[0]), offset);
                        if (auto *s = as<obj::struct_object>(o); s && s->destructor)
                            std::exchange(s->destructor, nullptr)(s->data);
                    }));
                table.words[slot + 1] = out.closures.back()->code();
                continue;
            }

            auto override = find_override(type, native, m.name);
            if (!override)
                continue;
            auto sig = std::make_shared<signature>(*m.sig);
            sig->params.insert(sig->params.begin(), builtin("pointer"));
            out.closures.push_back(std::make_unique<closure>(
                sig,
                [&in, sig, override, offset](void *const *args, void *ret)
                {
                    interpreter::lock locked{in};
                    if (auto self = find_instance(in, *static_cast<void **>(args[0]), offset))
                        run_callback(in, override, self, *sig, args, 1, ret);
                }));
            table.words[slot] = out.closures.back()->code();
        }
        c = c->cls->primary;
    }
    out.tables.push_back(std::move(table));
}

static void patch_all(interpreter &in,
                      obj::type_object *type,
                      obj::type_object *native,
                      ctype const &layout,
                      std::size_t offset,
                      bool is_virtual,
                      obj::struct_object const &self,
                      patched_vtables &out)
{
    if (!layout.cls || !layout.cls->has_vptr)
        return;
    patch_table(in, type, native, layout, offset, is_virtual, self, out);
    for (auto const &b : layout.cls->bases)
        if (!b.is_virtual)
            patch_all(in, type, native, *b.type, offset + b.offset, false, self, out);
}

void install_vtable(interpreter &in, obj::struct_object &self)
{
    auto *type = self.type();
    auto *native = type;
    while (native && !(native->layout && native->layout->script_type == native &&
                       native->layout->cls && native->layout->cls->is_class))
        native = native->base;
    if (!native || native == type)
        return;
    in.by_address[self.data] = self.self_ref();
    if (!native->layout->cls->has_vptr)
        return;

    auto tables = std::static_pointer_cast<patched_vtables>(type->native_data);
    if (!tables)
    {
        tables = std::make_shared<patched_vtables>();
        patch_all(in, type, native, *native->layout, 0, false, self, *tables);
        for (auto const &b : native->layout->cls->vbases)
            patch_all(in, type, native, *b.type, b.offset, true, self, *tables);
        type->native_data = tables;
    }
    for (auto const &t : tables->tables)
    {
        auto *methods = t.words.data() + t.header;
        std::memcpy(self.data + t.offset, &methods, sizeof methods);
    }
}

} // namespace kpp::ffi
