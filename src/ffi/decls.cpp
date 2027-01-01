/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include "kpp/ffi/decls.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <cstdlib>
#include <format>
#include <optional>
#include <unordered_map>
#include <unordered_set>

#include "kpp/error.hpp"

namespace kpp::ffi
{

struct c_token
{
    enum class kind
    {
        end,
        word,
        number,
        string,
        character,
        symbol
    } type = kind::end;
    std::string text;
    int line = 0;
    /** no space between it and the previous one, to recognize << and similar */
    bool glued = false;
};

static std::vector<c_token> tokenize_c(std::string const &src)
{
    std::vector<c_token> out;
    std::size_t i = 0;
    int line = 1;
    bool line_start = true;
    std::size_t last_end = std::string::npos;

    auto at = [&](std::size_t p)
    {
        return p < src.size() ? src[p] : '\0';
    };
    auto push = [&](c_token::kind kind, std::string text, std::size_t start)
    {
        out.push_back({kind, std::move(text), line, start == last_end});
        last_end = i;
    };

    while (i < src.size())
    {
        char c = src[i];
        if (c == '\n')
        {
            line++;
            line_start = true;
            i++;
            continue;
        }
        if (std::isspace(static_cast<unsigned char>(c)))
        {
            i++;
            continue;
        }
        if (c == '#' && line_start) // preprocessor
        {
            while (i < src.size() && (src[i] != '\n' || src[i - 1] == '\\'))
                line += src[i++] == '\n';
            continue;
        }
        line_start = false;
        if (c == '/' && at(i + 1) == '/')
        {
            while (i < src.size() && src[i] != '\n')
                i++;
            continue;
        }
        if (c == '/' && at(i + 1) == '*')
        {
            auto end = src.find("*/", i + 2);
            end = end == std::string::npos ? src.size() : end + 2;
            for (; i < end; ++i)
                line += src[i] == '\n';
            continue;
        }

        auto const start = i;
        if (std::isalpha(static_cast<unsigned char>(c)) || c == '_' || c == '$')
        {
            while (std::isalnum(static_cast<unsigned char>(at(i))) || at(i) == '_' || at(i) == '$')
                i++;
            push(c_token::kind::word, src.substr(start, i - start), start);
            continue;
        }
        if (std::isdigit(static_cast<unsigned char>(c)) ||
            (c == '.' && std::isdigit(static_cast<unsigned char>(at(i + 1)))))
        {
            while (std::isalnum(static_cast<unsigned char>(at(i))) || at(i) == '.' ||
                   ((at(i) == '+' || at(i) == '-') && std::strchr("eEpP", at(i - 1)) &&
                    !(src[start] == '0' && (at(start + 1) | 32) == 'x' && (at(i - 1) | 32) == 'e')))
                i++;
            push(c_token::kind::number, src.substr(start, i - start), start);
            continue;
        }
        if (c == '"' || c == '\'')
        {
            std::string text;
            i++;
            while (i < src.size() && src[i] != c)
            {
                if (src[i] != '\\')
                {
                    text += src[i++];
                    continue;
                }
                i++;
                char const e = at(i++);
                switch (e)
                {
                case 'n':
                    text += '\n';
                    break;
                case 't':
                    text += '\t';
                    break;
                case 'r':
                    text += '\r';
                    break;
                case 'a':
                    text += '\a';
                    break;
                case 'b':
                    text += '\b';
                    break;
                case 'f':
                    text += '\f';
                    break;
                case 'v':
                    text += '\v';
                    break;
                case 'x':
                {
                    char *end = nullptr;
                    text += static_cast<char>(std::strtol(src.c_str() + i, &end, 16));
                    i = static_cast<std::size_t>(end - src.c_str());
                    break;
                }
                default:
                    if (e >= '0' && e <= '7')
                    {
                        int v = e - '0';
                        for (int n = 0; n < 2 && at(i) >= '0' && at(i) <= '7'; ++n)
                            v = v * 8 + (at(i++) - '0');
                        text += static_cast<char>(v);
                    }
                    else
                        text += e;
                }
            }
            i++;
            push(c == '"' ? c_token::kind::string : c_token::kind::character,
                 std::move(text),
                 start);
            continue;
        }
        for (std::string_view sym : {"...", "::", "->"})
            if (src.compare(i, sym.size(), sym) == 0)
            {
                i += sym.size();
                push(c_token::kind::symbol, std::string{sym}, start);
                break;
            }
        if (i == start)
        {
            i++;
            push(c_token::kind::symbol, std::string(1, c), start);
        }
    }
    out.push_back({c_token::kind::end, "end of declarations", line, false});
    return out;
}

/** parser errors; in lenient mode they only skip one declaration */
struct decl_error
{
    std::string message;
};

using macro_map = std::unordered_map<std::string, std::vector<c_token>>;

struct decl_parser
{
    decl_parser(std::vector<c_token> tokens, parse_options options_, declarations &out_)
        : options{options_},
          out{out_},
          m_tokens{std::move(tokens)}
    {
    }

    parse_options options;
    declarations &out;
    macro_map const *macros = nullptr;
    int macro_depth = 0;

    void parse_all()
    {
        while (!at_end())
        {
            auto const start = m_pos;
            auto const scope = m_scope;
            try
            {
                if (is("}") && !m_blocks.empty())
                    close_block();
                else
                    parse_declaration();
            }
            catch (decl_error const &e)
            {
                if (!options.lenient)
                    panic("{} (line {} of the declarations)", e.message, current().line);
                m_scope = scope;
                m_pos = start;
                skip_declaration();
            }
        }
        if (!m_blocks.empty() && !options.lenient)
            panic("expected '}}' at the end of the declarations");
    }

    ctype_ref parse_single_type()
    {
        auto spec = parse_specifiers();
        auto d = parse_declarator(spec.type, spec.is_const);
        if (!at_end())
            fail("unexpected '" + current().text + "'");
        return d.type;
    }

    std::optional<const_value> evaluate_all()
    {
        try
        {
            if (at_end())
                return {};
            auto v = parse_constant();
            if (at_end())
                return v;
        }
        catch (decl_error const &)
        {
        }
        catch (script_error const &)
        {
        }
        return {};
    }

private:
    struct specifiers
    {
        ctype_ref type;
        bool is_const = false;
        bool is_typedef = false;
        bool is_static = false;
        bool is_virtual = false;
        bool is_friend = false;
    };

    struct declarator
    {
        std::string name;
        ctype_ref type;
        bool is_const = false;
        std::vector<std::optional<const_value>> defaults; // of the outermost function
        std::string operator_text;
        std::string asm_name;
    };

    struct open_block
    {
        std::size_t scopes; // how many namespaces it added
        bool c_linkage;     // state to be restored
    };

