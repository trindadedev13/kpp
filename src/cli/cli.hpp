/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "kpp/interpreter.hpp"

namespace kpp::cli
{

using arguments = std::vector<std::string>;

struct usage_error
{
    std::string message;
};

std::string read_source(std::filesystem::path const &path);
void write_source(std::filesystem::path const &path, std::string const &text);
/** the .kpp files of a folder, or the file itself */
std::vector<std::filesystem::path> find_sources(std::string const &path, bool recursive);
std::filesystem::path executable_path();
/** reads the value of an option like `-o file`, moving to it */
std::string option_value(arguments const &args, std::size_t &i);

/** fixes the indentation and removes the `do` that isn't needed */
std::string format_source(std::string const &source, std::string const &name);

/** the program inside of this executable, when it was made by `kpp build` */
struct bundle_file
{
    std::string main;
    interpreter::bundle files;
};
std::optional<bundle_file> load_bundle();

int command_build(arguments const &args);
int command_bindgen(arguments const &args);
int command_repl(interpreter &in);
int command_test(arguments const &args);
/** a file run by `kpp test`: also calls its functions named test_* */
int run_test_file(interpreter &in, std::string const &path);

} // namespace kpp::cli
