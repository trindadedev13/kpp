/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#pragma once

#include <cstdint>
#include <format>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace kpp
{

struct object;

/** Where something is in the source code. `file` is interned, so it never dangles */
struct source_pos
{
    std::string const *file = nullptr;
    std::uint32_t line = 0;
    std::uint32_t column = 0;

    std::string to_string() const
    {
        if (!file)
            return "<native>";
        return std::format("{}:{}:{}", *file, line, column);
    }
};

/** Any error raised by a script or by the runtime. It can be caught with try/catch in the language,
 *  and with a normal C++ catch by programs embedding the interpreter. */
struct script_error : std::runtime_error
{
    explicit script_error(std::string const &message)
        : std::runtime_error{message}
    {
        if (capture_trace)
            capture_trace(*this);
    }

    /** `throw value`: any object can be thrown */
    script_error(std::string const &message, std::shared_ptr<object> value_)
        : script_error{message}
    {
        value = std::move(value_);
    }

    /** message + "  at file:line:col" lines */
    std::string describe() const
    {
        std::string out = std::string{"error: "} + what();
        for (auto const &line : trace)
            out += "\n    " + line;
        return out;
    }

    std::shared_ptr<object> value;
    std::vector<std::string> trace;

    /** set by the interpreter, so every error knows where it happened */
    static inline void (*capture_trace)(script_error &) = nullptr;
};

struct syntax_error : script_error
{
    syntax_error(std::string const &message, source_pos where, bool incomplete_ = false)
        : script_error{message},
          incomplete{incomplete_}
    {
        trace = {"at " + where.to_string()};
    }

    /** the source ended too early; the REPL uses it to ask for more lines */
    bool incomplete;
};

/** `exit(code)` */
struct exit_request
{
    int code;
};

template <typename... Args>
[[noreturn]] void panic(std::format_string<Args...> fmt, Args &&...args)
{
    throw script_error{std::format(fmt, std::forward<Args>(args)...)};
}

} // namespace kpp
