/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
/*
 * Memory layout and virtual tables of C++ classes, as described by the Itanium C++ ABI.
 *
 * A virtual base exists only once in the object, so its place depends on the most derived class:
 * the virtual table says where it is. A virtual base which only has a virtual table pointer can
 * share it with one of its children (it's the "primary" base).
 */
#include <algorithm>
#include <cstring>
#include <deque>
#include <map>
#include <set>

#include "kpp/ffi/cpp.hpp"

namespace kpp::ffi
{

using base_class = cpp_class::base_class;

static cpp_class const *class_of(ctype const &t)
{
    return t.cls && t.cls->is_class ? t.cls.get() : nullptr;
}

static bool has_virtual_bases(ctype const &t)
{
    auto *c = class_of(t);
    return c && !c->vbases.empty();
}

static bool is_empty(ctype const &t)
{
    return t.fields.empty() && !has_virtual_bases(t);
}

/** ---- looking for bases and fields ---- */

/** where the virtual base is in this object, which may be of a class that we've never seen */
static std::size_t virtual_offset(cpp_class::virtual_base const &b, std::byte const *object)
{
    if (!object)
        return b.offset;
    std::byte const *table = nullptr;
    std::memcpy(&table, object, sizeof table);
    if (!table)
        return b.offset; // not constructed yet
    std::ptrdiff_t offset = 0;
    std::memcpy(&offset, table + b.table_position, sizeof offset);
    return static_cast<std::size_t>(offset);
}

static std::optional<std::size_t>
find_base(ctype const &derived, ctype const &base, std::byte const *object, bool complete)
{
    if (&derived == &base)
        return 0;
    if (!derived.cls)
    {
        /** structs of the language: the parent is an anonymous field in the beginning */
        if (!derived.fields.empty() && derived.fields[0].name.empty() &&
            derived.fields[0].type->is_struct() && !derived.is_union)
            return find_base(*derived.fields[0].type, base, object, true);
        return {};
    }
    for (auto const &b : derived.cls->bases)
        if (!b.is_virtual)
            if (auto off = find_base(*b.type, base, nullptr, false))
                return b.offset + *off;
    if (complete)
        for (auto const &b : derived.cls->vbases)
            if (auto off = find_base(*b.type, base, nullptr, false))
                return virtual_offset(b, object) + *off;
    return {};
}

std::optional<std::size_t> base_offset(ctype const &derived, ctype const &base, void const *object)
{
    return find_base(derived, base, static_cast<std::byte const *>(object), true);
}

static std::optional<field_desc>
find_in(ctype const &type, std::string_view name, std::byte const *object, bool complete)
{
    for (auto const &f : type.fields)
        if (f.name == name)
            return f;
    bool const is_class = class_of(type) != nullptr;
    for (auto const &f : type.fields)
        if (f.name.empty() && f.type->is_struct())
            if (auto inner = find_in(*f.type, name, is_class ? nullptr : object, !is_class))
            {
                inner->offset += f.offset;
                return inner;
            }
    if (is_class && complete)
        for (auto const &b : type.cls->vbases)
            if (auto inner = find_in(*b.type, name, nullptr, false))
            {
                inner->offset += virtual_offset(b, object);
                return inner;
            }
    return {};
}

std::optional<field_desc> ctype::find_field(std::string_view field, void const *object) const
{
    return find_in(*this, field, static_cast<std::byte const *>(object), true);
}

/** ---- virtual methods ---- */

static bool same_params(signature const &a, signature const &b)
{
    if (a.params.size() != b.params.size() || a.variadic != b.variadic)
        return false;
    for (std::size_t i = 0; i < a.params.size(); ++i)
        if (!same_type(*a.params[i], *b.params[i]))
            return false;
    return true;
}

bool same_method(cpp_function const &a, cpp_function const &b)
{
    if (a.type != b.type)
        return false;
    return a.type == cpp_function::kind::destructor ||
           (a.name == b.name && a.is_const == b.is_const && same_params(*a.sig, *b.sig));
}

static cpp_function const *find_virtual(cpp_class const &cls, cpp_function const &m)
{
    for (auto const &b : cls.methods)
        if (b.is_virtual && same_method(b, m))
            return &b;
    return nullptr;
}

cpp_function const *find_overridden(cpp_class const &cls, cpp_function const &m)
{
    for (auto *base = cls.primary; base; base = base->cls->primary)
        if (auto *found = find_virtual(*base->cls, m))
            return found;
    return nullptr;
}

static bool overrides_something(cpp_class const &cls, cpp_function const &m)
{
    for (auto const &b : cls.bases)
        if (auto *c = class_of(*b.type))
            if (find_virtual(*c, m) || overrides_something(*c, m))
                return true;
    return false;
}

/** `Derived *clone() override`, when the pointer isn't the same: the new version has its own slot */
static bool adjusts_result(cpp_function const &m, cpp_function const &overridden)
{
    auto const &from = *m.sig->ret;
    auto const &to = *overridden.sig->ret;
    if (!from.is_pointer() || !to.is_pointer() || !from.elem->is_struct() || from.elem == to.elem)
        return false;
    if (!from.elem->cls || !to.elem->is_struct())
        return false;
    auto off = find_base(*from.elem, *to.elem, nullptr, false);
    return !off || *off != 0; // without a fixed place, it's virtual
}

/** What's before the methods in a virtual table: the place of each virtual base, and how much to
 *  adjust `this` when a method of a virtual base was overridden */
struct table_prefix
{
    std::ptrdiff_t count = 0;
    std::map<ctype const *, std::ptrdiff_t> positions;
    std::vector<cpp_function const *> adjusted;

