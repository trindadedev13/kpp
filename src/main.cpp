/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <unistd.h>

#if defined(__APPLE__)
#    include <mach-o/dyld.h>
#endif

#include "cli/cli.hpp"
#include "kpp.h"
#include "jit/jit.hpp"
#include "kpp/ffi/marshal.hpp"
#include "kpp/ffi/objc.hpp"
#include "kpp/lexer.hpp"
#include "kpp/parser.hpp"

namespace fs = std::filesystem;

namespace kpp::cli
{

static char const help_text[] = R"(Kilate++ )" KPP_VERSION R"(

usage: kpp <file.kpp> [args...]      run a program; `args` has the arguments
       kpp <command> [options]

commands:
  run <file> [args...]               the same as kpp <file>
  eval <code>                        run code from the command line (also -e)
  repl                               interactive mode, the default without arguments
  check <files...>                   look for syntax errors without running
  test [files or folders...]         run tests: *_test.kpp, test_*.kpp, or the whole folder
  fmt [--check] <files...>           fix the indentation, and remove the old `do`
  new <name>                         create a project
  build <file> [-o output]           make an executable with the program and its modules
  bindgen <header.h> [--lib name] [-o file] [-I... -D...]
                                     declarations of a C library, to use without the header
  ast <file>                         show the syntax tree (also -d, --dump)
  bytecode <file>                    show the instructions of the virtual machine
  tokens <file>                      show the tokens
  info                               version, platform and folders
  help, version                      also -h, --help, -v, --version

options before the file:
  -I <folder>                        another folder to search modules and libraries

environment:
  KPP_PATH                           more folders for modules, separated by ':'
  CC, CXX                            compiler used by @cinclude to read headers
  KPP_JIT                            0 only uses the virtual machine, 1 turns everything into
                                     machine code in the first time
)";

std::string read_source(fs::path const &path)
{
    if (path == "-")
        return {std::istreambuf_iterator<char>{std::cin}, {}};
    std::ifstream file{path, std::ios::binary};
    if (!file || fs::is_directory(path))
        panic("cannot open file {}", path.string());
    return {std::istreambuf_iterator<char>{file}, {}};
}

void write_source(fs::path const &path, std::string const &text)
{
    std::ofstream file{path, std::ios::binary};
    file << text;
    file.close();
    if (!file)
        panic("can't write {}", path.string());
}

std::vector<fs::path> find_sources(std::string const &path, bool recursive)
{
    if (!fs::is_directory(path))
    {
        if (!fs::exists(path))
            panic("{} doesn't exist", path);
        return {path};
    }
    std::vector<fs::path> out;
    auto add = [&](fs::directory_entry const &e)
    {
        if (e.is_regular_file() && e.path().extension() == ".kpp")
            out.push_back(e.path());
    };
    if (recursive)
        for (auto const &e : fs::recursive_directory_iterator{path})
            add(e);
    else
        for (auto const &e : fs::directory_iterator{path})
            add(e);
    std::sort(out.begin(), out.end());
    return out;
}

fs::path executable_path()
{
#if defined(__APPLE__)
    char buf[PATH_MAX];
    std::uint32_t size = sizeof buf;
    if (_NSGetExecutablePath(buf, &size) == 0)
        return fs::canonical(buf);
    return {};
#else
    std::error_code error;
    return fs::read_symlink("/proc/self/exe", error);
#endif
}

std::string option_value(arguments const &args, std::size_t &i)
{
    if (i + 1 >= args.size())
        throw usage_error{args[i] + " needs a value"};
    return args[++i];
}

static std::vector<fs::path> search_paths()
{
    std::vector<fs::path> out;
    if (char const *env = std::getenv("KPP_PATH"))
    {
        std::string path;
        for (char c : std::string{env} + ":")
            if (c != ':')
                path += c;
            else if (!path.empty())
                out.emplace_back(std::exchange(path, ""));
    }
    /** c/stdlib and others, where `make install` leaves them */
    if (auto exe = executable_path(); !exe.empty())
        out.push_back(exe.parent_path().parent_path() / "share" / "kpp");
    return out;
}

