/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include <algorithm>
#include <cstdlib>
#include <unistd.h>

#include "kpp/ffi/decls.hpp"
#include "kpp/ffi/glue.hpp"
#include "kpp/ffi/marshal.hpp"
#include "kpp/ffi/objc.hpp"
#include "kpp/interpreter.hpp"

namespace kpp
{

using obj::as;
namespace fs = std::filesystem;

/** names can be written without quotes, uchar, or computed by a block */
std::string interpreter::directive_text(ast::expr const &e)
{
    if (auto *id = dynamic_cast<ast::identifier_expr const *>(&e))
    {
        auto *v = m_state.scope->find(id->name);
        return v && (*v)->kind() == object_kind::string ? (*v)->to_str() : id->name.str();
    }
    if (auto *block = dynamic_cast<ast::block_expr const *>(&e))
        return to_string(run_in(std::make_shared<scope>(m_state.scope), *block));
    return to_string(eval(e));
}

std::vector<fs::path> interpreter::library_dirs() const
{
    std::vector<fs::path> dirs;
    auto const *module = m_state.scope ? m_state.scope->module : nullptr;
    auto const &path = module && module->path[0] != '<' ? module->path : m_main->path;
    if (!path.empty() && path[0] != '<')
        dirs.push_back(fs::absolute(fs::path{path}).parent_path());
    dirs.push_back(fs::current_path());
    dirs.insert(dirs.end(), search_paths.begin(), search_paths.end());
    return dirs;
}

/** the arguments of a directive, by label or position */
struct directive_args
{
    directive_args(ast::directive_expr const &expr, std::vector<std::string> const &names)
    {
        std::size_t next = 0;
        std::vector<ast::expr const *> found(names.size(), nullptr);
        for (auto const &a : expr.args)
        {
            if (!a.label.empty())
            {
                auto it = std::find(names.begin(), names.end(), a.label);
                if (it == names.end())
                    panic("@{} has no argument named {}", expr.name, a.label);
                found[static_cast<std::size_t>(it - names.begin())] = a.value.get();
                continue;
            }
            while (next < found.size() && found[next])
                next++;
            if (next < found.size())
                found[next] = a.value.get();
            else
                rest.push_back(a.value.get());
        }
        values = std::move(found);
    }
    std::vector<ast::expr const *> values;
    std::vector<ast::expr const *> rest;
};

object_ref interpreter::directive_extern(ast::directive_expr const &expr)
{
    directive_args args{expr, {"name", "ret", "lib", "params"}};
    if (!args.values[0] || !args.values[1] || !args.values[2])
        panic("\"@extern\" expects the following values: @extern(name, ret, lib, ...params)");
    auto const name = directive_text(*args.values[0]);
    auto const ret = directive_text(*args.values[1]);
    auto const lib_name = directive_text(*args.values[2]);

    /** the parameters can be in an array, or just be the remaining arguments */
    std::vector<std::string> params;
    auto add = [&](ast::expr const *e)
    {
        if (auto *list = dynamic_cast<ast::array_expr const *>(e))
            for (auto const &v : list->values)
                params.push_back(directive_text(*v));
        else if (e)
        {
            /** a variable with an array */
            auto *id = dynamic_cast<ast::identifier_expr const *>(e);
            auto *v = id ? m_state.scope->find(id->name) : nullptr;
            if (auto *list = v ? as<obj::array_object>(*v) : nullptr)
                for (auto const &p : list->values)
                    params.push_back(to_string(p));
            else
                params.push_back(directive_text(*e));
        }
    };
    add(args.values[3]);
    for (auto const *e : args.rest)
        add(e);
    m_state.pos = &expr.pos;

    auto lib = ffi::library::load(lib_name, library_dirs());
    ffi::cpp_function fn;
    fn.name = name;
    fn.symbol = name;
    fn.sig = std::make_shared<ffi::signature>(ffi::make_signature(ret, params));
    fn.address = lib->find(name);
    if (!fn.address)
        panic("no sym found for {} from {}", name, lib_name);

    auto o = ffi::make_c_function(std::move(fn), lib);
    m_state.scope->values.set(name, o);
    return o;
}

static object_ref constant_to_object(ffi::const_value const &v)
{
    using kind = ffi::const_value::kind;
    switch (v.type)
    {
    case kind::integer:
        return obj::number(v.i);
    case kind::floating:
        return obj::real(v.d);
    case kind::string:
        return obj::string(v.s);
    default:
        return obj::null();
    }
}

object_ref interpreter::bind_declarations(ffi::declarations const &decls,
                                          std::string const &library,
                                          std::string const &name)
{
    auto lib = ffi::library::load(library, library_dirs());
    auto root = obj::make_object<obj::module_object>(name, m_builtins);

    /** a namespace becomes a module, and the scope of a class is its own type */
    /** `inline namespace` is transparent */
    auto visible = [&](ffi::declarations::scope_path const &full)
    {
        ffi::declarations::scope_path path, prefix;
        for (auto const &part : full)
        {
            prefix.push_back(part);
            if (!decls.inline_scopes.contains(prefix))
                path.push_back(part);
        }
        return path;
    };
    auto define =
        [&](ffi::declarations::scope_path const &scope, std::string const &key, object_ref v)
    {
        object_ref at = root;
        for (auto const &part : visible(scope))
        {
            auto *type = as<obj::type_object>(at);
            auto &values = type ? type->static_properties
                                : static_cast<obj::module_object &>(*at).globals->values;
            auto *found = values.find(part);
            auto next = found ? *found : nullptr;
            if (!next || (next->kind() != object_kind::type && next->kind() != object_kind::module))
            {
                next = obj::make_object<obj::module_object>(part, m_builtins);
                values.set(part, next);
            }
            at = next;
        }
        if (auto *type = as<obj::type_object>(at))
            type->static_properties.set(key, std::move(v));
        else
            static_cast<obj::module_object &>(*at).globals->values.set(key, std::move(v));
    };

    for (auto const &t : decls.types)
        if (t.type->is_struct() && !t.type->is_std_string)
        {
            auto *type = ffi::type_for(t.type);
            define(t.scope, t.name, type->shared_from_this());
            if (t.scope.empty())
                define_type(t.name, type);
        }

    /** in order, with the overloads together */
    std::vector<std::pair<ffi::declarations::scope_path, std::vector<ffi::cpp_function>>> groups;
    std::map<std::pair<ffi::declarations::scope_path, std::string>, std::size_t> index;
    for (auto const &f : decls.functions)
    {
        auto [it, inserted] = index.try_emplace({f.scope, f.fn.name}, groups.size());
        if (inserted)
            groups.push_back({f.scope, {}});
        auto &fns = groups[it->second].second;
        /** headers repeat prototypes, and the code may come later */
        auto same = std::find_if(fns.begin(),
                                 fns.end(),
                                 [&](auto const &other)
                                 {
                                     return other.symbol == f.fn.symbol;
                                 });
        if (same == fns.end())
            fns.push_back(f.fn);
        else if (f.fn.unit && !same->unit)
        {
            auto defaults = same->defaults;
            *same = f.fn;
            if (std::any_of(defaults.begin(),
                            defaults.end(),
                            [](auto const &d)
                            {
                                return d.has_value();
                            }))
                same->defaults = std::move(defaults);
        }

        /** Vec operator*(Vec, float) is also a method of Vec */
        if (f.fn.sig->params.empty() || f.fn.symbol == f.fn.name)
            continue;
        auto const &first = *f.fn.sig->params[0];
        auto const &self_type = first.ref != ffi::ctype::ref_kind::none ? first.elem : f.fn.sig->params[0];
        if (!self_type->is_struct() || self_type->is_std_string)
            continue;
        for (auto const *op : {"plus", "minus", "times", "div", "mod", "equals", "less_than"})
            if (f.fn.name == op)
            {
                auto target = ffi::make_c_function(f.fn, lib);
                ffi::type_for(self_type)->define_method(
                    op,
                    [target](interpreter &in, object_ref const &self, args_t args)
                    {
                        args.insert(args.begin(), self);
                        return in.call(target, std::move(args));
                    });
            }
    }
    for (auto &[scope, fns] : groups)
    {
        auto const fn_name = fns[0].name;
        define(scope,
               fn_name,
               fns.size() == 1 ? ffi::make_c_function(std::move(fns[0]), lib)
                               : ffi::make_overloaded_function(std::move(fns), lib));
    }

    /** the compiler chooses between all the functions with this name, not only the templates */
    for (auto const &d : decls.dynamics)
    {
        std::string full;
        for (auto const &part : visible(d.scope))
            full += part + "::";
        full += d.name;
        using kind = ffi::declarations::dynamic::kind;
        if (d.type == kind::class_)
        {
            auto *type = ffi::type_for(ffi::dynamic_type(decls.unit, full));
            define(d.scope, d.name, type->shared_from_this());
        }
        else
            define(d.scope,
                   d.name,
                   ffi::make_template(decls.unit, full, d.type == kind::class_template));
    }

    for (auto const &v : decls.variables)
        define(v.scope,
               v.name,
               obj::make_object<obj::c_variable_object>(
                   [lib, symbol = v.symbol]
                   {
                       auto *address = lib->find(symbol);
                       if (!address)
                           panic("no symbol {} in library {}", symbol, lib->name);
                       return address;
                   },
                   v.type));
    for (auto const &c : decls.constants)
        define(c.scope, c.name, constant_to_object(c.value));
    return root;
}

object_ref interpreter::directive_declarations(ast::directive_expr const &expr)
{
    directive_args args{expr, {"lib", "source"}};
    if (!args.values[0] || !args.rest.empty())
        panic("use @{0}(\"library\", \"declarations\"), or @{0}(\"declarations\")", expr.name);
    /** without a library, the symbols come from the program itself */
    auto first = directive_text(*args.values[0]);
    auto source = args.values[1] ? directive_text(*args.values[1]) : std::exchange(first, "");
    m_state.pos = &expr.pos;
    bool const cpp = expr.name == "cppdef";
    if (cpp && source.find("#include") != std::string::npos)
        return bind_declarations(
            ffi::read_source(source, {}, library_dirs()), first, first.empty() ? expr.name : first);

    std::shared_ptr<ffi::cpp_unit> unit;
    if (cpp)
    {
        unit = std::make_shared<ffi::cpp_unit>();
        unit->code = "#include <cstddef>\n#include <cstdint>\n#include <memory>\n#include <string>\n"
                     "#include <vector>\n" +
                     source + "\n";
        unit->flags = {"-std=gnu++20"};
    }
    auto decls = ffi::parse_declarations(source, {.cpp = cpp, .lenient = false, .unit = unit});
    return bind_declarations(decls, first, first.empty() ? expr.name : first);
}

object_ref interpreter::directive_include(ast::directive_expr const &expr)
{
    directive_args args{expr, {"header", "lib", "flags"}};
    if (!args.values[0])
        panic("use @cinclude(\"header.h\", \"library\")");
    auto const header = directive_text(*args.values[0]);
    auto const lib = args.values[1] ? directive_text(*args.values[1]) : std::string{};
    std::vector<std::string> flags;
    if (args.values[2])
    {
        auto v = eval(*args.values[2]);
        if (auto *list = as<obj::array_object>(v))
            for (auto const &f : list->values)
                flags.push_back(to_string(f));
        else
            flags.push_back(to_string(v));
    }
    m_state.pos = &expr.pos;
    return bind_declarations(
        ffi::read_header(header, flags, library_dirs()), lib, fs::path{header}.stem().string());
}

/** writes the code in a temporary file to use the compiler on it */
struct temporary_source
{
    explicit temporary_source(std::string const &text)
        : path{(fs::temp_directory_path() / "kpp-XXXXXX").string()}
    {
        int const fd = mkstemp(path.data());
        if (fd < 0)
            panic("can't create a temporary file");
        bool const ok = write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size());
        close(fd);
        if (!ok)
            panic("can't write the temporary file");
    }
    ~temporary_source()
    {
        std::error_code ec;
        fs::remove(path, ec);
    }
    temporary_source(temporary_source const &) = delete;
    std::string path;
};

