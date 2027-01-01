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
    auto off = self.layout ? base_offset(*self.layout, base) : std::nullopt;
    if (!off)
        panic("{} isn't a {}", self.type()->name, base.name);
    return self.data + *off;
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

static void *resolve(cpp_function &fn, std::shared_ptr<library> const &lib, bool as_base = false)
{
    if (as_base && !fn.base_symbol.empty())
        if (auto *p = find_symbol(lib, fn.base_symbol))
            return p;
    if (!fn.address)
        fn.address = find_symbol(lib, fn.symbol);
    if (!fn.address)
        fn.address = find_symbol(lib, fn.base_symbol);
    return fn.address;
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
        if (!resolve(fn, lib))
            panic("no symbol {} in library {}", fn.symbol, lib ? lib->name : "");
        return call_c(in, fn, fn.address, {}, args);
    };
    return obj::make_object<obj::function_object>(std::move(f));
}

/** calls the destructor when the object dies */
static void set_destructor(obj::struct_object &self,
                           ctype_ref const &layout,
                           std::shared_ptr<library> const &lib)
{
    auto const offset = *base_offset(*self.layout, *layout);
    for (auto &m : layout->cls->methods)
        if (m.type == fn_kind::destructor)
            if (auto *address = resolve(m, lib))
            {
                self.destructor = [address, offset](void *data)
                {
                    reinterpret_cast<void (*)(void *)>(address)(static_cast<std::byte *>(data) +
                                                                offset);
                };
                return;
            }
}

static object_ref construct(interpreter &in,
                            obj::struct_object &self,
                            ctype_ref const &layout,
                            cpp_function &ctor,
                            std::shared_ptr<library> const &lib,
                            args_t const &args)
{
    bool const subclass = self.layout != layout || self.type() != layout->script_type;
    auto *address = resolve(ctor, lib, subclass);
    if (!address)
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
    if (resolve(ctor, lib))
        return construct(in, self, layout, ctor, lib, {});

    bool simple = true;
    for (std::size_t i = 0; i < layout->cls->bases.size(); ++i)
        if (static_cast<int>(i) != layout->cls->primary)
            simple = simple && !(layout->cls->bases[i].type->cls &&
                                 layout->cls->bases[i].type->cls->has_vptr);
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
        if (!resolve(fn, lib))
            panic("the library doesn't export {}::{} ({})", layout->name, fn.name, fn.symbol);
        return call_c(in, fn, fn.address, {}, args);
    }

    auto *s = as<obj::struct_object>(self);
    if (!s || !s->layout)
        panic("{} needs an instance of {}", fn.name, layout->name);
    if (fn.type == fn_kind::constructor)
        return construct(in, *s, layout, fn, lib, args);

    void *this_ptr = upcast(*s, *fn.owner);
    void *address = nullptr;
    if (fn.is_virtual && !super)
    {
        void **table;
        std::memcpy(&table, this_ptr, sizeof table);
        if (!table)
            panic("{} wasn't constructed: call super.initialize(...) first", layout->name);
        address = table[fn.slot];
    }
    else
        address = resolve(fn, lib);
    if (!address)
        panic("the library doesn't export {}::{} ({}). Is it inline, or pure virtual?",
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

    if (cls->has_vptr && !type->methods.find("initialize"))
        type->define_method("initialize",
                            [layout, lib](interpreter &in, object_ref const &self, args_t const &args)
                            {
                                check_args("initialize", args, 0, 0);
                                return construct_default(
                                    in, static_cast<obj::struct_object &>(*self), layout, lib);
                            });
}

/** ---- virtual methods written in the language ---- */

struct patched_vtables
{
    struct table
    {
        std::size_t offset; // where the vtable pointer is
        std::vector<void *> words;
    };
    std::vector<table> tables;
    std::vector<std::unique_ptr<closure>> closures;
};

/** before the methods: offset to the top of the object, and type information */
constexpr std::size_t vtable_header = 2;

static std::shared_ptr<object> find_instance(interpreter &in, void *this_ptr, std::size_t offset)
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
                        obj::struct_object const &self,
                        patched_vtables &out)
{
    void **original;
    std::memcpy(&original, self.data + offset, sizeof original);
    auto const count = static_cast<std::size_t>(layout.cls->slots);
    patched_vtables::table table{
        offset, std::vector<void *>(original - vtable_header, original + count)};

    for (auto const *c = &layout; c;)
    {
        for (auto const &m : c->cls->methods)
        {
            if (!m.is_virtual)
                continue;
            auto const slot = static_cast<std::size_t>(m.slot) + vtable_header;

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
        c = c->cls->primary < 0
                ? nullptr
                : c->cls->bases[static_cast<std::size_t>(c->cls->primary)].type.get();
    }
    out.tables.push_back(std::move(table));
}

static void patch_all(interpreter &in,
                      obj::type_object *type,
                      obj::type_object *native,
                      ctype const &layout,
                      std::size_t offset,
                      bool own_table,
                      obj::struct_object const &self,
                      patched_vtables &out)
{
    if (!layout.cls || !layout.cls->has_vptr)
        return;
    if (own_table)
        patch_table(in, type, native, layout, offset, self, out);
    for (std::size_t i = 0; i < layout.cls->bases.size(); ++i)
    {
        auto const &b = layout.cls->bases[i];
        patch_all(in,
                  type,
                  native,
                  *b.type,
                  offset + b.offset,
                  static_cast<int>(i) != layout.cls->primary,
                  self,
                  out);
    }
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
    in.by_address[self.data] = self.weak_from_this();
    if (!native->layout->cls->has_vptr)
        return;

    auto tables = std::static_pointer_cast<patched_vtables>(type->native_data);
    if (!tables)
    {
        tables = std::make_shared<patched_vtables>();
        patch_all(in, type, native, *native->layout, 0, true, self, *tables);
        type->native_data = tables;
    }
    for (auto const &t : tables->tables)
    {
        auto *methods = t.words.data() + vtable_header;
        std::memcpy(self.data + t.offset, &methods, sizeof methods);
    }
}

} // namespace kpp::ffi
