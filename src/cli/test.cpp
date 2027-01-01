/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include "cli.hpp"

extern char **environ;

namespace kpp::cli
{

int run_test_file(interpreter &in, std::string const &path)
{
    in.run_file(path);
    for (auto const &name : in.list_globals())
    {
        auto v = in.get_global(name);
        if (name.starts_with("test_") && v && v->kind() == object_kind::function)
            in.call(v, {});
    }
    return 0;
}

struct test_run
{
    std::string path;
    std::string output;
    int status = 0;
    double seconds = 0;
};

/** in another process, so a crash in C code only loses that file */
static void run(test_run &t)
{
    auto const start = std::chrono::steady_clock::now();
    int fds[2];
    if (pipe(fds) != 0)
        panic("can't create a pipe");
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, fds[1], STDOUT_FILENO);
    posix_spawn_file_actions_adddup2(&actions, fds[1], STDERR_FILENO);
    posix_spawn_file_actions_addclose(&actions, fds[0]);
    posix_spawn_file_actions_addclose(&actions, fds[1]);

    auto exe = executable_path().string();
    std::string command = "__test-file";
    char *argv[] = {exe.data(), command.data(), t.path.data(), nullptr};
    pid_t pid = 0;
    int const error = posix_spawn(&pid, exe.c_str(), &actions, nullptr, argv, environ);
    posix_spawn_file_actions_destroy(&actions);
    close(fds[1]);
    if (error != 0)
    {
        close(fds[0]);
        panic("can't run {}", exe);
    }
    char buf[4096];
    for (ssize_t n; (n = read(fds[0], buf, sizeof buf)) > 0;)
        t.output.append(buf, static_cast<std::size_t>(n));
    close(fds[0]);
    waitpid(pid, &t.status, 0);
    t.seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

int command_test(arguments const &args)
{
    std::vector<test_run> tests;
    auto paths = args;
    if (paths.empty())
        paths.push_back(std::filesystem::is_directory("tests") ? "tests" : ".");
    for (auto const &path : paths)
    {
        auto files = find_sources(path, true);
        auto is_test = [](std::filesystem::path const &p)
        {
            auto const name = p.stem().string();
            return name.starts_with("test_") || name.ends_with("_test");
        };
        /** when nothing has test in its name, everything directly in the folder is a test */
        if (std::filesystem::is_directory(path))
        {
            if (std::any_of(files.begin(), files.end(), is_test))
                std::erase_if(files,
                              [&](auto const &f)
                              {
                                  return !is_test(f);
                              });
            else
                files = find_sources(path, false);
        }
        for (auto const &f : files)
            tests.push_back({f.string(), "", 0, 0});
    }
    if (tests.empty())
        panic("no tests found");

    std::size_t failed = 0;
    for (auto &t : tests)
    {
        run(t);
        bool const ok = WIFEXITED(t.status) && WEXITSTATUS(t.status) == 0;
        failed += !ok;
        std::printf("%s %s (%.2fs)\n", ok ? "ok  " : "FAIL", t.path.c_str(), t.seconds);
        if (ok)
            continue;
        std::fputs(t.output.c_str(), stdout);
        if (WIFSIGNALED(t.status))
            std::printf("killed by %s\n", strsignal(WTERMSIG(t.status)));
    }
    std::printf("\n%zu passed, %zu failed\n", tests.size() - failed, failed);
    return failed ? 1 : 0;
}

} // namespace kpp::cli
