/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace kpp::ffi
{

/** A shared library. They're never unloaded, since anything could still point to them */
struct library
{
    /** null if it doesn't have it */
    void *find(std::string const &symbol) const;

    std::string name;
    void *handle = nullptr;

    /** Accepts "m", "libm.so.6", "./build/libfoo.so", and "Foundation.framework" on macOS.
     *  "" and "c" are the program itself, with everything that's linked to it.
     *  Panics if it isn't found */
    static std::shared_ptr<library> load(std::string const &name,
                                         std::vector<std::filesystem::path> const &dirs);
};

} // namespace kpp::ffi