    std::vector<c_token> m_tokens;
    std::size_t m_pos = 0;
    declarations::scope_path m_scope;
    std::vector<open_block> m_blocks;
    bool m_c_linkage = false;
    std::unordered_map<std::string, long long> m_constants;
    int m_depth = 0;

    /** ---- tokens ---- */

    c_token const &current(std::size_t offset = 0) const
    {
        return m_tokens[std::min(m_pos + offset, m_tokens.size() - 1)];
    }
    bool at_end() const
    {
        return current().type == c_token::kind::end;
    }
    bool is(std::string_view text, std::size_t offset = 0) const
    {
        auto const &t = current(offset);
        return (t.type == c_token::kind::symbol || t.type == c_token::kind::word) && t.text == text;
    }
    bool is_word() const
    {
        return current().type == c_token::kind::word;
    }
    bool accept(std::string_view text)
    {
        if (!is(text))
            return false;
        m_pos++;
        return true;
    }
    void expect(std::string_view text)
    {
        if (!accept(text))
            fail(std::format("expected '{}', got '{}'", text, current().text));
    }
    std::string expect_word()
    {
        if (!is_word())
            fail(std::format("expected a name, got '{}'", current().text));
        return m_tokens[m_pos++].text;
    }
    [[noreturn]] static void fail(std::string message)
    {
        throw decl_error{std::move(message)};
    }

    void skip_balanced()
    {
        int depth = 0;
        do
        {
            if (at_end())
                fail("unbalanced parentheses");
            if (is("(") || is("[") || is("{"))
                depth++;
            else if (is(")") || is("]") || is("}"))
                depth--;
            m_pos++;
        } while (depth > 0);
    }

    /** until ';' or the end of a function body */
    void skip_declaration()
    {
        while (!at_end())
        {
            if (accept(";"))
                return;
            if (is("}"))
            {
                if (m_blocks.empty())
                    m_pos++;
                return;
            }
            if (is("{"))
            {
                skip_balanced();
                accept(";");
                return;
            }
            if (is("(") || is("["))
            {
                /** unbalanced ones mean we've reached the end anyway */
                try
                {
                    skip_balanced();
                }
                catch (decl_error const &)
                {
                    m_pos = m_tokens.size() - 1;
                }
                continue;
            }
            m_pos++;
        }
    }

    /** <...>, assuming there are no comparisons inside */
    void skip_angles()
    {
        int depth = 0;
        do
        {
            if (at_end())
                fail("unbalanced '<'");
            if (is("<"))
                depth++;
            else if (is(">"))
                depth--;
            m_pos++;
        } while (depth > 0);
    }

    struct attributes
    {
        bool packed = false;
        std::string asm_name;
    };

    /** __attribute__((...)), __asm__("name"), and words that don't change the ABI */
    void skip_attributes(attributes *attrs = nullptr)
    {
        static std::unordered_set<std::string> const ignored{
            "__extension__", "__restrict",  "__restrict__", "restrict",  "__inline", "__inline__",
            "inline",        "_Noreturn",   "volatile",     "__volatile__", "__volatile",
            "register",      "noexcept_",   "_Nonnull",     "_Nullable", "__signed_",
            "constexpr",     "explicit",    "mutable",      "thread_local", "_Thread_local",
            "__thread",      "auto_",       "final",        "override",  "_Null_unspecified",
            "consteval",     "constinit",   "__cdecl"};
        while (true)
        {
            if (is("__attribute__") || is("__attribute") || is("__declspec") || is("_Alignas") ||
                is("alignas"))
            {
                bool const alignment = is("_Alignas") || is("alignas");
                m_pos++;
                auto const start = m_pos;
                skip_balanced();
                for (auto i = start; i < m_pos; ++i)
                {
                    auto const &text = m_tokens[i].text;
                    if (attrs && (text == "packed" || text == "__packed__"))
                        attrs->packed = true;
                }
                if (alignment)
                    fail("custom alignments aren't supported");
            }
            else if (is("__asm__") || is("__asm") || is("asm"))
            {
                m_pos++;
                auto const start = m_pos;
                skip_balanced();
                if (attrs)
                    for (auto i = start; i < m_pos; ++i)
                        if (m_tokens[i].type == c_token::kind::string)
                            attrs->asm_name += m_tokens[i].text;
            }
            else if (is("[") && is("[", 1) && options.cpp)
                skip_balanced();
            else if (is_word() && ignored.contains(current().text))
                m_pos++;
            else
                return;
        }
    }

    /** ---- names ---- */

    std::string join(std::size_t count, std::string const &name) const
    {
        std::string full;
        for (std::size_t i = 0; i < count; ++i)
            full += m_scope[i] + "::";
        return full + name;
    }

    std::string qualify(std::string const &name) const
    {
        return join(m_scope.size(), name);
    }

    name_path make_path(std::string const &name) const
    {
        name_path path;
        for (auto const &s : m_scope)
            path.push_back({s, {}});
        path.push_back({name, {}});
        return path;
    }

    ctype_ref find_type(std::string const &name) const
    {
        for (auto n = m_scope.size() + 1; n-- > 0;)
            if (auto t = types().find(join(n, name)))
                return t;
        return nullptr;
    }

    void define_type(std::string const &name, ctype_ref type)
    {
        types().define(qualify(name), type);
        for (auto &t : out.types)
            if (t.name == name && t.scope == m_scope)
            {
                t.type = type;
                return;
            }
        out.types.push_back({m_scope, name, type});
    }

    /** a::b::Name, std::vector<int>. In C it's always a single word.
     *  Returns null, without consuming anything, when it isn't a type. */
    ctype_ref parse_named_type()
    {
        auto const start = m_pos;
        accept("::");
        std::string full = expect_word();
        name_path path{{full, {}}};
        bool has_args = false;

        while (options.cpp)
        {
            if (is("<") && (path[0].name == "std" || is_template_name(full)))
            {
                m_pos++;
                full += "<";
                has_args = true;
                while (!accept(">"))
                {
                    auto spec = parse_specifiers();
                    auto d = parse_declarator(spec.type, spec.is_const);
                    if (!path.back().template_args.empty())
                        full += ", ";
                    path.back().template_args.push_back(d.type);
                    full += d.type->declare();
                    if (!accept(",") && !is(">"))
                        fail("unsupported template argument");
                }
                full += ">";
                if (path[0].name == "std")
                    add_default_args(path.back());
            }
            else if (is("::") && current(1).type == c_token::kind::word)
            {
                m_pos++;
                auto part = expect_word();
                full += "::" + part;
                path.push_back({part, {}});
            }
            else
                break;
        }

        if (options.cpp && (full == "std::string" || full == "std::__cxx11::string"))
            return std_string_type();
        if (path[0].name == "std" && path.size() == 2 && !has_args)
            if (auto t = builtin(path[1].name)) // std::size_t
                return t;
        if (auto t = find_type(full))
            return t;

        /** types we only see from outside, `std::vector<int> &` */
        if (options.cpp && (has_args || path[0].name == "std"))
        {
            if (path[0].name == "std" && !std_inline_namespace().empty())
                path.insert(path.begin() + 1, {std_inline_namespace(), {}});
            auto t = new_struct(full);
            t->cls = std::make_shared<cpp_class>();
            t->cls->path = std::move(path);
            types().define(full, t);
            return t;
        }
        m_pos = start;
        return nullptr;
    }