    /** the offset to the top and the type information are always there */
    std::ptrdiff_t next()
    {
        return -(3 + count++) * static_cast<std::ptrdiff_t>(sizeof(void *));
    }

    void add(ctype const &type, bool is_virtual)
    {
        auto const &cls = *type.cls;
        if (cls.primary)
            add(*cls.primary, cls.primary_virtual);
        add_bases(type);
        if (is_virtual)
            add_adjustments(type);
    }

    void add_bases(ctype const &type)
    {
        for (auto const &b : type.cls->bases)
        {
            if (!class_of(*b.type))
                continue;
            if (b.is_virtual && !positions.contains(b.type.get()))
                positions[b.type.get()] = next();
            add_bases(*b.type);
        }
    }

    void add_adjustments(ctype const &type)
    {
        auto const &cls = *type.cls;
        if (cls.primary && !cls.primary_virtual)
            add_adjustments(*cls.primary);
        for (auto const &m : cls.methods)
        {
            if (!m.is_virtual || std::any_of(adjusted.begin(),
                                             adjusted.end(),
                                             [&](auto const *other)
                                             {
                                                 return same_method(*other, m);
                                             }))
                continue;
            adjusted.push_back(&m);
            next();
        }
        for (auto const &b : cls.bases)
            if (!b.is_virtual && b.type.get() != cls.primary && class_of(*b.type))
                add_adjustments(*b.type);
    }
};

std::size_t vtable_prefix_size(ctype const &type, bool is_virtual)
{
    table_prefix prefix;
    prefix.add(type, is_virtual);
    return static_cast<std::size_t>(prefix.count) + 2;
}

/** ---- layout ---- */

/** The bases inside of an object. There's only one node for each virtual base */
struct base_tree
{
    struct node
    {
        ctype const *type;
        /** the virtual base that shares the vtable pointer of this one */
        ctype const *primary = nullptr;
        std::vector<node *> children; // the same order of cls->bases
    };
    std::deque<node> nodes;
    std::map<ctype const *, node *> virtuals;
    std::set<ctype const *> claimed;

    node *add(ctype const &type, bool is_virtual)
    {
        if (is_virtual)
            if (auto it = virtuals.find(&type); it != virtuals.end())
                return it->second;
        auto *n = &nodes.emplace_back(node{&type, nullptr, {}});
        if (is_virtual)
            virtuals[&type] = n;
        auto *cls = class_of(type);
        if (!cls)
            return n;
        /** many could share with it, but only the first one does */
        if (cls->primary_virtual && claimed.insert(cls->primary).second)
            n->primary = cls->primary;
        for (auto const &b : cls->bases)
            n->children.push_back(add(*b.type, b.is_virtual));
        return n;
    }
};

struct class_builder
{
    ctype &type;
    cpp_class &cls;
    std::size_t size = 0;
    std::size_t align = 1;
    base_tree tree;
    std::map<ctype const *, std::size_t> placed;

