/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include "kpp/ffi/cpp.hpp"

#include <algorithm>
#include <unordered_map>

#include "kpp/error.hpp"

#define KPP_STR2(x) #x
#define KPP_STR(x) KPP_STR2(x)

namespace kpp::ffi
{

std::string const &std_inline_namespace()
{
#if defined(_LIBCPP_ABI_NAMESPACE)
    static std::string const name = KPP_STR(_LIBCPP_ABI_NAMESPACE);
#else
    static std::string const name;
#endif
    return name;
}

static ctype_ref std_template(std::string const &name, std::vector<ctype_ref> args)
{
    auto t = new_struct("std::" + name);
    t->cls = std::make_shared<cpp_class>();
    t->cls->path = {{"std", {}}};
    if (!std_inline_namespace().empty())
        t->cls->path.push_back({std_inline_namespace(), {}});
    t->cls->path.push_back({name, std::move(args)});
    return t;
}

ctype_ref std_string_type()
{
    static ctype_ref const type = []
    {
        auto c = builtin("char");
        auto t = std_template(
            "basic_string",
            {c, std_template("char_traits", {c}), std_template("allocator", {c})});
        t->name = "std::string";
        t->size = sizeof(std::string);
        t->align = alignof(std::string);
        t->complete = true;
        t->by_address = true;
        t->is_std_string = true;
        t->cls->data_size = t->size;
#if defined(_GLIBCXX_USE_CXX11_ABI) && _GLIBCXX_USE_CXX11_ABI
        t->cls->path.insert(t->cls->path.begin() + 1, {"__cxx11", {}});
#endif
        return t;
    }();
    return type;
}

/** the template arguments that everybody omits */
void add_default_args(name_part &part)
{
    auto alloc = [&](std::vector<ctype_ref> args)
    {
        part.template_args.push_back(std_template("allocator", std::move(args)));
    };
    auto &args = part.template_args;
    auto const &n = part.name;
    if ((n == "vector" || n == "deque" || n == "list" || n == "forward_list") && args.size() == 1)
        alloc({args[0]});
    else if (n == "unique_ptr" && args.size() == 1)
        args.push_back(std_template("default_delete", {args[0]}));
    else if ((n == "set" || n == "multiset") && args.size() == 1)
    {
        args.push_back(std_template("less", {args[0]}));
        alloc({args[0]});
    }
}

static cpp_operator const operators[]{
    {"+", "pl", "plus"},         {"-", "mi", "minus"},        {"*", "ml", "times"},
    {"/", "dv", "div"},          {"%", "rm", "mod"},          {"==", "eq", "equals"},
    {"!=", "ne", "not_equals"},  {"<", "lt", "less_than"},    {">", "gt", "greater_than"},
    {"<=", "le", "less_equal"},  {">=", "ge", "greater_equal"}, {"&", "an", "bit_and"},
    {"|", "or", "bit_or"},       {"^", "eo", "bit_xor"},      {"<<", "ls", "shift_left"},
    {">>", "rs", "shift_right"}, {"[]", "ix", "at"},          {"()", "cl", "call"},
    {"!", "nt", "not"},          {"~", "co", "bit_not"},      {"=", "aS", "assign"},
    {"+=", "pL", "plus_assign"}, {"-=", "mI", "minus_assign"}, {"*=", "mL", "times_assign"},
    {"/=", "dV", "div_assign"},  {"++", "pp", "increment"},   {"--", "mm", "decrement"},
    {"->", "pt", "arrow"},
};
static cpp_operator const unary_operators[]{
    {"-", "ng", "negate"}, {"+", "ps", "positive"}, {"*", "de", "deref"}, {"&", "ad", "address"}};

cpp_operator const *find_operator(std::string const &text, std::size_t params)
{
    if (params == 0)
        for (auto const &op : unary_operators)
            if (text == op.text)
                return &op;
    for (auto const &op : operators)
        if (text == op.text)
            return &op;
    return nullptr;
}

/** Itanium C++ ABI name mangling. Repeated components are replaced by S_, S0_, S1_, ... */
struct mangler
{
    std::string out = "_Z";