    std::unordered_set<std::string> m_templates;
    bool is_template_name(std::string const &name) const
    {
        for (auto n = m_scope.size() + 1; n-- > 0;)
            if (m_templates.contains(join(n, name)))
                return true;
        return false;
    }

    /** ---- types ---- */

    specifiers parse_specifiers(attributes *attrs = nullptr)
    {
        specifiers s;
        int longs = 0, shorts = 0;
        bool is_signed = false, is_unsigned = false, has_int = false;
        std::string base;

        while (true)
        {
            skip_attributes(attrs);
            if (!is_word() && !is("::"))
                break;
            auto const &word = current().text;

            if (word == "const" || word == "__const" || word == "__const__")
                s.is_const = true;
            else if (word == "typedef")
                s.is_typedef = true;
            else if (word == "static")
                s.is_static = true;
            else if (word == "virtual" && options.cpp)
                s.is_virtual = true;
            else if (word == "friend" && options.cpp)
                s.is_friend = true;
            else if (word == "extern")
                ;
            else if (word == "long")
                longs++;
            else if (word == "short")
                shorts++;
            else if (word == "signed" || word == "__signed__" || word == "__signed")
                is_signed = true;
            else if (word == "unsigned")
                is_unsigned = true;
            else if (word == "int")
                has_int = true;
            else if (word == "char" || word == "float" || word == "double" || word == "void" ||
                     word == "_Bool" || word == "bool")
            {
                if (s.type || !base.empty())
                    break;
                base = word;
            }
            else if (word == "struct" || word == "union" || word == "enum" ||
                     (word == "class" && options.cpp))
            {
                if (s.type)
                    fail("two types in the same declaration");
                s.type = parse_tagged();
                continue;
            }
            else if (word == "typename")
                ;
            else
            {
                if (s.type || !base.empty() || longs || shorts || is_signed || is_unsigned ||
                    has_int)
                    break;
                s.type = parse_named_type();
                if (!s.type)
                    fail(std::format("unknown type '{}'", current().text));
                continue;
            }
            m_pos++;
        }

        if (s.type)
            return s;
        if (base.empty() && !has_int && !longs && !shorts && !is_signed && !is_unsigned)
            fail(std::format("expected a type, got '{}'", current().text));

        std::string name;
        if (base == "char")
            name = is_unsigned ? "unsigned char" : is_signed ? "signed char" : "char";
        else if (base == "double")
            name = longs ? "long double" : "double";
        else if (!base.empty())
            name = base;
        else
            name = (is_unsigned ? std::string{"unsigned "} : std::string{}) +
                   (shorts       ? "short"
                    : longs >= 2 ? "long long"
                    : longs == 1 ? "long"
                                 : "int");
        s.type = builtin(name);
        return s;
    }

    ctype_ref parse_tagged()
    {
        auto const keyword = expect_word();
        attributes attrs;
        skip_attributes(&attrs);
        if (keyword == "enum")
            return parse_enum();

        bool const is_union = keyword == "union";
        std::string name;
        if (is_word())
        {
            /** `struct geo::Point p` just refers to it */
            if (options.cpp && (is("::", 1) || is("<", 1)))
            {
                auto t = parse_named_type();
                if (!t)
                    fail("unknown type");
                return t;
            }
            name = expect_word();
        }
        skip_attributes(&attrs);

        /** C has a separate namespace for them */
        auto const tag = options.cpp ? name : (is_union ? "union " : "struct ") + name;
        bool const has_body = is("{") || (options.cpp && is(":"));

        ctype_ref type;
        if (!name.empty())
        {
            type = has_body || (options.cpp && is(";")) ? types().find(qualify(tag))
                                                        : find_type(tag);
            /** new declaration of something that already exists, start again */
            if (type && has_body && type->complete)
                type = nullptr;
            if (type && !type->is_struct())
                type = nullptr;
        }
        if (!type)
        {
            type = new_struct(options.cpp ? qualify(name) : name, is_union);
            if (options.cpp)
            {
                type->cls = std::make_shared<cpp_class>();
                type->cls->path = make_path(name);
            }
            if (!name.empty())
            {
                types().define(qualify(tag), type);
                /** `struct foo` is just `foo` for the language */
                if (!options.cpp && !types().find(name))
                    types().define(name, type);
            }
        }
        if (!has_body)
            return type;

        type->packed = attrs.packed;
        if (options.cpp)
            parse_class_body(type, name, keyword == "class");
        else
            parse_fields(*type);
        if (!options.cpp)
        {
            skip_attributes(&attrs);
            type->packed = attrs.packed;
            compute_layout(*type);
        }
        if (!name.empty())
        {
            auto &list = out.types;
            if (std::none_of(list.begin(),
                             list.end(),
                             [&](auto const &t)
                             {
                                 return t.name == name && t.scope == m_scope;
                             }))
                list.push_back({m_scope, name, type});
        }
        return type;
    }

    ctype_ref parse_enum()
    {
        bool const scoped = options.cpp && (accept("class") || accept("struct"));
        std::string name;
        if (is_word())
            name = expect_word();
        ctype_ref underlying = builtin("int");
        if (accept(":"))
            underlying = parse_specifiers().type;

        auto const tag = options.cpp ? name : "enum " + name;
        if (!is("{"))
        {
            if (auto t = find_type(tag); t && !name.empty())
                return t;
            if (!is(";") && !options.lenient)
                fail("unknown enum " + name);
        }

        auto type = underlying;
        if (options.cpp && !name.empty())
        {
            type = std::make_shared<ctype>(*underlying);
            type->name = qualify(name);
            type->cls = std::make_shared<cpp_class>();
            type->cls->path = make_path(name);
        }
        if (!name.empty())
        {
            types().define(qualify(tag), type);
            if (!options.cpp && !types().find(name))
                types().define(name, type);
            if (options.cpp && !scoped)
                out.types.push_back({m_scope, name, type});
        }

        if (accept("{"))
        {
            if (scoped)
                m_scope.push_back(name);
            long long next = 0;
            while (!accept("}"))
            {
                auto constant = expect_word();
                skip_attributes();
                if (accept("="))
                    next = parse_constant().i;
                m_constants[qualify(constant)] = next;
                out.constants.push_back({m_scope, constant, {.i = next, .s = {}}});
                next++;
                if (!accept(",") && !is("}"))
                    fail("expected ',' in enum");
            }
            if (scoped)
                m_scope.pop_back();
        }
        return type;
    }