    /** virtual bases that share a vtable pointer with some base */
    static void find_shared(ctype const &t, std::set<ctype const *> &out)
    {
        auto *c = class_of(t);
        if (!c)
            return;
        if (c->primary_virtual)
            out.insert(c->primary);
        for (auto const &b : c->bases)
            find_shared(*b.type, out);
    }

    static bool is_nearly_empty(ctype const &t)
    {
        auto *c = class_of(t);
        return c && c->has_vptr && c->data_size == sizeof(void *);
    }

    static ctype *find_virtual_primary(cpp_class const &c,
                                       std::set<ctype const *> const &shared,
                                       ctype *&first)
    {
        for (auto const &b : c.bases)
        {
            if (b.is_virtual && is_nearly_empty(*b.type))
            {
                if (!shared.contains(b.type.get()))
                    return b.type.get();
                if (!first)
                    first = b.type.get();
            }
            if (auto *inner = class_of(*b.type))
                if (auto *found = find_virtual_primary(*inner, shared, first))
                    return found;
        }
        return nullptr;
    }

    void choose_primary(std::set<ctype const *> const &shared)
    {
        cls.primary = nullptr;
        cls.primary_virtual = false;
        for (auto const &b : cls.bases)
            if (!b.is_virtual && class_of(*b.type) && b.type->cls->has_vptr)
            {
                cls.primary = b.type.get();
                return;
            }
        ctype *first = nullptr;
        cls.primary = find_virtual_primary(cls, shared, first);
        if (!cls.primary)
            cls.primary = first;
        cls.primary_virtual = cls.primary != nullptr;
    }

    std::size_t place(ctype const &base)
    {
        auto *c = class_of(base);
        auto const base_align = c ? c->base_align : base.align;
        align = std::max(align, base_align);
        if (is_empty(base))
            return 0;
        auto const offset = align_up(size, base_align);
        size = offset + (c ? c->data_size : base.size);
        return offset;
    }

    /** the virtual bases that are inside of other ones */
    void place_shared(base_tree::node const &n, std::size_t offset)
    {
        if (n.primary)
        {
            placed[n.primary] = offset;
            place_shared(*tree.virtuals[n.primary], offset);
        }
        for (std::size_t i = 0; i < n.children.size(); ++i)
        {
            auto const &b = n.type->cls->bases[i];
            if (!b.is_virtual)
                place_shared(*n.children[i], offset + b.offset);
        }
    }

    void place_virtual_bases(cpp_class const &c, std::set<ctype const *> const &shared)
    {
        for (auto const &b : c.bases)
        {
            auto *t = b.type.get();
            if (b.is_virtual && !placed.contains(t) && !shared.contains(t))
            {
                auto const offset = place(*t);
                placed[t] = offset;
                place_shared(*tree.virtuals[t], offset);
            }
            if (auto *inner = class_of(*t))
                place_virtual_bases(*inner, shared);
        }
    }

    void list_virtual_bases(cpp_class const &c, std::set<ctype const *> &seen)
    {
        for (auto const &b : c.bases)
        {
            if (b.is_virtual && seen.insert(b.type.get()).second)
                cls.vbases.push_back({b.type, placed[b.type.get()], 0});
            if (auto *inner = class_of(*b.type))
                list_virtual_bases(*inner, seen);
        }
    }

    /** a destructor that wasn't written is virtual too if the one of a base is, and its place is
     *  after all the methods */
    void add_destructor()
    {
        cpp_function fn;
        fn.type = cpp_function::kind::destructor;
        for (auto const &m : cls.methods)
            if (m.type == fn.type)
                return;
        if (!overrides_something(cls, fn))
            return;
        fn.name = "~" + cls.path.back().name;
        fn.sig = std::make_shared<signature>(signature{.ret = builtin("void"), .params = {}});
        fn.is_virtual = true;
        fn.is_defaulted = true;
        fn.owner = &type;
        auto path = cls.path;
        path.push_back({fn.name, {}});
        fn.symbol = mangle_function(path, fn, "D1");
        fn.base_symbol = mangle_function(path, fn, "D2");
        cls.methods.push_back(std::move(fn));
    }