    /** how each builtin is encoded */
    static char const *builtin_code(ctype const &t)
    {
        static std::unordered_map<std::string, char const *> const codes{
            {"void", "v"},           {"bool", "b"},          {"char", "c"},
            {"signed char", "a"},    {"unsigned char", "h"}, {"short", "s"},
            {"unsigned short", "t"}, {"int", "i"},           {"unsigned int", "j"},
            {"long", "l"},           {"unsigned long", "m"}, {"long long", "x"},
            {"unsigned long long", "y"}, {"float", "f"},     {"double", "d"},
            {"long double", "e"},    {"wchar_t", "w"},       {"char8_t", "Du"},
            {"char16_t", "Ds"},      {"char32_t", "Di"}};
        auto it = codes.find(t.name);
        return it == codes.end() ? nullptr : it->second;
    }

    static std::string source_name(std::string const &name)
    {
        return std::to_string(name.size()) + name;
    }

    /** the encoding without substitutions, identifies each component */
    std::string key(ctype const &t) const
    {
        mangler plain;
        plain.out.clear();
        plain.m_plain = true;
        plain.type(t);
        return plain.out;
    }

    /** writes S_ if it was already used */
    bool substitute(std::string const &k)
    {
        if (m_plain)
            return false;
        auto it = std::find(m_seen.begin(), m_seen.end(), k);
        if (it == m_seen.end())
            return false;
        auto index = static_cast<std::size_t>(it - m_seen.begin());
        out += 'S';
        if (index > 0)
        {
            std::string digits;
            for (index--;; index = index / 36)
            {
                digits += "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ"[index % 36];
                if (index < 36)
                    break;
            }
            out.append(digits.rbegin(), digits.rend());
        }
        out += '_';
        return true;
    }

    void remember(std::string k)
    {
        if (!m_plain && std::find(m_seen.begin(), m_seen.end(), k) == m_seen.end())
            m_seen.push_back(std::move(k));
    }

    std::string args_key(name_part const &part) const
    {
        std::string k = "I";
        for (auto const &a : part.template_args)
            k += key(*a);
        return k + "E";
    }

    /** writes the first `count` components; each one can be substituted */
    void prefix(name_path const &path, std::size_t count)
    {
        /** the keys of every prefix, with and without the template arguments */
        struct step
        {
            std::string key;
            std::size_t part;
            bool args;
        };
        std::vector<step> steps;
        std::string k;
        for (std::size_t i = 0; i < count; ++i)
        {
            bool const is_std = i == 0 && path[i].name == "std";
            if (i == 1 && path[0].name == "std" && path[i].name == "allocator")
                k = "Sa"; // std::allocator has its own abbreviation
            else
                k += is_std ? "St" : source_name(path[i].name);
            steps.push_back({k, i, false});
            if (!path[i].template_args.empty())
            {
                k += args_key(path[i]);
                steps.push_back({k, i, true});
            }
        }

        std::size_t start = 0;
        for (std::size_t n = steps.size(); n-- > 0;)
            if (substitute(steps[n].key))
            {
                start = n + 1;
                break;
            }
        for (std::size_t n = start; n < steps.size(); ++n)
        {
            auto const &s = steps[n];
            if (s.key == "Sa")
            {
                if (out.ends_with("St"))
                    out.resize(out.size() - 2);
                out += "Sa";
                continue;
            }
            if (s.args)
            {
                out += 'I';
                for (auto const &a : path[s.part].template_args)
                    type(*a);
                out += 'E';
            }
            else if (s.key == "St")
            {
                out += "St";
                continue;
            }
            else
                out += source_name(path[s.part].name);
            remember(s.key);
        }
    }

    void class_name(name_path const &path)
    {
        /** a::b needs N...E, but not std::b */
        bool const nested = path.size() > (path[0].name == "std" ? 2u : 1u);
        if (!nested)
            return prefix(path, path.size());

        std::string whole;
        {
            mangler plain;
            plain.out.clear();
            plain.m_plain = true;
            plain.prefix(path, path.size());
            whole = plain.out;
        }
        if (substitute(whole))
            return;
        out += 'N';
        prefix(path, path.size());
        out += 'E';
    }

