/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>

#include "helpers.hpp"

namespace kpp::builtins
{

void register_math(interpreter &in);

/** C's stdout, so the order is right when C code prints too */
static void print(interpreter &in, args_t const &args, char const *end)
{
    std::string out;
    for (std::size_t i = 0; i < args.size(); ++i)
        out += (i ? " " : "") + in.to_string(args[i]);
    out += end;
    std::fwrite(out.data(), 1, out.size(), stdout);
}

void register_globals(interpreter &in)
{
    register_math(in);

    in.define_function("print",
                       [](interpreter &i, object_ref const &, args_t const &args)
                       {
                           print(i, args, "");
                           return obj::null();
                       });
    in.define_function("println",
                       [](interpreter &i, object_ref const &, args_t const &args)
                       {
                           print(i, args, "\n");
                           return obj::null();
                       });
    /** a line without the \n, or null in the end of the file */
    in.define_function("input",
                       [](interpreter &i, object_ref const &, args_t const &args)
                       {
                           print(i, args, "");
                           std::fflush(stdout);
                           std::string line;
                           int c = 0;
                           {
                               interpreter::unlock released{i};
                               while ((c = std::getc(stdin)) != EOF && c != '\n')
                                   line += static_cast<char>(c);
                           }
                           return c == EOF && line.empty() ? obj::null() : obj::string(line);
                       });
    in.define_function("len",
                       [](interpreter &i, object_ref const &, args_t const &args)
                       {
                           check_args("len", args, 1, 1);
                           return i.call_method(args[0], "size", {});
                       });
    in.define_function("type_of",
                       [](interpreter &, object_ref const &, args_t const &args)
                       {
                           check_args("type_of", args, 1, 1);
                           return args[0]->type()->shared_from_this();
                       });
    in.define_function("chr",
                       [](interpreter &, object_ref const &, args_t const &args)
                       {
                           check_args("chr", args, 1, 1);
                           return obj::string(std::string(
                               1, static_cast<char>(integer_arg("chr", args[0]))));
                       });
    in.define_function("assert",
                       [](interpreter &i, object_ref const &, args_t const &args)
                       {
                           check_args("assert", args, 1, 2);
                           if (!obj::is_true(args[0]))
                               panic("assertion failed{}{}",
                                     args.size() > 1 ? ": " : "",
                                     args.size() > 1 ? i.to_string(args[1]) : "");
                           return args[0];
                       });
    /** shows both values when they're different */
    in.define_function("assert_eq",
                       [](interpreter &i, object_ref const &, args_t const &args)
                       {
                           check_args("assert_eq", args, 2, 3);
                           auto show = [&](object_ref const &v)
                           {
                               return v->kind() == object_kind::string ? v->repr()
                                                                       : i.to_string(v);
                           };
                           if (!i.equals(args[0], args[1]))
                               panic("assertion failed{}{}: {} != {}",
                                     args.size() > 2 ? ": " : "",
                                     args.size() > 2 ? i.to_string(args[2]) : "",
                                     show(args[0]),
                                     show(args[1]));
                           return obj::null();
                       });
    in.define_function("exit",
                       [](interpreter &, object_ref const &, args_t const &args) -> object_ref
                       {
                           check_args("exit", args, 0, 1);
                           throw exit_request{
                               args.empty() ? 0
                                            : static_cast<int>(integer_arg("exit", args[0]))};
                       });
    /** seconds, only useful to measure time */
    in.define_function("clock",
                       [](interpreter &, object_ref const &, args_t const &args)
                       {
                           check_args("clock", args, 0, 0);
                           return obj::real(std::chrono::duration<double>(
                                                std::chrono::steady_clock::now().time_since_epoch())
                                                .count());
                       });
    in.define_function("getenv",
                       [](interpreter &, object_ref const &, args_t const &args)
                       {
                           check_args("getenv", args, 1, 1);
                           auto const *v = std::getenv(string_arg("getenv", args[0]).c_str());
                           return v ? obj::string(v) : obj::null();
                       });
    in.define_function("read_file",
                       [](interpreter &, object_ref const &, args_t const &args)
                       {
                           check_args("read_file", args, 1, 1);
                           auto const &path = string_arg("read_file", args[0]);
                           std::ifstream file{path, std::ios::binary};
                           if (!file || std::filesystem::is_directory(path))
                               panic("can't read the file {}", path);
                           return obj::string({std::istreambuf_iterator<char>{file}, {}});
                       });
    in.define_function("write_file",
                       [](interpreter &i, object_ref const &, args_t const &args)
                       {
                           check_args("write_file", args, 2, 2);
                           auto const &path = string_arg("write_file", args[0]);
                           auto const text = i.to_string(args[1]);
                           std::ofstream file{path, std::ios::binary};
                           file << text;
                           file.close();
                           if (!file)
                               panic("can't write the file {}", path);
                           return obj::null();
                       });
}

} // namespace kpp::builtins