static file_data tokenize(std::string const &path)
{
    file_data fd{path, read_source(path)};
    lexer{}.tokenize(&fd);
    return fd;
}

static void need_files(arguments const &args, char const *command)
{
    if (args.empty())
        throw usage_error{std::string{"kpp "} + command + " needs a file"};
}

static int command_ast(arguments const &args)
{
    need_files(args, "ast");
    for (auto const &path : args)
    {
        auto const fd = tokenize(path);
        auto const program = parser{}.parse(fd);
        std::string out;
        for (auto const &e : program.body)
            e->print_tree(out, "", true);
        std::fputs(out.c_str(), stdout);
    }
    return 0;
}

static int command_bytecode(arguments const &args)
{
    need_files(args, "bytecode");
    for (auto const &path : args)
    {
        auto const fd = tokenize(path);
        auto const program = parser{}.parse(fd);
        std::fputs(bytecode::disassemble(*bytecode::compile(program)).c_str(), stdout);
    }
    return 0;
}

static int command_tokens(arguments const &args)
{
    need_files(args, "tokens");
    for (auto const &path : args)
        for (auto const &t : tokenize(path).tokens)
            std::puts(std::format("{}", t).c_str());
    return 0;
}

static int command_check(arguments const &args)
{
    need_files(args, "check");
    int failed = 0;
    for (auto const &arg : args)
        for (auto const &path : find_sources(arg, true))
            try
            {
                auto const fd = tokenize(path.string());
                bytecode::compile(parser{}.parse(fd));
            }
            catch (script_error const &e)
            {
                std::fprintf(stderr, "%s\n", e.describe().c_str());
                failed = 1;
            }
    return failed;
}

static int command_format(arguments args)
{
    bool const check = std::erase(args, "--check") > 0;
    need_files(args, "fmt");
    int changed = 0;
    for (auto const &arg : args)
    {
        if (arg == "-")
        {
            auto const text = format_source(read_source(arg), "<stdin>");
            std::fwrite(text.data(), 1, text.size(), stdout);
            continue;
        }
        for (auto const &path : find_sources(arg, true))
        {
            auto const source = read_source(path);
            auto const text = format_source(source, path.string());
            if (text == source)
                continue;
            changed = 1;
            std::puts(path.string().c_str());
            if (!check)
                write_source(path, text);
        }
    }
    return check ? changed : 0;
}

static int command_new(arguments const &args)
{
    if (args.size() != 1)
        throw usage_error{"kpp new needs a name"};
    fs::path const dir{args[0]};
    if (fs::exists(dir))
        panic("{} already exists", dir.string());
    auto const name = dir.filename().string();
    fs::create_directories(dir / "tests");
    write_source(dir / "main.kpp",
                 "let greeting = @import(\"greeting\")\n\n"
                 "println(greeting::hello(\"" + name + "\"))\n");
    write_source(dir / "greeting.kpp",
                 "work hello(name)\n  \"Hello, {}!\".format(name)\nend\n");
    write_source(dir / "tests" / "greeting_test.kpp",
                 "let greeting = @import(\"../greeting\")\n\n"
                 "work test_hello()\n"
                 "  assert_eq(greeting::hello(\"kpp\"), \"Hello, kpp!\")\nend\n");
    std::printf("created %s\n\n  cd %s\n  kpp main.kpp\n  kpp test\n",
                dir.string().c_str(),
                dir.string().c_str());
    return 0;
}

static int command_info()
{
#if defined(KPP_ABI_X86_64)
    auto const *abi = "x86-64 System V";
#elif defined(KPP_ABI_AARCH64)
    auto const *abi = "AArch64";
#else
    auto const *abi = "none, C functions can't be called in this platform";
#endif
    std::printf("version     %s\nexecutable  %s\nC calls     %s\nlibraries   C%s%s\nJIT         %s\n"
                "modules    ",
                KPP_VERSION,
                executable_path().c_str(),
                abi,
                ffi::has_cpp() ? ", C++" : "",
                objc::is_built() ? ", Objective-C" : "",
                jit::name() ? jit::name() : "no");
    for (auto const &p : search_paths())
        std::printf(" %s", p.c_str());
    std::puts("");
    return 0;
}

