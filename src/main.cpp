/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Copyright (C) 2026 Aquiles Trindade
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <https://www.gnu.org/licenses/>.
 */

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <print>
#include <string>
#include <vector>

#include "kpp/ast.hpp"
#include "kpp/error.hpp"
#include "kpp/interpreter.hpp"
#include "kpp/lexer.hpp"
#include "kpp/parser.hpp"

#define PRAGMA(x) _Pragma(#x)
#define _BuiltinAPI                                                                                \
    PRAGMA(GCC warning "Built-ins is a temporary fix cause import aren't implemented, so they "    \
                       "MUST be removed soon.")

static bool g_dump = false;

_BuiltinAPI static const char g_builtins[] = {
#embed "../builtin/pointer.kpp"
    ,
#embed "../builtin/array.kpp"
    ,
    0x00};

_BuiltinAPI static kpp::ast::program parse_builtin_program(void)
{
    kpp::file_data fd{
        "__builtin",
        g_builtins,
    };

    kpp::lexer l;
    l.tokenize(&fd);

    kpp::parser p;
    return p.parse(fd);
}

static kpp::ast::program parse_user_program(std::filesystem::path &file_dir,
                                            std::string const &file_content)
{
    kpp::file_data fd{file_dir, file_content};

    kpp::lexer l;
    l.tokenize(&fd);

    kpp::parser p{};
    return p.parse(fd);
}

template <typename... Programs>
static kpp::ast::program merge_programs(kpp::ast::program &first, Programs &...programs)
{
    std::vector<kpp::ast::expr_ref<kpp::ast::expr>> res;
    auto append = [&](kpp::ast::program &prog)
    {
        res.insert(res.end(),
                   std::make_move_iterator(prog.body.begin()),
                   std::make_move_iterator(prog.body.end()));
    };
    append(first);
    (append(programs), ...);
    return {std::move(res)};
}

static void compile(std::string const &name)
{
    namespace fs = std::filesystem;
    if (!fs::exists(fs::current_path() / name))
        panic("provided file {} not exists!", name);

    auto filedir = fs::current_path() / name;

    std::ifstream ifs{filedir, std::ios::in};
    if (!ifs.is_open())
        panic("cannot open file {}", filedir.string());

    std::string file_content, line;
    while (std::getline(ifs, line))
        file_content.append(line + '\n');

    _BuiltinAPI auto builtin_program = parse_builtin_program();

    auto user_program = parse_user_program(filedir, file_content);
    auto program = merge_programs(builtin_program, user_program);

    if (g_dump)
    {
        // std::println("tokens: ");
        // for (auto &token : fd.tokens)
        //     std::println("{}", token);

        std::println("expressions: ");
        for (auto &expr : program.body)
            std::println("{}", *expr);

        std::exit(0);
    }

    kpp::interpreter i{};
    auto ret = i.eval(std::move(program));
    (void)ret;
}

int main(int argc, char **argv)
{
    if (argc <= 1)
        panic("you must provide at least one argument");

    std::vector<std::string> files;

    for (auto i{1}; i < argc; i++)
    {
        auto value = std::string{argv[i]};
        if (value.starts_with('-'))
        {
            value.erase(0, 1);
            if (value == "d" || value == "dump")
                g_dump = true;
        }
        else
            files.push_back(argv[i]);
    }
    for (auto &file : files)
    {
        if (files.size() > 1)
            std::println("{}:", file);
        compile(file);
    }
    return 0;
}
