/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include "kpp/ffi/cpp.hpp"
#include "kpp/object.hpp"

#include <array>
#include <charconv>
#include <climits>
#include <cmath>
#include <cstring>
#include <format>

#include "kpp/ffi/marshal.hpp"
#include "kpp/interpreter.hpp"

namespace kpp
{

std::string object::repr() const
{
    return "<" + m_type->name + ">";
}

object_ref object::get_property(symbol name)
{
    if (slots)
        if (auto *v = slots->find(name))
            return *v;
    return nullptr;
}

bool object::set_property(symbol name, object_ref value)
{
    if (!slots)
        return false;
    auto *v = slots->find(name);
    if (!v)
        return false;
    *v = std::move(value);
    return true;
}

std::vector<std::string> object::list_properties() const
{
    std::vector<std::string> out;
    if (slots)
        for (auto const &[name, _] : *slots)
            out.push_back(name.str());
    return out;
}

void object::define_slot(symbol name, object_ref value)
{
    if (!slots)
        slots = std::make_unique<symbol_map<object_ref>>();
    slots->set(name, std::move(value));
}

/**** references ****/

void object_base::destroy()
{
    /** it can't be found anymore, even by its own destructor */
    if (auto *state = std::exchange(m_weak, nullptr))
    {
        __atomic_store_n(&state->object, nullptr, __ATOMIC_RELEASE);
        weak_ref::drop(state);
    }
    /** a temporary reference made by the destructor can't destroy it again */
    m_refs = 1u << 30;
    delete this;
}

weak_ref::weak_ref(object_ref const &o)
{
    auto *base = static_cast<object_base *>(o.get());
    if (!base)
        return;
    if (!base->m_weak)
        base->m_weak = new object_base::weak_state{base, 1};
    m_state = base->m_weak;
    __atomic_add_fetch(&m_state->refs, 1, __ATOMIC_RELAXED);
}

object_ref weak_ref::lock() const
{
    auto *o = m_state ? __atomic_load_n(&m_state->object, __ATOMIC_ACQUIRE) : nullptr;
    return object_ref{static_cast<object *>(o)};
}

/**** values ****/

obj::type_object *object_ref::type() const
{
    auto const &t = obj::types();
    switch (m_kind)
    {
    case object_kind::null:
        return t.null;
    case object_kind::boolean:
        return t.boolean;
    case object_kind::int_:
        return t.int_;
    case object_kind::long_:
        return t.long_;
    case object_kind::double_:
        return t.double_;
    default:
        return get()->type();
    }
}

std::string object_ref::to_str() const
{
    return is_object() ? get()->to_str() : repr();
}

std::string object_ref::repr() const
{
    switch (m_kind)
    {
    case object_kind::null:
        return "null";
    case object_kind::boolean:
        return as_bool() ? "true" : "false";
    case object_kind::int_:
        return std::to_string(as_int());
    case object_kind::long_:
        return std::to_string(as_long());
    case object_kind::double_:
        return obj::format_real(as_double());
    default:
        return get()->repr();
    }
}

object_ref object_ref::get_property(symbol name) const
{
    return is_object() ? get()->get_property(name) : nullptr;
}

bool object_ref::set_property(symbol name, object_ref value) const
{
    return is_object() && get()->set_property(name, std::move(value));
}

std::vector<std::string> object_ref::list_properties() const
{
    return is_object() ? get()->list_properties() : std::vector<std::string>{};
}

namespace obj
{

type_object *make_type(std::string name, type_object *base)
{
    /** never freed, but something has to know where they are */
    static auto *all = new std::vector<ref<type_object>>;
    all->push_back(make_object<type_object>(std::move(name), base));
    return all->back().get();
}

static type_object *g_type_type = nullptr;

builtin_types &types()
{
    static builtin_types *t = []
    {
        auto *t = new builtin_types{};
        auto make = [&](char const *name, type_object *base)
        {
            return t->by_name[name] = make_type(name, base);
        };
        t->object = make("object", nullptr);
        t->type = g_type_type = make("type", t->object);
        t->object->set_type(t->type);
        t->type->set_type(t->type);
        t->null = make("null", t->object);
        t->boolean = make("bool", t->object);
        t->int_ = make("int", t->object);
        t->long_ = make("long", t->object);
        t->double_ = make("double", t->object);
        t->string = make("string", t->object);
        t->array = make("array", t->object);
        t->map = make("map", t->object);
        t->block = make("block", t->object);
        t->function = make("function", t->object);
        t->method = make("method", t->function);
        t->module = make("module", t->object);
        t->pointer = make("pointer", t->object);
        t->reference = make("reference", t->object);
        t->error = make("error", t->object);
        return t;
    }();
    return *t;
}

type_object::type_object(std::string name_, type_object *base_)
    : object{object_kind_value, g_type_type},
      name{std::move(name_)},
      base{base_}
{
}

object_ref type_object::find_method(symbol name, bool is_static)
{
    for (auto *t = this; t; t = t->base)
    {
        if (auto *m = t->methods.find(name))
            return *m;
        if (t->dynamic_method)
            if (auto m = t->dynamic_method(name, is_static))
                return m;
        for (auto *b : t->extra_bases)
            if (auto m = b->find_method(name, is_static); m && b != t->base)
                /** the common ones, from `object`, come last */
                if (!types().object->methods.find(name))
                    return m;
    }
    return nullptr;
}

object_ref *type_object::find_static(symbol name)
{
    for (auto *t = this; t; t = t->base)
    {
        if (auto *v = t->static_properties.find(name))
            return v;
        for (auto *b : t->extra_bases)
            if (auto *v = b->find_static(name))
                return v;
    }
    return nullptr;
}

bool type_object::is_a(type_object const *other) const
{
    for (auto *t = this; t; t = t->base)
    {
        if (t == other)
            return true;
        for (auto *b : t->extra_bases)
            if (b->is_a(other))
                return true;
    }
    return false;
}

object_ref type_object::get_property(symbol name)
{
    if (auto *v = find_static(name))
        return *v;
    return nullptr;
}

bool type_object::set_property(symbol name, object_ref value)
{
    auto *v = find_static(name);
    if (!v)
        return false;
    *v = std::move(value);
    return true;
}

void type_object::define_method(std::string const &name, native_fn fn, bool is_static)
{
    methods.set(name, native_function(name, std::move(fn), is_static));
}

std::string format_real(double value)
{
    if (std::isnan(value))
        return "nan";
    if (std::isinf(value))
        return value < 0 ? "-inf" : "inf";
    std::array<char, 64> buf;
    auto r = std::to_chars(buf.data(), buf.data() + buf.size(), value);
    std::string s{buf.data(), r.ptr};
    /** so it doesn't look like an int */
    if (s.find_first_of(".e") == std::string::npos)
        s += ".0";
    return s;
}

std::string string_object::repr() const
{
    std::string out = "\"";
    for (char c : value)
        switch (c)
        {
        case '\n':
            out += "\\n";
            break;
        case '\t':
            out += "\\t";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\0':
            out += "\\0";
            break;
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        default:
            out += c;
        }
    return out + "\"";
}

std::string map_object::encode(object_ref const &key)
{
    if (auto *s = as<string_object>(key))
        return "s" + s->value;
    if (key->kind() == object_kind::boolean || key->kind() == object_kind::null)
        return "c" + key->repr();
    if (key->is(object_kind::double_))
        if (auto const d = key->as_double(); d != std::floor(d) || std::abs(d) > 9e15)
            return "d" + key->repr();
    long long v;
    if (to_integer(key, v))
        return "i" + std::to_string(v);
    if (auto *p = as<pointer_object>(key))
        return "p" + std::to_string(reinterpret_cast<std::uintptr_t>(p->address));
    return "o" + std::to_string(reinterpret_cast<std::uintptr_t>(key.get()));
}

object_ref *map_object::find(object_ref const &key)
{
    auto it = m_index.find(encode(key));
    return it == m_index.end() ? nullptr : &m_entries[it->second].second;
}

void map_object::set(object_ref const &key, object_ref value)
{
    auto [it, inserted] = m_index.try_emplace(encode(key), m_entries.size());
    if (inserted)
        m_entries.emplace_back(key, std::move(value));
    else
        m_entries[it->second].second = std::move(value);
}

bool map_object::remove(object_ref const &key)
{
    auto it = m_index.find(encode(key));
    if (it == m_index.end())
        return false;
    auto const at = it->second;
    m_index.erase(it);
    auto removed = std::move(m_entries[at]);
    m_entries.erase(m_entries.begin() + static_cast<std::ptrdiff_t>(at));
    for (auto &[_, i] : m_index)
        if (i > at)
            i--;
    return true;
}

void map_object::clear()
{
    m_index.clear();
    auto old = std::exchange(m_entries, {});
}

object_ref module_object::get_property(symbol name)
{
    auto *v = globals->values.find(name);
    return v ? *v : nullptr;
}

std::vector<std::string> module_object::list_properties() const
{
    std::vector<std::string> out;
    for (auto const &[name, _] : globals->values)
        out.push_back(name.str());
    return out;
}

/**** structs ****/

struct_object::struct_object(type_object *type)
    : object{object_kind_value, type},
      layout{type->layout}
{
    if (layout)
    {
        m_storage.resize(layout->size / sizeof(ffi::memory_block) + 1);
        data = reinterpret_cast<std::byte *>(m_storage.data());
    }
}

struct_object::struct_object(type_object *type,
                             ffi::ctype_ref layout_,
                             void *address,
                             object_ref owner_)
    : object{object_kind_value, type},
      layout{std::move(layout_)},
      data{static_cast<std::byte *>(address)},
      owner{std::move(owner_)}
{
}

struct_object::~struct_object()
{
    if (destructor)
        destructor(data);
}

std::string struct_object::repr() const
{
    return "<struct " + type()->name + ">";
}

object_ref struct_object::get_property(symbol name)
{
    if (slots)
        if (auto *v = slots->find(name))
            return *v;
    if (layout)
        if (auto f = layout->find_field(name.str(), data))
            return ffi::read_field(data, *f, self_ref());
    if (layout && ffi::dynamic_part(layout))
        return ffi::dynamic_field(*this, name.str());
    return nullptr;
}

bool struct_object::set_property(symbol name, object_ref value)
{
    if (slots)
        if (auto *v = slots->find(name))
        {
            *v = std::move(value);
            return true;
        }
    if (layout)
        if (auto f = layout->find_field(name.str(), data))
        {
            keep_alive[name.str()] = ffi::write_field(data, *f, value);
            return true;
        }
    if (layout && ffi::dynamic_part(layout) &&
        ffi::set_dynamic_field(*this, name.str(), value))
        return true;
    /** new fields can be added at any time, unless it's just C memory */
    if (type()->is_extern)
        return false;
    define_slot(name, std::move(value));
    return true;
}

static void list_fields(ffi::ctype const &type, std::vector<std::string> &out)
{
    for (auto const &f : type.fields)
        if (f.name.empty() && f.type->is_struct())
            list_fields(*f.type, out);
        else if (!f.name.starts_with('<'))
            out.push_back(f.name);
}

std::vector<std::string> struct_object::list_properties() const
{
    std::vector<std::string> out;
    if (layout)
    {
        list_fields(*layout, out);
        if (layout->cls)
            for (auto const &b : layout->cls->vbases)
                list_fields(*b.type, out);
    }
    for (auto &name : object::list_properties())
        out.push_back(std::move(name));
    return out;
}

std::string pointer_object::repr() const
{
    return std::format("<{} 0x{:x}>",
                       ffi::pointer_to(elem)->declare(),
                       reinterpret_cast<std::uintptr_t>(address));
}

object_ref pointer_object::get_property(symbol name)
{
    static symbol const addr{"addr"}, target{"target"}, value{"value"};

    /** p.x is (*p).x, like -> in C */
    if (address && elem->is_struct() && elem->complete)
        if (auto view = ffi::from_c(address, elem, self_ref()))
            if (auto v = view->get_property(name))
                return v;
    if (name == addr)
        return long_integer(static_cast<long>(reinterpret_cast<std::intptr_t>(address)));
    if (name == target)
        return owner ? owner : null();
    if (name == value)
    {
        if (!address)
            panic("null pointer dereference");
        return ffi::from_c(address, elem, self_ref());
    }
    return object::get_property(name);
}

bool pointer_object::set_property(symbol name, object_ref v)
{
    static symbol const value{"value"};
    if (elem->is_struct() && elem->complete)
    {
        if (!address)
            panic("null pointer dereference");
        if (auto f = elem->find_field(name.str(), address))
        {
            auto *base = static_cast<std::byte *>(address);
            keep_alive[f->offset] = ffi::write_field(base, *f, v);
            return true;
        }
    }
    if (name == value)
    {
        if (!address)
            panic("null pointer dereference");
        keep_alive[0] = ffi::store(address, *elem, v);
        return true;
    }
    return object::set_property(name, std::move(v));
}

object_ref reference_object::get_property(symbol name)
{
    static symbol const value{"value"};
    return name == value ? get() : object::get_property(name);
}

bool reference_object::set_property(symbol name, object_ref v)
{
    static symbol const value{"value"};
    if (name != value)
        return false;
    set(std::move(v));
    return true;
}

object_ref error_object::get_property(symbol name)
{
    static symbol const message_{"message"}, trace_{"trace"};
    if (name == message_)
        return string(message);
    if (name == trace_)
    {
        args_t lines;
        for (auto const &l : trace)
            lines.push_back(string(l));
        return array(std::move(lines));
    }
    return object::get_property(name);
}

bool error_object::set_property(symbol name, object_ref value)
{
    static symbol const message_{"message"};
    if (name == message_)
    {
        message = value->to_str();
        return true;
    }
    return object::set_property(name, std::move(value));
}

/**** helpers ****/

object_ref box(object_ref const &o)
{
    return o.is_object() ? o : make_object<boxed_object>(o);
}

object_ref unbox(object *o)
{
    if (!o)
        return null();
    if (auto *b = as<boxed_object>(o))
        return b->value;
    return object_ref{o};
}

object_ref string(std::string v)
{
    return make_object<string_object>(std::move(v));
}

object_ref array(args_t v)
{
    return make_object<array_object>(std::move(v));
}

object_ref native_function(std::string name, native_fn fn, bool is_static)
{
    kpp::function f;
    f.name = std::move(name);
    f.native = std::move(fn);
    f.is_static = is_static;
    return make_object<function_object>(std::move(f));
}

bool is_true(object_ref const &o)
{
    switch (o->kind())
    {
    case object_kind::null:
        return false;
    case object_kind::boolean:
        return o->as_bool();
    case object_kind::int_:
        return o->as_int() != 0;
    case object_kind::long_:
        return o->as_long() != 0;
    case object_kind::double_:
        return o->as_double() != 0;
    case object_kind::pointer:
        return static_cast<pointer_object &>(*o).address != nullptr;
    default:
        return true;
    }
}

bool to_integer(object_ref const &o, long long &out)
{
    switch (o->kind())
    {
    case object_kind::int_:
        out = o->as_int();
        return true;
    case object_kind::long_:
        out = o->as_long();
        return true;
    case object_kind::boolean:
        out = o->as_bool();
        return true;
    case object_kind::double_:
    {
        double const d = o->as_double();
        if (!(d >= -9.3e18 && d <= 9.3e18))
            return false;
        out = d >= 9.223372036854775807e18 ? LLONG_MAX : static_cast<long long>(d);
        return true;
    }
    default:
        return false;
    }
}

bool to_real(object_ref const &o, double &out)
{
    if (o->is(object_kind::double_))
    {
        out = o->as_double();
        return true;
    }
    long long v;
    if (!to_integer(o, v))
        return false;
    out = static_cast<double>(v);
    return true;
}

} // namespace obj
} // namespace kpp
