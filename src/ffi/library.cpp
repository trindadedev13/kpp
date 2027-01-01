/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include "kpp/ffi/library.hpp"

#include <dlfcn.h>
#include <unordered_map>

#include "kpp/error.hpp"

namespace kpp::ffi
{

namespace fs = std::filesystem;

#if defined(__APPLE__)
static char const *const extensions[]{".dylib", ".so", ".tbd"};
#else
static char const *const extensions[]{".so"};
#endif

void *library::find(std::string const &symbol) const
{
    return dlsym(handle, symbol.c_str());
}

static bool is_file_name(std::string const &name)
{
    return name.find('/') != std::string::npos || name.find(".so") != std::string::npos ||
           name.ends_with(".dylib");
}

static void *try_open(std::string const &path, std::string &error)
{
    dlerror();
    if (auto *h = dlopen(path.c_str(), RTLD_LAZY | RTLD_GLOBAL))
        return h;
    /** a library that exists but can't be loaded is a better message than "not found" */
    char const *e = dlerror();
    bool const exists = path.find('/') != std::string::npos && fs::exists(path);
    if (e && (error.empty() || exists))
        error = e;
    return nullptr;
}

static void *open(std::string const &name, std::vector<fs::path> const &dirs, std::string &error)
{
    if (name.ends_with(".framework"))
    {
        auto base = name.substr(0, name.size() - 10);
        for (auto const *dir : {"/System/Library/Frameworks/", "/Library/Frameworks/"})
            if (auto *h = try_open(dir + name + "/" + base, error))
                return h;
        return nullptr;
    }

    std::vector<std::string> names;
    if (is_file_name(name))
        names.push_back(name);
    else
        for (auto const *ext : extensions)
        {
            names.push_back("lib" + name + ext);
            names.push_back(name + ext);
        }

    for (auto const &n : names)
        if (!fs::path{n}.is_absolute())
            for (auto const &dir : dirs)
                if (auto path = dir / n; fs::exists(path))
                    if (auto *h = try_open(fs::absolute(path).string(), error))
                        return h;
    for (auto const &n : names)
        if (auto *h = try_open(n, error))
            return h;

    /** without the development package only libfoo.so.N exists */
    if (!is_file_name(name))
        for (int version = 0; version < 20; ++version)
        {
            std::string ignored;
            if (auto *h = try_open("lib" + name + ".so." + std::to_string(version), ignored))
                return h;
        }
    return nullptr;
}

std::shared_ptr<library> library::load(std::string const &name, std::vector<fs::path> const &dirs)
{
    static auto *loaded = new std::unordered_map<std::string, std::shared_ptr<library>>;
    if (auto it = loaded->find(name); it != loaded->end())
        return it->second;

    auto lib = std::make_shared<library>();
    lib->name = name;
    if (name.empty() || name == "c")
        lib->handle = RTLD_DEFAULT;
    else
    {
        std::string error;
        lib->handle = open(name, dirs, error);
        if (!lib->handle)
            panic("cannot open library {}: {}", name, error);
    }
    (*loaded)[name] = lib;
    return lib;
}

} // namespace kpp::ffi
