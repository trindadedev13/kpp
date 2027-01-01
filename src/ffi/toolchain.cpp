/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include "kpp/ffi/toolchain.hpp"

#include <cstdint>
#include <cstdlib>
#include <format>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include "kpp/error.hpp"

extern char **environ;

namespace kpp::ffi
{

/** runs a program without a shell, and returns what it printed */
static std::string run_program(std::vector<std::string> const &command, bool errors, int &status)
{
    int fds[2];
    if (pipe(fds) != 0)
        panic("can't create a pipe");
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, fds[1], errors ? STDERR_FILENO : STDOUT_FILENO);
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

std::vector<std::string> compilers(bool cpp)
{
    std::vector<std::string> out;
    if (char const *cc = std::getenv(cpp ? "CXX" : "CC"); cc && *cc)
        out.push_back(cc);
    for (auto const *name : {cpp ? "c++" : "cc", cpp ? "clang++" : "clang", cpp ? "g++" : "gcc"})
        out.push_back(name);
    return out;
}

std::string run_compiler(bool cpp, std::vector<std::string> const &args, bool errors, int &status)
{
    for (auto const &compiler : compilers(cpp))
    {
        std::vector<std::string> command{compiler};
        command.insert(command.end(), args.begin(), args.end());
        auto out = run_program(command, errors, status);
        if (status == 127 && out.empty())
            continue; // how some systems say that it wasn't found
        if (status != -1)
            return out;
    }
    panic("this needs a {} compiler, and none was found. Install one, or set {}",
          cpp ? "C++" : "C",
          cpp ? "CXX" : "CC");
}

std::string digest_of(std::string const &text)
{
    /** FNV-1a, twice */
    std::uint64_t a = 0xcbf29ce484222325u, b = 0x9ae16a3b2f90404fu;
    for (char c : text)
    {
        a = (a ^ static_cast<unsigned char>(c)) * 0x100000001b3u;
        b = (b ^ static_cast<unsigned char>(c)) * 0xc6a4a7935bd1e995u;
        b ^= b >> 47;
    }
    return std::format("{:016x}{:016x}", a, b);
}

} // namespace kpp::ffi
