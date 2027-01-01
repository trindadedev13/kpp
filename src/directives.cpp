/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include "directives.hpp"

#include "kpp/ffi/library.hpp"
#include "kpp/ffi/objc.hpp"

namespace kpp
{

namespace fs = std::filesystem;

std::vector<fs::path> interpreter::library_dirs()
{
    std::vector<fs::path> dirs;
    auto const *names = current_scope();
    auto const *module = names ? names->module : nullptr;
    auto const &path = module && module->path[0] != '<' ? module->path : m_main->path;
    if (!path.empty() && path[0] != '<')
        dirs.push_back(fs::absolute(fs::path{path}).parent_path());
    dirs.push_back(fs::current_path());
    dirs.insert(dirs.end(), search_paths.begin(), search_paths.end());
    return dirs;
}

object_ref interpreter::run_directive(ast::directive_expr const &expr, args_t given)
{
    if (expr.name == "extern")
        return directive_extern(expr, given);
    if (expr.name == "cinclude")
        return directive_include(expr, given);
    if (expr.name == "cdef" || expr.name == "cppdef")
        return directive_declarations(expr, given);
    if (expr.name == "import")
    {
        directive_args args{expr, given, {"name"}};
        if (!args.values[0] || !args.rest.empty())
            panic("use @import(\"module\")");
        return import_module(args.text(0));
    }
    directive_args args{expr, given, {"name", "lib"}};
    if (!args.values[0])
        panic("use @objc(\"ClassName\", \"library\")");
    if (args.values[1])
        ffi::library::load(args.text(1), library_dirs());
    return objc::find_class(args.text(0))->self_ref();
}

} // namespace kpp