static ffi::declarations read_code(std::string const &code,
                                   bool cpp,
                                   std::vector<std::string> flags,
                                   std::string const &what)
{
    temporary_source file{code};
    auto is_standard = [](std::string const &f)
    {
        return f.starts_with("-std=");
    };
    if (cpp && std::none_of(flags.begin(), flags.end(), is_standard))
        flags.push_back("-std=gnu++20");

    auto preprocess = [&](std::vector<std::string> const &extra)
    {
        std::vector<std::string> args{"-E", "-P", "-x", cpp ? "c++" : "c"};
        args.insert(args.end(), extra.begin(), extra.end());
        args.insert(args.end(), flags.begin(), flags.end());
        args.push_back(file.path);
        int status = 0;
        auto out = ffi::run_compiler(cpp, args, false, status);
        if (status != 0)
            panic("the {} compiler can't read {}", cpp ? "C++" : "C", what);
        return out;
    };
    auto const source = preprocess({});
    auto const macros = preprocess({"-dM"});

    auto unit = std::make_shared<ffi::cpp_unit>();
    if (cpp)
        unit->code = code + "\n";
    else
        /** these words only exist in C */
        unit->code = "#define _Bool bool\n#define restrict __restrict\nextern \"C\" {\n" + code +
                     "\n}\n#undef restrict\n";
    /** the glue is always C++, and the default of Apple's compiler is C++98 */
    if (!cpp)
    {
        std::erase_if(flags, is_standard);
        flags.push_back("-std=gnu++20");
    }
    unit->flags = std::move(flags);
    unit->digest = ffi::digest_of(source + macros);

    auto decls = ffi::parse_declarations(source, {.cpp = cpp, .lenient = true, .unit = unit});
    ffi::parse_macros(macros, decls);
    return decls;
}

