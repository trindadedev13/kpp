/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#pragma once

#include <string>
#include <vector>

/** The C and C++ compilers of the system, only needed to read headers and to compile glue code */
namespace kpp::ffi
{

/** the ones that are tried, in this order: $CC or $CXX, and the usual names */
std::vector<std::string> compilers(bool cpp);

/** runs the C or C++ compiler; panics if there isn't one. Returns what it has printed */
std::string run_compiler(bool cpp, std::vector<std::string> const &args, bool errors, int &status);

/** a different text for each content */
std::string digest_of(std::string const &text);

} // namespace kpp::ffi