    void add_field(ctype &type, specifiers const &spec, declarator d)
    {
        unsigned bits = 0;
        if (accept(":"))
        {
            auto width = parse_constant().i;
            if (width < 0 || width > 64)
                fail("invalid bit-field");
            if (width == 0)
                fail("zero sized bit-fields aren't supported");
            bits = static_cast<unsigned>(width);
        }
        if (d.type->kind == c_kind::function || d.type->kind == c_kind::void_ ||
            (d.type->is_struct() && !d.type->complete))
            fail(std::format("field {} has an invalid type", d.name));
        /** the padding of unnamed bit-fields matters, but nobody can access them */
        if (d.name.empty() && bits)
            d.name = std::format("<padding {}>", type.fields.size());
        if (d.name.empty() && !spec.type->is_struct())
            fail("expected the name of the field");
        type.fields.push_back({d.name, d.type, 0, bits, 0});
    }

    void parse_fields(ctype &type)
    {
        expect("{");
        while (!accept("}"))
        {
            auto spec = parse_specifiers();
            if (accept(";"))
            {
                add_field(type, spec, {.name = "", .type = spec.type}); // anonymous struct
                continue;
            }
            do
                add_field(type,
                          spec,
                          is(":") ? declarator{.name = "", .type = spec.type}
                                  : parse_declarator(spec.type, spec.is_const));
            while (accept(","));
            skip_attributes();
            expect(";");
        }
    }

    /** pointers, arrays and functions around the base type, plus the name */
    declarator parse_declarator(ctype_ref base, bool is_const, bool allow_name = true)
    {
        if (++m_depth > 200)
            fail("too many levels in this declaration");
        declarator d{.name = "", .type = std::move(base), .is_const = is_const};

        while (true)
        {
            skip_attributes();
            if (accept("*"))
            {
                d.type = pointer_to(d.type, d.is_const);
                d.is_const = false;
            }
            else if (options.cpp && is("&"))
            {
                m_pos++;
                bool const rvalue = is("&") && current().glued;
                if (rvalue)
                    m_pos++;
                d.type = reference_to(d.type, d.is_const, rvalue);
                d.is_const = false;
            }
            else if (accept("const") || accept("__const"))
                d.is_const = true;
            else if (accept("^"))
            {
                /** Objective-C blocks are objects */
                d.type = builtin("id");
                d.is_const = false;
            }
            else
                break;
        }

        std::size_t inner = 0;
        if (is("(") && (is("*", 1) || is("&", 1) || is("^", 1) || is("(", 1) ||
                        (is("__attribute__", 1))))
        {
            inner = m_pos + 1;
            skip_balanced();
        }
        else if (allow_name && is("operator"))
        {
            m_pos++;
            std::string op;
            if (accept("("))
            {
                expect(")");
                op = "()";
            }
            else
                while (!is("(") && !at_end())
                    op += m_tokens[m_pos++].text;
            d.name = "operator" + op;
            d.operator_text = op;
        }
        else if (allow_name && is_word())
        {
            d.name = expect_word();
            /** definitions outside of the class, nothing new in them */
            if (is("::"))
                fail("unexpected '::'");
        }

        attributes attrs;
        skip_attributes(&attrs);
        std::vector<std::size_t> dims;
        while (is("[") || is("("))
        {
            if (is("("))
            {
                if (!dims.empty())
                    fail("arrays of functions don't exist");
                auto sig = parse_parameters(d.defaults);
                sig.ret = d.type;
                if (sig.ret->kind == c_kind::array || sig.ret->kind == c_kind::function)
                    fail("functions can't return arrays or functions");
                d.type = function_type(std::move(sig));
                break;
            }
            m_pos++;
            accept("static");
            while (is("restrict") || is("__restrict") || is("const"))
                m_pos++;
            long long size = 0;
            if (!is("]"))
                size = parse_constant().i;
            if (size < 0)
                fail("negative array size");
            expect("]");
            dims.push_back(static_cast<std::size_t>(size));
        }
        for (auto it = dims.rbegin(); it != dims.rend(); ++it)
        {
            if (d.type->size == 0 && d.type->kind != c_kind::array)
                fail("array of an incomplete type");
            d.type = array_of(d.type, *it);
        }
        skip_attributes(&attrs);
        d.asm_name = attrs.asm_name;

        if (inner)
        {
            auto const after = m_pos;
            m_pos = inner;
            auto wrapped = parse_declarator(d.type, d.is_const, allow_name);
            expect(")");
            m_pos = after;
            wrapped.asm_name = d.asm_name;
            /** `int (*f)(int x = 1)` has no defaults, `int (f)(int)` is a function */
            if (wrapped.defaults.empty())
                wrapped.defaults = d.defaults;
            d = std::move(wrapped);
        }
        m_depth--;
        return d;
    }

    signature parse_parameters(std::vector<std::optional<const_value>> &defaults)
    {
        signature sig;
        defaults.clear();
        expect("(");
        if (is("void") && is(")", 1))
            m_pos++;
        while (!accept(")"))
        {
            if (accept("..."))
            {
                sig.variadic = true;
                expect(")");
                break;
            }
            auto spec = parse_specifiers();
            auto d = parse_declarator(spec.type, spec.is_const);
            if (d.type->kind == c_kind::array)
                d.type = pointer_to(d.type->elem, d.is_const);
            else if (d.type->kind == c_kind::function)
                d.type = pointer_to(d.type);
            else if (d.type->kind == c_kind::void_)
                fail("a parameter can't be void");
            sig.params.push_back(d.type);

            std::optional<const_value> value;
            if (accept("="))
            {
                auto const start = m_pos;
                try
                {
                    value = parse_constant();
                }
                catch (decl_error const &)
                {
                    m_pos = start;
                }
                /** something that we can't evaluate, the argument will be required */
                if (!is(",") && !is(")"))
                {
                    value.reset();
                    while (!is(",") && !is(")") && !at_end())
                    {
                        if (is("(") || is("{") || is("["))
                            skip_balanced();
                        else
                            m_pos++;
                    }
                }
            }
            defaults.push_back(value);
            if (!accept(",") && !is(")"))
                fail(std::format("expected ',' or ')', got '{}'", current().text));
        }
        return sig;
    }