static void set_args(interpreter &in, arguments const &args)
{
    args_t values;
    for (auto const &a : args)
        values.push_back(obj::string(a));
    in.set_global("args", obj::array(std::move(values)));
}

static arguments rest(arguments const &args, std::size_t from)
{
    return {args.begin() + static_cast<std::ptrdiff_t>(std::min(from, args.size())), args.end()};
}

static int run_file(interpreter &in, std::string path, arguments const &args)
{
    if (path != "-" && !fs::exists(path) && fs::exists(path + ".kpp"))
        path += ".kpp";
    set_args(in, args);
    if (path == "-")
        in.eval(read_source(path), "<stdin>");
    else
        in.run_file(path);
    return 0;
}

static int dispatch(arguments args)
{
    /** a program made by `kpp build` only runs itself */
    if (auto bundle = load_bundle())
    {
        interpreter in;
        in.bundled = std::move(bundle->files);
        if (auto exe = executable_path(); !exe.empty())
            in.search_paths.push_back(exe.parent_path());
        set_args(in, args);
        in.run_bundle(bundle->main);
        return 0;
    }

    auto paths = search_paths();
    while (args.size() >= 2 && args[0] == "-I")
    {
        paths.insert(paths.begin(), args[1]);
        args.erase(args.begin(), args.begin() + 2);
    }
    auto const command = args.empty() ? std::string{"repl"} : args[0];
    auto const others = rest(args, 1);

    if (command == "help" || command == "-h" || command == "--help")
        return std::fputs(help_text, stdout), 0;
    if (command == "version" || command == "-v" || command == "--version")
        return std::puts("kpp " KPP_VERSION), 0;
    if (command == "info")
        return command_info();
    if (command == "check")
        return command_check(others);
    if (command == "ast" || command == "-d" || command == "--dump" || command == "-dump")
        return command_ast(others);
    if (command == "bytecode")
        return command_bytecode(others);
    if (command == "tokens")
        return command_tokens(others);
    if (command == "fmt")
        return command_format(others);
    if (command == "new")
        return command_new(others);
    if (command == "build")
        return command_build(others);
    if (command == "bindgen")
        return command_bindgen(others);
    if (command == "test")
        return command_test(others);

    interpreter in;
    in.search_paths = paths;
    if (command == "repl")
        return command_repl(in);
    if (command == "__test-file")
    {
        need_files(others, "test");
        return run_test_file(in, others[0]);
    }
    if (command == "eval" || command == "-e")
    {
        if (others.empty())
            throw usage_error{"kpp eval needs the code"};
        set_args(in, rest(others, 1));
        in.eval(others[0], "<eval>");
        return 0;
    }
    if (command == "run")
    {
        need_files(others, "run");
        return run_file(in, others[0], rest(others, 1));
    }
    if (command.starts_with("-") && command != "-")
        throw usage_error{"unknown option " + command};
    if (!fs::exists(command) && !fs::exists(command + ".kpp") && command != "-" &&
        command.find_first_of("./") == std::string::npos)
        throw usage_error{"unknown command or file: " + command};
    return run_file(in, command, others);
}

static int guarded(arguments args)
{
    try
    {
        return dispatch(std::move(args));
    }
    catch (exit_request const &e)
    {
        return e.code;
    }
    catch (usage_error const &e)
    {
        std::fflush(stdout);
        std::fprintf(stderr, "%s\nsee kpp help\n", e.message.c_str());
        return 2;
    }
    catch (script_error const &e)
    {
        std::fflush(stdout);
        std::fprintf(stderr, "%s\n", e.describe().c_str());
        return 1;
    }
    catch (std::exception const &e)
    {
        std::fflush(stdout);
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
}

} // namespace kpp::cli

int main(int argc, char **argv)
{
    int const code = kpp::cli::guarded({argv + 1, argv + std::max(argc, 1)});
    std::fflush(stdout);
    return code;
}