    void type(ctype const &t)
    {
        if (auto *code = builtin_code(t); code && !t.is_pointer())
        {
            out += code;
            return;
        }

        switch (t.kind)
        {
        case c_kind::pointer:
        {
            auto k = key_of_pointer(t);
            if (substitute(k))
                return;
            out += t.ref == ctype::ref_kind::lvalue   ? 'R'
                   : t.ref == ctype::ref_kind::rvalue ? 'O'
                                                      : 'P';
            if (t.elem_const)
            {
                auto inner = "K" + key(*t.elem);
                if (!substitute(inner))
                {
                    out += 'K';
                    type(*t.elem);
                    remember(inner);
                }
            }
            else
                type(*t.elem);
            remember(k);
            return;
        }
        case c_kind::function:
        {
            std::string k;
            if (!m_plain)
            {
                k = key(t);
                if (substitute(k))
                    return;
            }
            out += 'F';
            type(*t.sig->ret);
            params(*t.sig);
            out += 'E';
            remember(k);
            return;
        }
        case c_kind::array:
        {
            std::string k;
            if (!m_plain)
            {
                k = key(t);
                if (substitute(k))
                    return;
            }
            out += "A" + std::to_string(t.count) + "_";
            type(*t.elem);
            remember(k);
            return;
        }
        default:
            if (t.cls && !t.cls->path.empty())
                return class_name(t.cls->path);
            if (t.name.empty())
                panic("a C++ symbol can't use an anonymous type");
            return class_name({{t.name, {}}});
        }
    }

    std::string key_of_pointer(ctype const &t) const
    {
        char const mark = t.ref == ctype::ref_kind::lvalue   ? 'R'
                          : t.ref == ctype::ref_kind::rvalue ? 'O'
                                                             : 'P';
        return std::string{mark} + (t.elem_const ? "K" : "") + key(*t.elem);
    }

    void params(signature const &sig)
    {
        if (sig.params.empty() && !sig.variadic)
            out += 'v';
        for (auto const &p : sig.params)
            type(*p);
        if (sig.variadic)
            out += 'z';
    }

    bool m_plain = false;
    std::vector<std::string> m_seen;
};

std::string mangle_function(name_path const &path, cpp_function const &fn, char const *special)
{
    mangler m;
    auto const last = path.size() - 1;

#if defined(_GLIBCXX_USE_CXX11_ABI) && _GLIBCXX_USE_CXX11_ABI
    /** libstdc++ marks functions that return std::string, unless a parameter already does it */
    bool tagged = fn.sig->ret && m.key(*fn.sig->ret).contains("__cxx11");
    for (auto const &p : fn.sig->params)
        tagged = tagged && !m.key(*p).contains("__cxx11");
#else
    bool const tagged = false;
#endif
    auto unqualified = [&]
    {
        m.out += special ? special : mangler::source_name(path[last].name);
        if (tagged)
            m.out += "B5cxx11";
    };

    if (last == 0)
        unqualified();
    else if (last == 1 && path[0].name == "std" && !fn.owner)
    {
        m.out += "St";
        unqualified();
    }
    else
    {
        m.out += 'N';
        if (fn.is_const)
            m.out += 'K';
        m.prefix(path, last);
        unqualified();
        m.out += 'E';
    }
    m.params(*fn.sig);
    return m.out;
}

std::string mangle_variable(name_path const &path)
{
    if (path.size() == 1)
        return path[0].name;
    mangler m;
    m.out += 'N';
    m.prefix(path, path.size());
    m.out += 'E';
    return m.out;
}

std::string mangle_vtable(name_path const &path)
{
    mangler m;
    m.out += "TV";
    m.class_name(path);
    return m.out;
}

std::optional<std::size_t> base_offset(ctype const &derived, ctype const &base)
{
    if (&derived == &base)
        return 0;
    if (!derived.cls)
    {
        /** structs of the language: the parent is an anonymous field in the beginning */
        if (!derived.fields.empty() && derived.fields[0].name.empty() &&
            derived.fields[0].type->is_struct() && !derived.is_union)
            return base_offset(*derived.fields[0].type, base);
        return {};
    }
    for (auto const &b : derived.cls->bases)
        if (auto off = base_offset(*b.type, base))
            return b.offset + *off;
    return {};
}

static bool same_params(signature const &a, signature const &b)
{
    if (a.params.size() != b.params.size() || a.variadic != b.variadic)
        return false;
    for (std::size_t i = 0; i < a.params.size(); ++i)
        if (!same_type(*a.params[i], *b.params[i]))
            return false;
    return true;
}

cpp_function const *find_overridden(cpp_class const &cls, cpp_function const &m)
{
    if (cls.primary < 0)
        return nullptr;
    auto const &base = *cls.bases[static_cast<std::size_t>(cls.primary)].type->cls;
    for (auto const &b : base.methods)
    {
        if (!b.is_virtual || b.type != m.type)
            continue;
        if (m.type == cpp_function::kind::destructor ||
            (b.name == m.name && b.is_const == m.is_const && same_params(*b.sig, *m.sig)))
            return &b;
    }
    return find_overridden(base, m);
}

} // namespace kpp::ffi