    /** ---- C++ classes ---- */

    void parse_class_body(ctype_ref const &type, std::string const &name, bool is_private)
    {
        auto &cls = *type->cls;
        cls.is_class = true;
        cls.bases.clear();
        cls.methods.clear();
        bool pod = true;

        if (accept(":"))
        {
            do
            {
                while (accept("public") || accept("private") || accept("protected"))
                    ;
                if (is("virtual"))
                    fail("virtual inheritance isn't supported");
                auto base = parse_named_type();
                if (!base || !base->is_struct() || !base->complete)
                    fail(std::format("unknown base class '{}'", current().text));
                if (is("virtual"))
                    fail("virtual inheritance isn't supported");
                cls.bases.push_back({base, 0});
                pod = false;
            } while (accept(","));
        }

        /** nested types and the methods live inside of the class */
        m_scope.push_back(name);
        struct pop_scope
        {
            declarations::scope_path &scope;
            ~pop_scope()
            {
                scope.pop_back();
            }
        } guard{m_scope};

        expect("{");
        while (!accept("}"))
        {
            skip_attributes();
            if ((is("public") || is("private") || is("protected")) && is(":", 1))
            {
                is_private = !is("public");
                m_pos += 2;
                continue;
            }
            if (accept(";"))
                continue;
            if (is("using") || is("friend") || is("template") || is("static_assert"))
            {
                skip_declaration();
                continue;
            }
            parse_member(type, name, is_private, pod);
        }
        skip_attributes();

        for (auto &m : cls.methods)
        {
            if (m.type != cpp_function::kind::constructor &&
                m.type != cpp_function::kind::destructor)
                continue;
            pod = false;
            bool const copy = m.type == cpp_function::kind::constructor &&
                              m.sig->params.size() == 1 &&
                              m.sig->params[0]->ref != ctype::ref_kind::none &&
                              m.sig->params[0]->elem == type;
            if (m.type == cpp_function::kind::destructor || copy)
                type->by_address = true;
        }
        layout_class(type, pod);
    }

    /** consumes `const noexcept override = 0 { ... }` */
    void parse_method_end(cpp_function &fn, bool &defaulted)
    {
        while (!accept(";"))
        {
            if (accept("const"))
                fn.is_const = true;
            else if (accept("override") || accept("final"))
                fn.is_virtual = true;
            else if (accept("noexcept") || accept("throw"))
            {
                if (is("("))
                    skip_balanced();
            }
            else if (accept("&"))
                fail("methods with & or && aren't supported");
            else if (accept("="))
            {
                if (accept("default"))
                    defaulted = true;
                else if (accept("delete"))
                    fn.is_deleted = true;
                else
                    m_pos++; // 0
            }
            else if (accept("->"))
                fail("trailing return types aren't supported");
            else if (is("{") || is(":"))
            {
                while (!is("{"))
                {
                    if (is("("))
                        skip_balanced();
                    else
                        m_pos++;
                    if (at_end())
                        fail("expected the body of the constructor");
                }
                skip_balanced();
                accept(";");
                return;
            }
            else
            {
                auto const before = m_pos;
                skip_attributes();
                if (m_pos == before)
                    fail(std::format("unexpected '{}' after method", current().text));
            }
        }
    }

    void add_method(ctype_ref const &type, cpp_function fn, std::string const &source_name)
    {
        auto &cls = *type->cls;
        fn.owner = type.get();
        auto path = cls.path;
        path.push_back({source_name, {}});
        switch (fn.type)
        {
        case cpp_function::kind::constructor:
            fn.symbol = mangle_function(path, fn, "C1");
            fn.base_symbol = mangle_function(path, fn, "C2");
            break;
        case cpp_function::kind::destructor:
            fn.symbol = mangle_function(path, fn, "D1");
            fn.base_symbol = mangle_function(path, fn, "D2");
            break;
        default:
        {
            cpp_operator const *op = nullptr;
            if (source_name.starts_with("operator"))
            {
                op = find_operator(source_name.substr(8), fn.sig->params.size());
                if (!op)
                    return; // conversions, new, delete...
                fn.name = op->name;
            }
            fn.symbol = mangle_function(path, fn, op ? op->mangled : nullptr);
        }
        }
        cls.methods.push_back(std::move(fn));
    }

    void parse_member(ctype_ref const &type, std::string const &name, bool is_private, bool &pod)
    {
        cpp_function fn;
        bool defaulted = false;
        auto finish_special = [&]
        {
            declarator d;
            fn.sig = std::make_shared<signature>(parse_parameters(d.defaults));
            fn.sig->ret = builtin("void");
            fn.defaults = std::move(d.defaults);
            parse_method_end(fn, defaulted);
        };

        /** constructors and destructors don't have a type */
        auto const start = m_pos;
        while (is("virtual") || is("inline") || is("explicit") || is("constexpr"))
        {
            fn.is_virtual |= is("virtual");
            m_pos++;
        }
        if (is(name) && is("(", 1))
        {
            m_pos++;
            fn.type = cpp_function::kind::constructor;
            fn.name = "initialize";
            finish_special();
            pod = false;
            if (!defaulted)
                add_method(type, std::move(fn), name);
            return;
        }
        if (is("~"))
        {
            m_pos += 2;
            fn.type = cpp_function::kind::destructor;
            fn.name = "~" + name;
            finish_special();
            if (!defaulted || fn.is_virtual)
                add_method(type, std::move(fn), fn.name);
            return;
        }
        m_pos = start;
        fn.is_virtual = false;
        if (is("operator")) // conversion
        {
            skip_declaration();
            return;
        }

        auto spec = parse_specifiers();
        if (accept(";"))
        {
            /** nested types, or anonymous unions */
            if (spec.type->is_struct() && spec.type->cls && spec.type->cls->path.back().name.empty())
                add_field(*type, spec, {.name = "", .type = spec.type});
            return;
        }
        do
        {
            auto d = is(":") ? declarator{.name = "", .type = spec.type}
                             : parse_declarator(spec.type, spec.is_const);
            if (spec.is_typedef)
            {
                define_type(d.name, d.type);
                continue;
            }
            if (d.type->kind == c_kind::function)
            {
                fn.type =
                    spec.is_static ? cpp_function::kind::function : cpp_function::kind::method;
                fn.is_virtual = spec.is_virtual;
                fn.name = d.name;
                fn.sig = d.type->sig;
                fn.defaults = std::move(d.defaults);
                parse_method_end(fn, defaulted);
                if (!spec.is_friend)
                    add_method(type, std::move(fn), d.name);
                return;
            }
            if (spec.is_static)
            {
                std::optional<const_value> value;
                if (accept("="))
                    value = parse_constant();
                if (value)
                    out.constants.push_back({m_scope, d.name, *value});
                else
                    out.variables.push_back(
                        {m_scope, d.name, mangle_variable(make_path(d.name)), d.type});
                continue;
            }
            add_field(*type, spec, d);
            pod &= !is_private;
            /** the default value only matters for the constructors */
            if (accept("="))
                while (!is(",") && !is(";") && !at_end())
                    m_pos++;
            else if (is("{"))
                skip_balanced();
        } while (accept(","));
        expect(";");
    }

