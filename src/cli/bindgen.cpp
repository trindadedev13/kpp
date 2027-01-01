/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include <cctype>
#include <format>
#include <set>

#include "cli.hpp"
#include "kpp/ffi/decls.hpp"

namespace kpp::cli
{

/** the words of the header, to ignore everything that came from the other ones it includes */
static std::set<std::string> find_words(std::string const &source)
{
    std::set<std::string> words;
    std::string word;
    for (char c : source + " ")
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '_')
            word += c;
        else if (!word.empty())
            words.insert(std::exchange(word, ""));
    return words;
}

/** writes the structs needed by the functions as C code, in the right order */
struct struct_writer
{
    std::string out;
    std::map<ffi::ctype const *, std::string> names;
    std::set<ffi::ctype const *> started;

    void need(ffi::ctype const &t, bool complete)
    {
        switch (t.kind)
        {
        case ffi::c_kind::pointer:
            return need(*t.elem, false);
        case ffi::c_kind::array:
            return need(*t.elem, complete);
        case ffi::c_kind::function:
            need(*t.sig->ret, false);
            for (auto const &p : t.sig->params)
                need(*p, false);
            return;
        case ffi::c_kind::struct_:
            break;
        default:
            return;
        }
        if (t.name.empty() || started.contains(&t))
            return;
        if (!complete && !declared.contains(&t))
        {
            declared.insert(&t);
            out += std::format("typedef {0} {1} {1};\n", t.is_union ? "union" : "struct", t.name);
            later.push_back(&t);
            return;
        }
        if (complete)
            define(t);
    }

    void finish()
    {
        while (!later.empty())
        {
            auto const *t = later.back();
            later.pop_back();
            if (!started.contains(t) && t->complete)
                define(*t);
        }
    }

private:
    std::set<ffi::ctype const *> declared;
    std::vector<ffi::ctype const *> later;

    std::string body(ffi::ctype const &t, std::string const &spaces)
    {
        std::string text = "{\n";
        for (auto const &f : t.fields)
        {
            text += spaces + "  ";
            auto const *elem = f.type.get();
            if (elem->is_struct() && elem->name.empty())
                text += std::format("{} {} {}",
                                    elem->is_union ? "union" : "struct",
                                    body(*elem, spaces + "  "),
                                    f.name);
            else
                text += f.type->declare(f.name);
            if (f.bit_width)
                text += " : " + std::to_string(f.bit_width);
            text += ";\n";
        }
        return text + spaces + "}";
    }

    void need_fields(ffi::ctype const &t)
    {
        for (auto const &f : t.fields)
            if (f.type->is_struct() && f.type->name.empty())
                need_fields(*f.type);
            else
                need(*f.type, true);
    }

    void define(ffi::ctype const &t)
    {
        started.insert(&t);
        if (!t.complete)
        {
            if (declared.insert(&t).second)
                out += std::format("typedef struct {0} {0};\n", t.name);
            return;
        }
        need_fields(t);
        out += std::format("typedef {} {} {}{} {};\n",
                           t.is_union ? "union" : "struct",
                           t.name,
                           body(t, ""),
                           t.packed ? " __attribute__((packed))" : "",
                           t.name);
    }
};

static std::string quote(std::string const &s)
{
    return obj::string(s)->repr();
}

int command_bindgen(arguments const &args)
{
    std::string header, lib, output;
    std::vector<std::string> flags;
    for (std::size_t i = 0; i < args.size(); ++i)
        if (args[i] == "--lib" || args[i] == "-l")
            lib = option_value(args, i);
        else if (args[i] == "-o")
            output = option_value(args, i);
        else if (args[i].starts_with("-"))
            flags.push_back(args[i]); // -I, -D...
        else if (header.empty())
            header = args[i];
        else
            throw usage_error{"unexpected argument: " + args[i]};
    if (header.empty())
        throw usage_error{"kpp bindgen needs a header"};

    interpreter in;
    auto decls = ffi::read_header(header, flags, {std::filesystem::current_path()});
    for (auto const &f : decls.functions)
        if (!f.scope.empty() || f.fn.symbol.starts_with("_Z"))
            panic("bindgen only works with C. For C++ use @cinclude(\"{}\") or @cppdef", header);

    std::set<std::string> words;
    bool const local = std::filesystem::exists(header);
    if (local)
        words = find_words(read_source(header));
    auto wanted = [&](std::string const &name)
    {
        return local ? words.contains(name) : !name.starts_with("_");
    };

    struct_writer structs;
    std::string functions, names;
    std::set<std::string> seen;
    for (auto const &t : decls.types)
        if (t.scope.empty() && t.type->is_struct() && t.type->name == t.name && wanted(t.name) &&
            seen.insert(t.name).second)
        {
            structs.need(*t.type, true);
            if (t.type->complete)
                names += std::format("let {0} = c::{0}\n", t.name);
        }
    for (auto const &f : decls.functions)
        /** the static ones aren't in the library */
        if (!f.fn.is_local && wanted(f.fn.name) && seen.insert(f.fn.name).second)
        {
            auto const type = ffi::function_type(*f.fn.sig);
            structs.need(*type, false);
            functions += type->declare(f.fn.name);
            if (f.fn.symbol != f.fn.name)
                functions += std::format(" __asm__(\"{}\")", f.fn.symbol);
            functions += ";\n";
            names += std::format("let {0} = c::{0}\n", f.fn.name);
        }
    std::string variables;
    for (auto const &v : decls.variables)
        if (wanted(v.name) && seen.insert(v.name).second)
        {
            structs.need(*v.type, false);
            functions += "extern " + v.type->declare(v.name) + ";\n";
            variables += std::format("// global variable: c::{}\n", v.name);
        }
    structs.finish();
    std::string constants;
    for (auto const &c : decls.constants)
    {
        if (!wanted(c.name) || !seen.insert(c.name).second)
            continue;
        using kind = ffi::const_value::kind;
        std::string value;
        if (c.value.type == kind::integer)
            value = obj::number(c.value.i)->repr();
        else if (c.value.type == kind::floating)
            value = obj::real(c.value.d)->repr();
        else if (c.value.type == kind::string)
            value = quote(c.value.s);
        else
            continue;
        constants += std::format("let {} = {}\n", c.name, value);
    }

    std::string code = structs.out + functions;
    std::string escaped;
    for (char c : code)
        escaped += c == '"' || c == '\\' ? std::string{'\\', c} : std::string{c};
    auto const text = std::format("// made by kpp bindgen {}\nlet c = @cdef({}, \"\n{}\")\n\n{}{}{}{}",
                                  std::filesystem::path{header}.filename().string(),
                                  quote(lib),
                                  escaped,
                                  names,
                                  variables,
                                  constants.empty() ? "" : "\n",
                                  constants);
    if (output.empty())
        std::fwrite(text.data(), 1, text.size(), stdout);
    else
        write_source(output, text);
    return 0;
}

} // namespace kpp::cli
