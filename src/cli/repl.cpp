/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include <cstdio>
#include <dlfcn.h>
#include <unistd.h>

#include "cli.hpp"

namespace kpp::cli
{

/** uses readline when it's installed, without depending on it */
struct line_reader
{
    line_reader()
    {
        if (!isatty(STDIN_FILENO))
            return;
        for (auto const *name : {"libreadline.so.8", "libreadline.so", "libedit.so.2",
                                 "libedit.dylib", "/usr/lib/libedit.dylib"})
            if (void *lib = dlopen(name, RTLD_LAZY | RTLD_LOCAL))
            {
                m_readline = reinterpret_cast<char *(*)(char const *)>(dlsym(lib, "readline"));
                m_add = reinterpret_cast<void (*)(char const *)>(dlsym(lib, "add_history"));
                if (m_readline)
                    return;
            }
    }

    bool read(char const *prompt, std::string &line)
    {
        if (m_readline)
        {
            char *text = m_readline(prompt);
            if (!text)
                return false;
            line = text;
            if (m_add && *text)
                m_add(text);
            std::free(text);
            return true;
        }
        if (isatty(STDIN_FILENO))
            std::fputs(prompt, stdout);
        std::fflush(stdout);
        line.clear();
        int c;
        while ((c = std::getchar()) != EOF && c != '\n')
            line += static_cast<char>(c);
        return c != EOF || !line.empty();
    }

private:
    char *(*m_readline)(char const *) = nullptr;
    void (*m_add)(char const *) = nullptr;
};

int command_repl(interpreter &in)
{
    line_reader reader;
    if (isatty(STDIN_FILENO))
        std::puts("Kilate++. exit() or Ctrl+D to leave; an open block continues in the next line.");

    std::string source, line;
    while (reader.read(source.empty() ? "kpp> " : "...> ", line))
    {
        source += line + "\n";
        try
        {
            auto v = in.eval(source, "<repl>");
            /** the definitions aren't interesting */
            if (v->kind() != object_kind::null && v->kind() != object_kind::function &&
                v->kind() != object_kind::type)
                std::puts((v->kind() == object_kind::string ? v->repr() : in.to_string(v)).c_str());
        }
        catch (syntax_error const &e)
        {
            /** an empty line gives up */
            if (e.incomplete && !line.empty())
                continue;
            std::puts(e.describe().c_str());
        }
        catch (script_error const &e)
        {
            std::puts(e.describe().c_str());
        }
        source.clear();
        std::fflush(stdout);
    }
    return 0;
}

} // namespace kpp::cli