    static void layout_class(ctype_ref const &type, bool pod)
    {
        auto &cls = *type->cls;
        auto own = std::move(type->fields);
        type->fields.clear();

        cls.primary = -1;
        for (std::size_t i = 0; i < cls.bases.size(); ++i)
        {
            auto const &base = *cls.bases[i].type;
            type->by_address |= base.by_address;
            if (cls.primary < 0 && base.cls && base.cls->has_vptr)
                cls.primary = static_cast<int>(i);
        }
        for (auto const &f : own)
        {
            auto const *t = f.type.get();
            while (t->kind == c_kind::array)
                t = t->elem.get();
            type->by_address |= t->by_address;
            pod &= !(t->is_struct() && t->cls && t->cls->is_class && t->by_address);
        }

        bool has_virtual = false;
        cls.slots = 0;
        if (cls.primary >= 0)
            cls.slots = cls.bases[static_cast<std::size_t>(cls.primary)].type->cls->slots;
        for (auto &m : cls.methods)
        {
            /** `virtual` is implicit when it overrides something, in any base */
            for (auto const &b : cls.bases)
                if (!m.is_virtual && b.type->cls)
                {
                    cpp_class probe;
                    probe.bases.push_back(b);
                    probe.primary = 0;
                    m.is_virtual = find_overridden(probe, m) != nullptr;
                }
            if (!m.is_virtual)
                continue;
            has_virtual = true;
            if (auto *over = find_overridden(cls, m))
                m.slot = over->slot;
            else
            {
                m.slot = cls.slots;
                cls.slots += m.type == cpp_function::kind::destructor ? 2 : 1;
            }
        }
        /** a copy could change its dynamic type, so the vtable makes it non trivial */
        cls.has_vptr = has_virtual || cls.primary >= 0;
        type->by_address |= cls.has_vptr;

        std::size_t size = 0;
        std::size_t align = 1;
        if (cls.primary < 0 && cls.has_vptr)
        {
            type->fields.push_back({"<vtable>", builtin("pointer"), 0, 0, 0});
            size = sizeof(void *);
            align = alignof(void *);
        }
        auto place_base = [&](cpp_class::base_class &b)
        {
            bool const empty = b.type->fields.empty();
            auto const base_size =
                b.type->cls && b.type->cls->is_class ? b.type->cls->data_size : b.type->size;
            b.offset = empty ? 0 : align_up(size, b.type->align);
            align = std::max(align, b.type->align);
            if (!empty)
                size = b.offset + base_size;
            type->fields.push_back({"", b.type, b.offset, 0, 0});
        };
        if (cls.primary >= 0)
            place_base(cls.bases[static_cast<std::size_t>(cls.primary)]);
        for (std::size_t i = 0; i < cls.bases.size(); ++i)
            if (static_cast<int>(i) != cls.primary)
                place_base(cls.bases[i]);

        ctype layout = *type;
        layout.fields = std::move(own);
        auto const data = compute_layout(layout, size, align);
        for (auto &f : layout.fields)
            type->fields.push_back(std::move(f));
        type->align = layout.align;
        type->size = std::max<std::size_t>(layout.size, 1);
        type->complete = true;
        cls.data_size = pod ? type->size : data;
        /** empty bases aren't fields: they don't exist in memory */
        std::erase_if(type->fields,
                      [](field_desc const &f)
                      {
                          return f.name.empty() && f.type->is_struct() && f.type->fields.empty();
                      });
    }

    /** ---- declarations ---- */

    void close_block()
    {
        m_pos++;
        auto block = m_blocks.back();
        m_blocks.pop_back();
        m_scope.resize(m_scope.size() - block.scopes);
        m_c_linkage = block.c_linkage;
        accept(";");
    }

    void parse_declaration()
    {
        if (accept(";"))
            return;
        if (is("extern") && current(1).type == c_token::kind::string)
        {
            bool const c = current(1).text == "C";
            m_pos += 2;
            if (accept("{"))
            {
                m_blocks.push_back({0, m_c_linkage});
                m_c_linkage = c;
                return;
            }
            bool const old = std::exchange(m_c_linkage, c);
            parse_simple();
            m_c_linkage = old;
            return;
        }
        if (is("_Static_assert") || is("static_assert"))
        {
            skip_declaration();
            return;
        }
        if (options.cpp)
        {
            accept("inline");
            if (accept("namespace"))
            {
                std::size_t scopes = 0;
                while (is_word())
                {
                    m_scope.push_back(expect_word());
                    scopes++;
                    if (!accept("::"))
                        break;
                }
                if (scopes == 0)
                    fail("anonymous namespaces have no symbols");
                if (is("=")) // alias
                {
                    m_scope.resize(m_scope.size() - scopes);
                    skip_declaration();
                    return;
                }
                expect("{");
                m_blocks.push_back({scopes, m_c_linkage});
                return;
            }
            if (is("template"))
            {
                /** only the name matters, for types like Box<int> * */
                m_pos++;
                if (is("<"))
                    skip_angles();
                if ((is("class") || is("struct")) && current(1).type == c_token::kind::word)
                    m_templates.insert(qualify(current(1).text));
                skip_declaration();
                return;
            }
            if (accept("using"))
            {
                if (is_word() && is("=", 1))
                {
                    auto alias = expect_word();
                    m_pos++;
                    auto spec = parse_specifiers();
                    define_type(alias, parse_declarator(spec.type, spec.is_const).type);
                    expect(";");
                }
                else
                    skip_declaration();
                return;
            }
        }
        parse_simple();
    }