    void assign_slots()
    {
        cls.slots = cls.primary ? cls.primary->cls->slots : 0;
        for (auto &m : cls.methods)
        {
            if (!m.is_virtual)
                continue;
            auto *over = find_overridden(cls, m);
            if (over && !adjusts_result(m, *over))
            {
                m.slot = over->slot;
                continue;
            }
            m.slot = cls.slots;
            cls.slots += m.type == cpp_function::kind::destructor ? 2 : 1;
        }
    }

    void build(bool pod)
    {
        auto own = std::move(type.fields);
        type.fields.clear();
        cls.vbases.clear();

        std::set<ctype const *> shared;
        bool any_virtual_base = false;
        cls.has_vptr = false;
        for (auto const &b : cls.bases)
        {
            type.by_address |= b.type->by_address;
            find_shared(*b.type, shared);
            any_virtual_base |= b.is_virtual || has_virtual_bases(*b.type);
            cls.has_vptr |= class_of(*b.type) && b.type->cls->has_vptr;
        }
        for (auto const &f : own)
        {
            auto const *t = f.type.get();
            while (t->kind == c_kind::array)
                t = t->elem.get();
            type.by_address |= t->by_address;
            pod &= !(class_of(*t) && t->by_address);
        }
        for (auto &m : cls.methods)
        {
            /** `virtual` is implicit when it overrides something, in any base */
            m.is_virtual = m.is_virtual || (m.type != cpp_function::kind::constructor &&
                                            m.type != cpp_function::kind::function &&
                                            overrides_something(cls, m));
            cls.has_vptr |= m.is_virtual;
        }
        std::erase_if(cls.methods,
                      [](cpp_function const &m)
                      {
                          return m.is_defaulted && !m.is_virtual &&
                                 m.type == cpp_function::kind::destructor;
                      });
        add_destructor();
        cls.has_vptr |= any_virtual_base;
        /** a copy could change its dynamic type, so the vtable makes it non trivial */
        type.by_address |= cls.has_vptr;

        choose_primary(shared);
        assign_slots();

        std::vector<base_tree::node *> children;
        if (cls.primary_virtual)
            tree.claimed.insert(cls.primary);
        for (auto const &b : cls.bases)
            children.push_back(tree.add(*b.type, b.is_virtual));

        /** the part that doesn't change when other classes inherit from this one */
        if (cls.primary_virtual)
        {
            placed[cls.primary] = place(*cls.primary);
            place_shared(*tree.virtuals[cls.primary], 0);
        }
        else if (!cls.primary && cls.has_vptr)
        {
            type.fields.push_back({"<vtable>", builtin("pointer"), 0, 0, 0});
            size = sizeof(void *);
            align = alignof(void *);
        }
        auto place_base = [&](std::size_t i)
        {
            auto &b = cls.bases[i];
            b.offset = place(*b.type);
            place_shared(*children[i], b.offset);
            /** empty bases aren't fields: they don't exist in memory */
            if (!is_empty(*b.type))
                type.fields.push_back({"", b.type, b.offset, 0, 0});
        };
        auto const is_primary = [&](base_class const &b)
        {
            return !cls.primary_virtual && b.type.get() == cls.primary;
        };
        for (std::size_t i = 0; i < cls.bases.size(); ++i)
            if (!cls.bases[i].is_virtual && is_primary(cls.bases[i]))
                place_base(i);
        for (std::size_t i = 0; i < cls.bases.size(); ++i)
            if (!cls.bases[i].is_virtual && !is_primary(cls.bases[i]))
                place_base(i);

        ctype layout = type;
        layout.fields = std::move(own);
        size = compute_layout(layout, size, align);
        align = layout.align;
        for (auto &f : layout.fields)
            type.fields.push_back(std::move(f));
        cls.data_size = pod && !cls.has_vptr && cls.bases.empty() ? std::max<std::size_t>(layout.size, 1) : size;
        cls.base_align = align;

        place_virtual_bases(cls, shared);
        std::set<ctype const *> seen;
        list_virtual_bases(cls, seen);
        if (!cls.vbases.empty())
        {
            table_prefix prefix;
            prefix.add(type, false);
            for (auto &b : cls.vbases)
                b.table_position = prefix.positions.at(b.type.get());
        }

        type.align = align;
        type.size = std::max<std::size_t>(align_up(size, align), 1);
        type.complete = true;
    }
};

void layout_class(ctype &type, bool pod)
{
    class_builder{type, *type.cls, 0, 1, {}, {}}.build(pod);
}

} // namespace kpp::ffi
