/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include <algorithm>
#include <map>
#include <set>

#include "cli.hpp"
#include "kpp/lexer.hpp"
#include "kpp/parser.hpp"

namespace kpp::cli
{

using tk = token::kind;

/** what the source means, to be sure that it's still the same after formatting */
static std::string fingerprint(std::string const &source, std::string const &name)
{
    file_data fd{name, source};
    lexer{}.tokenize(&fd);
    auto const program = parser{}.parse(fd);
    std::string out;
    for (auto const &t : fd.tokens)
        if (t.get_value() != "do" && t.get_value() != "then")
            out += t.get_value() + "\n";
    for (auto const &e : program.body)
        e->print_tree(out, "", true);
    return out;
}

struct formatter
{
    formatter(std::string const &source, std::string const &name)
        : fd{name, source}
    {
        lexer{}.tokenize(&fd);
        parser p;
        p.record = &layout;
        p.parse(fd);
    }

    std::string run()
    {
        find_groups();
        auto const lines = split_lines();
        find_protected(lines.size());

        /** first token of each line */
        std::vector<std::size_t> first(lines.size() + 2, none);
        for (std::size_t i = fd.tokens.size(); i-- > 0;)
            if (fd.tokens[i].get_kind() != tk::eof)
                first[fd.tokens[i].get_line()] = i;

        std::set<std::size_t> const statements{layout.statements.begin(),
                                               layout.statements.end()};
        std::set<std::size_t> const optional{layout.optional_do.begin(),
                                             layout.optional_do.end()};
        indents.assign(lines.size() + 2, 0);

        std::string out;
        std::size_t blank = 0;
        for (std::size_t n = 1; n <= lines.size(); ++n)
        {
            auto const &line = lines[n - 1];
            if (is_protected[n])
            {
                out += line + "\n";
                blank = 0;
                continue;
            }
            auto const from = line.find_first_not_of(" \t\r");
            if (from == std::string::npos)
            {
                if (++blank <= 1 && !out.empty())
                    out += "\n";
                continue;
            }

            std::size_t t = first[n];
            bool const comment = t == none;
            if (comment)
                for (auto next = n; next < first.size() && t == none; ++next)
                    t = first[next];
            indents[n] = indent(t, comment, statements);

            auto text = line.substr(from);
            if (!comment)
                text = remove_do(n, from, text, optional);
            /** a line that only had a `do` */
            if (text.empty())
                continue;
            blank = 0;
            out += std::string(indents[n] * 2, ' ') + text;
            if (!is_protected[n + 1])
                while (out.back() == ' ' || out.back() == '\t' || out.back() == '\r')
                    out.pop_back();
            out += "\n";
        }
        while (out.size() > 1 && out.ends_with("\n\n"))
            out.pop_back();
        return out;
    }

private:
    static constexpr auto none = static_cast<std::size_t>(-1);

    struct group
    {
        std::size_t header;
        std::size_t open;
        std::size_t close;
        bool is_block;
    };

    file_data fd;
    parser::layout layout;
    std::vector<group> groups;
    std::vector<std::size_t> indents;
    std::vector<bool> is_protected;

    void find_groups()
    {
        for (auto const &b : layout.blocks)
            groups.push_back({b.header, b.open, b.close, true});
        std::vector<std::size_t> stack;
        for (std::size_t i = 0; i < fd.tokens.size(); ++i)
            switch (fd.tokens[i].get_kind())
            {
            case tk::open_paren:
            case tk::open_bracket:
                stack.push_back(i);
                break;
            case tk::close_paren:
            case tk::close_bracket:
                groups.push_back({stack.back(), stack.back(), i, false});
                stack.pop_back();
                break;
            default:
                break;
            }
        /** the last one that contains a token is the innermost */
        std::stable_sort(groups.begin(),
                         groups.end(),
                         [](group const &a, group const &b)
                         {
                             return a.open < b.open;
                         });
    }

    std::vector<std::string> split_lines() const
    {
        std::vector<std::string> lines{""};
        for (char c : fd.content)
            if (c == '\n')
                lines.emplace_back();
            else
                lines.back() += c;
        if (lines.back().empty())
            lines.pop_back();
        return lines;
    }

    /** the lines that start inside of a string or a comment can't be touched */
    void find_protected(std::size_t count)
    {
        is_protected.assign(count + 3, false);
        auto const &s = fd.content;
        std::size_t line = 1;
        auto next_line = [&](bool inside)
        {
            if (++line < is_protected.size())
                is_protected[line] = inside;
        };
        for (std::size_t i = 0; i < s.size(); ++i)
        {
            if (s[i] == '\n')
                next_line(false);
            else if (s[i] == '"')
            {
                for (++i; i < s.size() && s[i] != '"'; ++i)
                {
                    if (s[i] == '\\')
                        ++i;
                    if (i < s.size() && s[i] == '\n')
                        next_line(true);
                }
            }
            else if (s[i] == '/' && i + 1 < s.size() && s[i + 1] == '/')
            {
                while (i + 1 < s.size() && s[i + 1] != '\n')
                    ++i;
            }
            else if (s[i] == '/' && i + 1 < s.size() && s[i + 1] == '*')
            {
                for (i += 2; i < s.size() && !(s[i - 1] == '*' && s[i] == '/' ); ++i)
                    if (s[i] == '\n')
                        next_line(true);
            }
        }
    }

    std::size_t line_of(std::size_t token) const
    {
        return fd.tokens[token].get_line();
    }

    std::size_t indent(std::size_t t, bool comment, std::set<std::size_t> const &statements) const
    {
        if (t == none) // comments in the end of the file
            return 0;
        group const *inner = nullptr;
        for (auto const &g : groups)
        {
            if (g.open >= t)
                break;
            /** comments before `end` belong to the block */
            if (g.close > t || (g.close == t && comment))
                inner = &g;
            else if (g.close == t)
                return indents[line_of(g.header)];
        }
        std::size_t const base = inner ? indents[line_of(inner->header)] + 1 : 0;
        if (comment || (inner && !inner->is_block) || statements.contains(t))
            return base;
        /** the `{` of a block in its own line */
        for (auto const &g : groups)
            if (g.is_block && g.open == t)
                return indents[line_of(g.header)];
        if (t > 0 && fd.tokens[t - 1].get_kind() == tk::directive)
            return base;
        return base + 1; // the statement started in another line
    }

    std::string remove_do(std::size_t line,
                          std::size_t from,
                          std::string text,
                          std::set<std::size_t> const &optional) const
    {
        /** from right to left, so the columns are still right */
        for (auto it = optional.rbegin(); it != optional.rend(); ++it)
        {
            auto const i = *it;
            auto const &t = fd.tokens[i];
            if (t.get_line() != line || t.get_column() < from + 1)
                continue;
            auto at = t.get_column() - 1 - from;
            if (text.compare(at, 2, "do") != 0)
                continue;
            bool const last = fd.tokens[i + 1].get_line() != line;
            auto const before = i ? fd.tokens[i - 1].get_kind() : tk::eof;
            if (last || before == tk::close_paren || before == tk::keyword)
            {
                text.erase(at, 2);
                if (at < text.size() && text[at] == ' ')
                    text.erase(at, 1);
            }
            else
                text.replace(at, 2, "then");
        }
        return text;
    }
};

std::string format_source(std::string const &source, std::string const &name)
{
    auto out = formatter{source, name}.run();
    if (fingerprint(out, name) != fingerprint(source, name))
        panic("{}: can't format it without changing its meaning (this is a bug in kpp fmt)", name);
    return out;
}

} // namespace kpp::cli
