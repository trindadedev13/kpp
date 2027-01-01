/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include <cstdio>
#include <iostream>
#include <iterator>

#include "kpp/interpreter.hpp"

using namespace kpp;

static char const usage[] = "usage: kpp [-I folder]... <file.kpp> [args...]\n"
                            "       kpp [-I folder]... -e <code> [args...]\n";

static int run(std::vector<std::string> args)
{
    interpreter in;
    while (args.size() >= 2 && args[0] == "-I")
    {
        in.search_paths.emplace_back(args[1]);
        args.erase(args.begin(), args.begin() + 2);
    }
    bool const is_code = !args.empty() && args[0] == "-e";
    if (args.size() < (is_code ? 2u : 1u))
        return std::fputs(usage, stderr), 2;

    args_t values;
    for (std::size_t i = is_code ? 2 : 1; i < args.size(); ++i)
        values.push_back(obj::string(args[i]));
    in.set_global("args", obj::array(std::move(values)));

    if (is_code)
        in.eval(args[1], "<eval>");
    else if (args[0] == "-")
        in.eval({std::istreambuf_iterator<char>{std::cin}, {}}, "<stdin>");
    else
        in.run_file(args[0]);
    return 0;
}

int main(int argc, char **argv)
{
    try
    {
        return run({argv + 1, argv + std::max(argc, 1)});
    }
    catch (exit_request const &e)
    {
        return e.code;
    }
    catch (script_error const &e)
    {
        std::fflush(stdout);
        std::fprintf(stderr, "%s\n", e.describe().c_str());
        return 1;
    }
}