    void parse_simple()
    {
        attributes attrs;
        auto spec = parse_specifiers(&attrs);
        if (accept(";"))
            return;
        do
        {
            auto d = parse_declarator(spec.type, spec.is_const);
            if (d.name.empty())
                fail(std::format("expected a name, got '{}'", current().text));

            if (spec.is_typedef)
            {
                /** typedef struct { } Color; */
                if (d.type->is_struct() && d.type->name.empty())
                {
                    d.type->name = qualify(d.name);
                    if (d.type->cls)
                        d.type->cls->path = make_path(d.name);
                }
                define_type(d.name, d.type);
                continue;
            }
            if (d.type->kind == c_kind::function)
            {
                add_function(spec, std::move(d));
                if (is("{"))
                {
                    skip_balanced();
                    accept(";");
                    return;
                }
                (void)accept("noexcept");
                continue;
            }

            std::optional<const_value> value;
            if (accept("="))
                value = parse_constant();
            if (spec.is_const && value)
            {
                m_constants[qualify(d.name)] = value->i;
                out.constants.push_back({m_scope, d.name, *value});
            }
            else if (!spec.is_static)
            {
                auto symbol = !d.asm_name.empty()              ? d.asm_name
                              : options.cpp && !m_c_linkage ? mangle_variable(make_path(d.name))
                                                            : d.name;
                out.variables.push_back({m_scope, d.name, symbol, d.type});
            }
        } while (accept(","));
        expect(";");
    }

    void add_function(specifiers const &spec, declarator d)
    {
        /** static (and inline C) functions have no symbol */
        if (spec.is_static)
            return;
        cpp_function fn;
        fn.name = d.name;
        fn.sig = d.type->sig;
        fn.defaults = std::move(d.defaults);
        if (!d.asm_name.empty())
            fn.symbol = d.asm_name;
        else if (!options.cpp || m_c_linkage)
            fn.symbol = d.name;
        else
        {
            cpp_operator const *op = nullptr;
            if (!d.operator_text.empty())
            {
                op = find_operator(d.operator_text, fn.sig->params.size() - 1);
                if (!op)
                    fail("unsupported operator");
                fn.name = op->name;
            }
            fn.symbol = mangle_function(make_path(d.name), fn, op ? op->mangled : nullptr);
        }
        out.functions.push_back({m_scope, std::move(fn)});
    }

    /** ---- constant expressions ---- */

    static const_value integer(long long v)
    {
        return {.i = v, .s = {}};
    }

    const_value parse_constant()
    {
        if (++m_depth > 200)
            fail("expression is too complex");
        auto cond = parse_operation(0);
        if (accept("?"))
        {
            auto a = parse_constant();
            expect(":");
            auto b = parse_constant();
            cond = truthy(cond) ? a : b;
        }
        m_depth--;
        return cond;
    }

    static bool truthy(const_value const &v)
    {
        return v.type == const_value::kind::floating ? v.d != 0
               : v.type == const_value::kind::string ? true
                                                     : v.i != 0;
    }

    /** the operator in the current position, joining symbols like << */
    std::string peek_operator() const
    {
        if (current().type != c_token::kind::symbol)
            return "";
        auto text = current().text;
        auto const &next = current(1);
        if (next.type == c_token::kind::symbol && next.glued)
            for (std::string_view two : {"<<", ">>", "<=", ">=", "==", "!=", "&&", "||"})
                if (text + next.text == two)
                    return std::string{two};
        return text;
    }

    const_value parse_operation(int min_level)
    {
        static std::unordered_map<std::string, int> const levels{
            {"||", 1}, {"&&", 2}, {"|", 3},  {"^", 4},  {"&", 5},  {"==", 6},
            {"!=", 6}, {"<", 7},  {">", 7},  {"<=", 7}, {">=", 7}, {"<<", 8},
            {">>", 8}, {"+", 9},  {"-", 9},  {"*", 10}, {"/", 10}, {"%", 10}};

        auto left = parse_operand();
        while (true)
        {
            auto op = peek_operator();
            auto it = levels.find(op);
            if (it == levels.end() || it->second < min_level)
                return left;
            m_pos += op.size();
            left = apply(op, left, parse_operation(it->second + 1));
        }
    }

    static const_value apply(std::string const &op, const_value const &a, const_value const &b)
    {
        using kind = const_value::kind;
        if (a.type == kind::string || b.type == kind::string)
            fail("not a constant");
        if (a.type == kind::floating || b.type == kind::floating)
        {
            double const x = a.type == kind::floating ? a.d : static_cast<double>(a.i);
            double const y = b.type == kind::floating ? b.d : static_cast<double>(b.i);
            double r;
            if (op == "+")
                r = x + y;
            else if (op == "-")
                r = x - y;
            else if (op == "*")
                r = x * y;
            else if (op == "/")
                r = x / y;
            else
                fail("not a constant");
            return {.type = kind::floating, .d = r, .s = {}};
        }
        auto const x = a.i, y = b.i;
        auto const ux = static_cast<unsigned long long>(x), uy = static_cast<unsigned long long>(y);
        if ((op == "/" || op == "%") && (y == 0 || y == -1))
        {
            if (y == 0)
                fail("division by zero");
            return integer(op == "/" ? static_cast<long long>(0 - ux) : 0);
        }
        if (op == "+")
            return integer(static_cast<long long>(ux + uy));
        if (op == "-")
            return integer(static_cast<long long>(ux - uy));
        if (op == "*")
            return integer(static_cast<long long>(ux * uy));
        if (op == "/")
            return integer(x / y);
        if (op == "%")
            return integer(x % y);
        if (op == "<<")
            return integer(static_cast<long long>(ux << (uy & 63)));
        if (op == ">>")
            return integer(x >> (uy & 63));
        if (op == "&")
            return integer(x & y);
        if (op == "|")
            return integer(x | y);
        if (op == "^")
            return integer(x ^ y);
        if (op == "&&")
            return integer(x && y);
        if (op == "||")
            return integer(x || y);
        if (op == "==")
            return integer(x == y);
        if (op == "!=")
            return integer(x != y);
        if (op == "<")
            return integer(x < y);
        if (op == ">")
            return integer(x > y);
        if (op == "<=")
            return integer(x <= y);
        return integer(x >= y);
    }