ffi::declarations ffi::read_header(std::string const &header,
                                   std::vector<std::string> const &flags,
                                   std::vector<fs::path> const &dirs)
{
    if (header.find_first_of("\n\"<>") != std::string::npos)
        panic("invalid header name");
    /** the headers of the C++ library have no extension */
    bool const cpp = header.ends_with(".hpp") || header.ends_with(".hh") ||
                     header.ends_with(".hxx") || header.ends_with(".H") ||
                     fs::path{header}.extension().empty();

    /** first the local files, then the ones from the system */
    std::string include = "<" + header + ">";
    for (auto const &dir : dirs)
        if (auto path = dir / header; fs::is_regular_file(path))
        {
            include = "\"" + fs::absolute(path).string() + "\"";
            break;
        }
    return read_code("#include " + include, cpp, flags, header);
}

ffi::declarations ffi::read_source(std::string const &source,
                                   std::vector<std::string> const &flags,
                                   std::vector<fs::path> const &dirs)
{
    auto all = flags;
    for (auto const &dir : dirs)
        all.push_back("-I" + fs::absolute(dir).string());
    return read_code(source, true, std::move(all), "the code");
}

void interpreter::visit(ast::directive_expr const &expr)
{
    if (expr.name == "extern")
        m_result = directive_extern(expr);
    else if (expr.name == "cinclude")
        m_result = directive_include(expr);
    else if (expr.name == "cdef" || expr.name == "cppdef")
        m_result = directive_declarations(expr);
    else if (expr.name == "import")
    {
        directive_args args{expr, {"name"}};
        if (!args.values[0] || !args.rest.empty())
            panic("use @import(\"module\")");
        auto const name = directive_text(*args.values[0]);
        m_state.pos = &expr.pos;
        m_result = import_module(name);
    }
    else
    {
        directive_args args{expr, {"name", "lib"}};
        if (!args.values[0])
            panic("use @objc(\"ClassName\", \"library\")");
        auto const name = directive_text(*args.values[0]);
        if (args.values[1])
            ffi::library::load(directive_text(*args.values[1]), library_dirs());
        m_state.pos = &expr.pos;
        m_result = objc::find_class(name)->shared_from_this();
    }
}

} // namespace kpp
