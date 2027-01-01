/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include "kpp/ffi/decls.hpp"
#include "kpp/ffi/marshal.hpp"
#include "kpp/ffi/objc.hpp"
#include "kpp/interpreter.hpp"

extern char **environ;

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
    auto define = [&](ffi::declarations::scope_path const &path, std::string const &key, object_ref v)
    {
        object_ref at = root;
        for (auto const &part : path)
        {
            auto next = at->get_property(part);
            if (!next || next->kind() == object_kind::function)
            {
                auto module = obj::make_object<obj::module_object>(part, m_builtins);
                static_cast<obj::module_object &>(*at).globals->values.set(part, module);
                next = module;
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
        /** headers repeat prototypes */
        if (std::none_of(fns.begin(),
                         fns.end(),
                         [&](auto const &other)
                         {
                             return other.symbol == f.fn.symbol;
                         }))
            fns.push_back(f.fn);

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
    auto decls =
        ffi::parse_declarations(source, {.cpp = expr.name == "cppdef", .lenient = false});
    return bind_declarations(decls, first, first.empty() ? expr.name : first);
}

/** runs a program without a shell, and returns what it printed */
static std::string run_program(std::vector<std::string> const &command, int &status)
{
    int fds[2];
    if (pipe(fds) != 0)
        panic("can't create a pipe");
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, fds[1], STDOUT_FILENO);
    posix_spawn_file_actions_addclose(&actions, fds[0]);
    posix_spawn_file_actions_addclose(&actions, fds[1]);

    std::vector<char *> argv;
    for (auto const &a : command)
        argv.push_back(const_cast<char *>(a.c_str()));
    argv.push_back(nullptr);

    pid_t pid = 0;
    status = posix_spawnp(&pid, argv[0], &actions, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    close(fds[1]);

    std::string out;
    if (status == 0)
    {
        char buf[65536];
        for (ssize_t n; (n = read(fds[0], buf, sizeof buf)) > 0;)
            out.append(buf, static_cast<std::size_t>(n));
        int result = 0;
        waitpid(pid, &result, 0);
        status = WIFEXITED(result) ? WEXITSTATUS(result) : 1;
    }
    else
        status = -1; // it doesn't exist
    close(fds[0]);
    return out;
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

ffi::declarations ffi::read_header(std::string const &header,
                                   std::vector<std::string> const &flags,
                                   std::vector<fs::path> const &dirs)
{
    if (header.find_first_of("\n\"<>") != std::string::npos)
        panic("invalid header name");
    bool const cpp = header.ends_with(".hpp") || header.ends_with(".hh") ||
                     header.ends_with(".hxx") || header.ends_with(".H");

    /** first the local files, then the ones from the system */
    std::string include = "<" + header + ">";
    for (auto const &dir : dirs)
        if (auto path = dir / header; fs::is_regular_file(path))
        {
            include = "\"" + fs::absolute(path).string() + "\"";
            break;
        }

    std::string pattern = (fs::temp_directory_path() / "kpp-XXXXXX").string();
    int const fd = mkstemp(pattern.data());
    if (fd < 0)
        panic("can't create a temporary file");
    auto const text = "#include " + include + "\n";
    bool const written = write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size());
    close(fd);

    std::vector<std::string> compilers;
    if (char const *cc = std::getenv(cpp ? "CXX" : "CC"); cc && *cc)
        compilers.push_back(cc);
    for (auto const *name : {cpp ? "c++" : "cc", cpp ? "clang++" : "clang", cpp ? "g++" : "gcc"})
        compilers.push_back(name);

    auto preprocess = [&](std::vector<std::string> extra)
    {
        for (auto const &compiler : compilers)
        {
            std::vector<std::string> command{compiler, "-E", "-P", "-x", cpp ? "c++" : "c"};
            command.insert(command.end(), extra.begin(), extra.end());
            command.insert(command.end(), flags.begin(), flags.end());
            command.push_back(pattern);
            int status = 0;
            auto out = run_program(command, status);
            if (status == -1)
                continue;
            if (status != 0)
            {
                fs::remove(pattern);
                panic("{} can't read {}", compiler, header);
            }
            return out;
        }
        fs::remove(pattern);
        panic("@cinclude needs a C compiler, and none was found. Set CC, use @cdef, or generate "
              "the declarations in another machine with `kpp bindgen`");
    };
    if (!written)
        panic("can't write the temporary file");
    auto const source = preprocess({});
    auto const macros = preprocess({"-dM"});
    fs::remove(pattern);

    auto decls = parse_declarations(source, {.cpp = cpp, .lenient = true});
    parse_macros(macros, decls);
    return decls;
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