    const_value parse_operand()
    {
        using kind = const_value::kind;
        if (++m_depth > 200)
            fail("expression is too complex");
        struct leave
        {
            int &depth;
            ~leave()
            {
                depth--;
            }
        } guard{m_depth};

        if (accept("-"))
        {
            auto v = parse_operand();
            v.i = static_cast<long long>(0ULL - static_cast<unsigned long long>(v.i));
            v.d = -v.d;
            return v;
        }
        if (accept("+"))
            return parse_operand();
        if (accept("~"))
            return integer(~parse_operand().i);
        if (accept("!"))
            return integer(!truthy(parse_operand()));
        if (accept("("))
        {
            /** a cast, or just parentheses */
            if (auto type = try_type())
            {
                auto v = parse_operand();
                return cast(v, *type);
            }
            auto v = parse_constant();
            expect(")");
            return v;
        }
        if (accept("sizeof"))
        {
            expect("(");
            auto type = try_type();
            if (!type)
                fail("sizeof needs a type");
            return integer(static_cast<long long>(type->size));
        }
        if (accept("true"))
            return integer(1);
        if (accept("false"))
            return integer(0);
        if (accept("nullptr"))
            return {.type = kind::null, .s = {}};

        auto const &t = current();
        if (t.type == c_token::kind::character)
        {
            m_pos++;
            return integer(t.text.empty() ? 0 : static_cast<signed char>(t.text[0]));
        }
        if (t.type == c_token::kind::string)
        {
            const_value v{.type = kind::string, .s = {}};
            while (current().type == c_token::kind::string)
                v.s += m_tokens[m_pos++].text;
            return v;
        }
        if (t.type == c_token::kind::number)
        {
            m_pos++;
            return number(t.text);
        }
        if (t.type == c_token::kind::word)
        {
            auto name = expect_word();
            while (options.cpp && accept("::"))
                name += "::" + expect_word();
            for (auto n = m_scope.size() + 1; n-- > 0;)
                if (auto it = m_constants.find(join(n, name)); it != m_constants.end())
                    return integer(it->second);
            if (macros && macro_depth < 32)
                if (auto it = macros->find(name); it != macros->end())
                {
                    decl_parser inner{it->second, options, out};
                    inner.macros = macros;
                    inner.macro_depth = macro_depth + 1;
                    inner.m_constants = m_constants;
                    if (auto v = inner.evaluate_all())
                        return *v;
                }
            fail(std::format("'{}' isn't a constant", name));
        }
        fail(std::format("unexpected '{}' in expression", t.text));
    }

    /** "type)" */
    ctype_ref try_type()
    {
        if (!is_word())
            return nullptr;
        auto const start = m_pos;
        try
        {
            auto spec = parse_specifiers();
            auto d = parse_declarator(spec.type, spec.is_const, false);
            if (accept(")"))
                return d.type;
        }
        catch (decl_error const &)
        {
        }
        m_pos = start;
        return nullptr;
    }

    static const_value cast(const_value v, ctype const &type)
    {
        using kind = const_value::kind;
        if (type.is_floating())
        {
            if (v.type != kind::floating)
                v.d = static_cast<double>(v.i);
            v.type = kind::floating;
            return v;
        }
        if (v.type == kind::floating)
            v.i = static_cast<long long>(v.d);
        if (type.is_integer() || type.is_pointer())
        {
            v.type = kind::integer;
            switch (type.kind)
            {
            case c_kind::i8:
                v.i = static_cast<signed char>(v.i);
                break;
            case c_kind::u8:
                v.i = static_cast<unsigned char>(v.i);
                break;
            case c_kind::i16:
                v.i = static_cast<short>(v.i);
                break;
            case c_kind::u16:
                v.i = static_cast<unsigned short>(v.i);
                break;
            case c_kind::i32:
                v.i = static_cast<int>(v.i);
                break;
            case c_kind::u32:
                v.i = static_cast<unsigned int>(v.i);
                break;
            default:
                break;
            }
            return v;
        }
        fail("not a constant");
    }

    static const_value number(std::string text)
    {
        bool const hex = text.size() > 2 && text[0] == '0' && (text[1] | 32) == 'x';
        char *end = nullptr;
        if (text.find('.') != std::string::npos ||
            (!hex && text.find_first_of("eE") != std::string::npos) ||
            (hex && text.find_first_of("pP") != std::string::npos))
        {
            double d = std::strtod(text.c_str(), &end);
            return {.type = const_value::kind::floating, .d = d, .s = {}};
        }
        bool const binary = text.size() > 2 && text[0] == '0' && (text[1] | 32) == 'b';
        auto v = binary ? std::strtoull(text.c_str() + 2, &end, 2)
                        : std::strtoull(text.c_str(), &end, 0);
        while (*end && std::strchr("uUlL", *end))
            end++;
        if (*end)
            fail("invalid number " + text);
        return integer(static_cast<long long>(v));
    }
};

declarations parse_declarations(std::string const &source, parse_options options)
{
    declarations out;
    decl_parser{tokenize_c(source), options, out}.parse_all();
    return out;
}

void parse_macros(std::string const &source, declarations &out)
{
    macro_map macros;
    std::vector<std::string> order;
    std::size_t pos = 0;
    while (pos < source.size())
    {
        auto end = source.find('\n', pos);
        if (end == std::string::npos)
            end = source.size();
        std::string line = source.substr(pos, end - pos);
        pos = end + 1;

        constexpr std::string_view define = "#define ";
        if (!line.starts_with(define))
            continue;
        auto name_end = line.find_first_of(" (", define.size());
        if (name_end == std::string::npos || line[name_end] == '(')
            continue;
        auto name = line.substr(define.size(), name_end - define.size());
        auto tokens = tokenize_c(line.substr(name_end + 1));
        if (tokens.size() > 1)
        {
            macros[name] = std::move(tokens);
            order.push_back(name);
        }
    }

    /** the enum constants can be used by the macros too */
    for (auto const &c : out.constants)
        if (c.scope.empty() && c.value.type == const_value::kind::integer)
            macros.try_emplace(c.name, tokenize_c(std::to_string(c.value.i)));

    declarations ignored;
    std::vector<declarations::constant> found;
    for (auto const &name : order)
    {
        decl_parser p{macros[name], {.cpp = false, .lenient = true}, ignored};
        p.macros = &macros;
        if (auto v = p.evaluate_all())
            found.push_back({{}, name, *v});
    }
    for (auto &c : found)
        out.constants.push_back(std::move(c));
}

ctype_ref parse_type(std::string const &text)
{
    /** the usual ones don't need to be parsed */
    if (auto t = types().find(text))
        return t;
    if (text == "std::string")
        return std_string_type();

    declarations ignored;
    decl_parser p{tokenize_c(text), {.cpp = text.contains("::") || text.contains('&')}, ignored};
    try
    {
        return p.parse_single_type();
    }
    catch (decl_error const &e)
    {
        panic("invalid C type '{}': {}", text, e.message);
    }
}

signature make_signature(std::string const &ret, std::vector<std::string> const &params)
{
    signature sig{.ret = parse_type(ret), .params = {}};
    for (auto const &p : params)
    {
        if (sig.variadic)
            panic("'...' must be the last parameter");
        if (p == "...")
        {
            sig.variadic = true;
            continue;
        }
        if (p == "void" && params.size() == 1)
            break;
        auto t = parse_type(p);
        if (t->kind == c_kind::array)
            t = pointer_to(t->elem);
        else if (t->kind == c_kind::function)
            t = pointer_to(t);
        if (t->kind == c_kind::void_)
            panic("a parameter can't be void");
        sig.params.push_back(t);
    }
    return sig;
}

} // namespace kpp::ffi
