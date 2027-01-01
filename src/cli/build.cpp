/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include <cstdint>
#include <cstring>
#include <deque>
#include <fstream>
#include <iterator>

#include "cli.hpp"
#include "kpp/lexer.hpp"
#include "kpp/parser.hpp"

/*
 * `kpp build` copies this executable and writes the source files in the end of it:
 *
 *     main\0, count, (name, source)..., count, (importer, name, module)..., size, magic
 *
 * All the numbers and the sizes of the strings have 8 bytes.
 */

namespace kpp::cli
{

static constexpr char magic[9] = "KPPBNDL1";

static void put(std::string &out, std::uint64_t n)
{
    out.append(reinterpret_cast<char const *>(&n), sizeof n);
}
static void put(std::string &out, std::string const &s)
{
    put(out, static_cast<std::uint64_t>(s.size()));
    out += s;
}

struct reader
{
    std::string const &data;
    std::size_t pos = 0;

    std::uint64_t number()
    {
        std::uint64_t n = 0;
        if (data.size() - pos < sizeof n)
            panic("this executable is damaged");
        std::memcpy(&n, data.data() + pos, sizeof n);
        pos += sizeof n;
        return n;
    }
    std::string text()
    {
        auto const size = number();
        if (data.size() - pos < size)
            panic("this executable is damaged");
        pos += size;
        return data.substr(pos - size, size);
    }
};

std::optional<bundle_file> load_bundle()
{
    std::ifstream file{executable_path(), std::ios::binary | std::ios::ate};
    auto const size = static_cast<std::streamoff>(file.tellg());
    if (!file || size < 16)
        return {};
    char end[16];
    file.seekg(size - 16);
    file.read(end, sizeof end);
    if (!file || std::memcmp(end + 8, magic, 8) != 0)
        return {};
    std::uint64_t length = 0;
    std::memcpy(&length, end, sizeof length);
    if (length > static_cast<std::uint64_t>(size) - 16)
        return {};
    std::string data(length, '\0');
    file.seekg(size - 16 - static_cast<std::streamoff>(length));
    file.read(data.data(), static_cast<std::streamsize>(length));

    bundle_file out;
    reader r{data};
    out.main = r.text();
    for (auto n = r.number(); n > 0; --n)
    {
        auto name = r.text();
        out.files.sources[name] = r.text();
    }
    for (auto n = r.number(); n > 0; --n)
    {
        auto importer = r.text();
        auto name = r.text();
        out.files.imports[{importer, name}] = r.text();
    }
    return out;
}

/** all the @import("literal") */
static void find_imports(ast::expr const &e, std::vector<std::string> &out)
{
    if (auto *d = dynamic_cast<ast::directive_expr const *>(&e); d && d->name == "import")
    {
        auto *name = d->args.empty() ? nullptr
                                     : dynamic_cast<ast::literal_expr<std::string> const *>(
                                           d->args[0].value.get());
        if (name)
            out.push_back(name->val);
        else
            std::fprintf(stderr,
                         "warning: %s: only @import with a literal name can be included\n",
                         e.pos.to_string().c_str());
    }
    for (auto const *c : e.nodes())
        if (c)
            find_imports(*c, out);
}

int command_build(arguments const &args)
{
    std::string input, output;
    for (std::size_t i = 0; i < args.size(); ++i)
        if (args[i] == "-o")
            output = option_value(args, i);
        else if (input.empty() && !args[i].starts_with('-'))
            input = args[i];
        else
            throw usage_error{"unexpected argument: " + args[i]};
    if (input.empty())
        throw usage_error{"kpp build needs a file"};
    if (output.empty())
        output = std::filesystem::path{input}.stem().string();
    if (std::filesystem::is_directory(output))
        panic("{} is a folder, choose another name with -o", output);

    /** names without the folders of this machine */
    interpreter in;
    std::map<std::string, std::string> names; // real path -> name in the bundle
    bundle_file out;
    std::deque<std::string> pending;
    auto add = [&](std::string const &path)
    {
        auto [it, inserted] = names.try_emplace(path);
        if (inserted)
        {
            auto name = std::filesystem::path{path}.filename().string();
            for (int n = 2; out.files.sources.contains(name); ++n)
                name = std::to_string(n) + "/" + std::filesystem::path{path}.filename().string();
            it->second = name;
            out.files.sources[name] = read_source(path);
            pending.push_back(path);
        }
        return it->second;
    };
    out.main = add(std::filesystem::canonical(input).string());
    while (!pending.empty())
    {
        auto const path = pending.front();
        pending.pop_front();
        file_data source{path, read_source(path)};
        lexer{}.tokenize(&source);
        auto const program = parser{}.parse(source);
        std::vector<std::string> imports;
        for (auto const &e : program.body)
            find_imports(*e, imports);
        for (auto const &name : imports)
        {
            auto found = in.find_module(path, name);
            if (!found)
                panic("{}: module {} not found", path, name);
            out.files.imports[{names[path], name}] = add(*found);
        }
    }

    std::string data;
    put(data, out.main);
    put(data, static_cast<std::uint64_t>(out.files.sources.size()));
    for (auto const &[name, source] : out.files.sources)
    {
        put(data, name);
        put(data, source);
    }
    put(data, static_cast<std::uint64_t>(out.files.imports.size()));
    for (auto const &[key, module] : out.files.imports)
    {
        put(data, key.first);
        put(data, key.second);
        put(data, module);
    }

    /** written in another file first, because the output may be running */
    auto const temporary = output + ".tmp";
    {
        std::ifstream self{executable_path(), std::ios::binary};
        std::ofstream file{temporary, std::ios::binary};
        std::string exe{std::istreambuf_iterator<char>{self}, {}};
        if (auto old = load_bundle())
            panic("this program was made by kpp build, and can't build others");
        put(data, static_cast<std::uint64_t>(data.size()));
        data.append(magic, 8);
        file << exe << data;
        file.close();
        if (!self || !file)
            panic("can't write {}", temporary);
    }
    using std::filesystem::perms;
    std::filesystem::permissions(temporary,
                                 perms::owner_all | perms::group_read | perms::group_exec |
                                     perms::others_read | perms::others_exec);
    std::filesystem::rename(temporary, output);
    std::printf("%s (%zu file%s)\n",
                output.c_str(),
                out.files.sources.size(),
                out.files.sources.size() == 1 ? "" : "s");
    return 0;
}

} // namespace kpp::cli
