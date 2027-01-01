/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include <algorithm>
#include <cctype>
#include <format>

#include "helpers.hpp"

namespace kpp::builtins
{

static std::vector<std::string> split(std::string const &s, std::string const &by)
{
    std::vector<std::string> out;
    std::size_t from = 0;
    for (std::size_t at; (at = s.find(by, from)) != std::string::npos; from = at + by.size())
        out.push_back(s.substr(from, at - from));
    out.push_back(s.substr(from));
    return out;
}

static std::string trim(std::string const &s)
{
    auto const from = s.find_first_not_of(" \t\r\n\v\f");
    if (from == std::string::npos)
        return "";
    return s.substr(from, s.find_last_not_of(" \t\r\n\v\f") - from + 1);
}

/** "{}" and "{:spec}", where spec is the one from std::format */
static std::string format(interpreter &in, std::string const &text, args_t const &args)
{
    std::string out;
    std::size_t next = 0;
    for (std::size_t i = 0; i < text.size(); ++i)
    {
        char const c = text[i];
        if ((c == '{' || c == '}') && i + 1 < text.size() && text[i + 1] == c)
        {
            out += c;
            ++i;
            continue;
        }
        if (c != '{')
        {
            out += c;
            continue;
        }
        auto const end = text.find('}', i);
        if (end == std::string::npos)
            panic("format: missing '}}' in \"{}\"", text);
        auto inside = text.substr(i + 1, end - i - 1);
        auto index = next;
        auto const colon = inside.find(':');
        auto const position = inside.substr(0, colon);
        if (!position.empty())
        {
            if (position.size() > 6 ||
                !std::all_of(position.begin(),
                             position.end(),
                             [](unsigned char ch)
                             {
                                 return std::isdigit(ch);
                             }))
                panic("format: invalid argument {{{}}}", inside);
            index = static_cast<std::size_t>(std::stoi(position));
        }
        else
            next++;
        if (index >= args.size())
            panic("format: missing the argument {}", index);

        auto const &v = args[index];
        if (colon == std::string::npos)
            out += in.to_string(v);
        else
        {
            auto const spec = "{" + inside.substr(colon) + "}";
            try
            {
                long long n = 0;
                if (v->is(object_kind::double_))
                {
                    auto const d = v->as_double();
                    out += std::vformat(spec, std::make_format_args(d));
                }
                else if (v->kind() != object_kind::boolean && obj::to_integer(v, n))
                {
                    /** {:.2f} with an integer */
                    double const real = static_cast<double>(n);
                    out += std::string_view{"aefgAEFG"}.find(spec[spec.size() - 2]) !=
                                   std::string_view::npos
                               ? std::vformat(spec, std::make_format_args(real))
                               : std::vformat(spec, std::make_format_args(n));
                }
                else
                {
                    auto const s = in.to_string(v);
                    out += std::vformat(spec, std::make_format_args(s));
                }
            }
            catch (std::format_error const &e)
            {
                panic("format: {} in {}", e.what(), spec);
            }
        }
        i = end;
    }
    return out;
}

void register_strings()
{
    auto *type = obj::types().string;
    type->convert = [](interpreter &in, object_ref const &, args_t const &args)
    {
        check_args("string", args, 0, 1);
        return obj::string(args.empty() ? "" : in.to_string(args[0]));
    };

    using text_fn =
        std::function<object_ref(interpreter &, std::string const &self, args_t const &args)>;
    auto def = [&](char const *name, std::size_t min, std::size_t max, text_fn fn)
    {
        type->define_method(name,
                            [=](interpreter &in, object_ref const &self, args_t const &args)
                            {
                                check_args(name, args, min, max);
                                return fn(in, self_as<obj::string_object>(self).value, args);
                            });
    };
    auto size = [](interpreter &, std::string const &s, args_t const &)
    {
        return obj::number(static_cast<long long>(s.size()));
    };
    def("get_len", 0, 0, size);
    def("size", 0, 0, size);

    type->define_method("at",
                        [](interpreter &in, object_ref const &self, args_t const &args)
                        {
                            check_args("at", args, 1, 1);
                            return in.get_index(self, args[0]);
                        });
    def("plus",
        1,
        1,
        [](interpreter &in, std::string const &s, args_t const &args)
        {
            return obj::string(s + in.to_string(args[0]));
        });
    def("times",
        1,
        1,
        [](interpreter &, std::string const &s, args_t const &args)
        {
            auto const count = std::max(integer_arg("times", args[0]), 0LL);
            if (count && s.size() > (std::size_t{1} << 31) / static_cast<std::size_t>(count))
                panic("the string is too big");
            std::string out;
            for (long long i = 0; i < count; ++i)
                out += s;
            return obj::string(out);
        });

    def("upper",
        0,
        0,
        [](interpreter &, std::string s, args_t const &)
        {
            std::transform(s.begin(),
                           s.end(),
                           s.begin(),
                           [](unsigned char c)
                           {
                               return static_cast<char>(c < 128 ? std::toupper(c) : c);
                           });
            return obj::string(s);
        });
    def("lower",
        0,
        0,
        [](interpreter &, std::string s, args_t const &)
        {
            std::transform(s.begin(),
                           s.end(),
                           s.begin(),
                           [](unsigned char c)
                           {
                               return static_cast<char>(c < 128 ? std::tolower(c) : c);
                           });
            return obj::string(s);
        });
    def("trim",
        0,
        0,
        [](interpreter &, std::string const &s, args_t const &)
        {
            return obj::string(trim(s));
        });
    def("split",
        0,
        1,
        [](interpreter &, std::string const &s, args_t const &args)
        {
            args_t out;
            if (args.empty())
            {
                /** by spaces */
                std::string word;
                for (char c : s + " ")
                    if (std::string_view{" \t\r\n"}.find(c) == std::string_view::npos)
                        word += c;
                    else if (!word.empty())
                        out.push_back(obj::string(std::exchange(word, "")));
                return obj::array(std::move(out));
            }
            auto const &by = string_arg("split", args[0]);
            if (by.empty())
                panic("split: the separator is empty, use chars()");
            for (auto &part : split(s, by))
                out.push_back(obj::string(std::move(part)));
            return obj::array(std::move(out));
        });
    def("contains",
        1,
        1,
        [](interpreter &, std::string const &s, args_t const &args)
        {
            return obj::boolean(s.find(string_arg("contains", args[0])) != std::string::npos);
        });
    def("starts_with",
        1,
        1,
        [](interpreter &, std::string const &s, args_t const &args)
        {
            return obj::boolean(s.starts_with(string_arg("starts_with", args[0])));
        });
    def("ends_with",
        1,
        1,
        [](interpreter &, std::string const &s, args_t const &args)
        {
            return obj::boolean(s.ends_with(string_arg("ends_with", args[0])));
        });
    def("index_of",
        1,
        1,
        [](interpreter &, std::string const &s, args_t const &args)
        {
            auto const at = s.find(string_arg("index_of", args[0]));
            return obj::number(at == std::string::npos ? -1 : static_cast<long long>(at));
        });
    def("replace",
        2,
        2,
        [](interpreter &, std::string const &s, args_t const &args)
        {
            auto const &from = string_arg("replace", args[0]);
            auto const &to = string_arg("replace", args[1]);
            if (from.empty())
                panic("replace: the text to replace is empty");
            std::string out;
            bool first = true;
            for (auto const &part : split(s, from))
            {
                if (!std::exchange(first, false))
                    out += to;
                out += part;
            }
            return obj::string(out);
        });
    def("slice",
        1,
        2,
        [](interpreter &, std::string const &s, args_t const &args)
        {
            auto const [from, to] = slice_args(args, s.size());
            return obj::string(s.substr(from, to - from));
        });
    def("to_int",
        0,
        1,
        [](interpreter &in, std::string const &s, args_t args)
        {
            args.insert(args.begin(), obj::string(s));
            return obj::types().int_->convert(in, nullptr, args);
        });
    def("to_double",
        0,
        0,
        [](interpreter &in, std::string const &s, args_t const &)
        {
            return obj::types().double_->convert(in, nullptr, {obj::string(s)});
        });
    def("format",
        0,
        SIZE_MAX,
        [](interpreter &in, std::string const &s, args_t const &args)
        {
            return obj::string(format(in, s, args));
        });
    def("bytes",
        0,
        0,
        [](interpreter &, std::string const &s, args_t const &)
        {
            args_t out;
            for (unsigned char c : s)
                out.push_back(obj::integer(c));
            return obj::array(std::move(out));
        });
    def("chars",
        0,
        0,
        [](interpreter &, std::string const &s, args_t const &)
        {
            /** a character starts in every byte that isn't 10xxxxxx */
            args_t out;
            for (std::size_t i = 0, from = 0; i < s.size(); ++i)
                if (i + 1 == s.size() || (static_cast<unsigned char>(s[i + 1]) & 0xC0) != 0x80)
                {
                    out.push_back(obj::string(s.substr(from, i + 1 - from)));
                    from = i + 1;
                }
            return obj::array(std::move(out));
        });
    def("ord",
        0,
        0,
        [](interpreter &, std::string const &s, args_t const &)
        {
            if (s.empty())
                panic("ord: the string is empty");
            return obj::integer(static_cast<unsigned char>(s[0]));
        });
}

} // namespace kpp::builtins
