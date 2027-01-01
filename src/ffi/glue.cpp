/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include "kpp/ffi/glue.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <dlfcn.h>
#include <format>
#include <fstream>
#include <spawn.h>
#include <sstream>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "kpp/error.hpp"
#include "kpp/ffi/decls.hpp"

extern char **environ;

namespace kpp::ffi
{

namespace fs = std::filesystem;

/** ---- compiler ---- */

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

static std::vector<std::string> compilers(bool cpp)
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

/** ---- cache ---- */

/** what's here is executed, so it can't belong to other users */
static bool is_private(fs::path const &dir)
{
    struct stat st;
    return lstat(dir.c_str(), &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == geteuid() &&
           (st.st_mode & (S_IWGRP | S_IWOTH)) == 0;
}

static fs::path const &cache_dir()
{
    static fs::path const dir = []
    {
        fs::path path;
        if (char const *own = std::getenv("KPP_CACHE"); own && *own)
            path = fs::absolute(own);
        else if (char const *xdg = std::getenv("XDG_CACHE_HOME"); xdg && *xdg)
            path = fs::path{xdg} / "kpp";
        else if (char const *home = std::getenv("HOME"); home && *home)
            path = fs::path{home} / ".cache" / "kpp";
        std::error_code ec;
        if (!path.empty())
        {
            if (fs::create_directories(path, ec) && !ec)
                chmod(path.c_str(), 0700);
            if (is_private(path) && access(path.c_str(), W_OK) == 0)
                return path;
        }
        auto pattern = (fs::temp_directory_path() / "kpp-cache-XXXXXX").string();
        if (!mkdtemp(pattern.data()))
            panic("can't create a folder for the compiled code, set KPP_CACHE");
        return fs::path{pattern};
    }();
    return dir;
}

static std::string read_file(fs::path const &path)
{
    std::ifstream in{path, std::ios::binary};
    std::stringstream text;
    text << in.rdbuf();
    return std::move(text).str();
}

/** ---- the code ---- */

static char const *const preamble = R"KPP(
#include <cstddef>
#include <iterator>
#include <memory>
#include <new>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#define KPP_EXPORT extern "C" __attribute__((visibility("default"), used))

/** the state of a `for` */
template <class C>
struct kpp_range
{
    decltype(std::begin(std::declval<C &>())) at;
    decltype(std::end(std::declval<C &>())) last;
    explicit kpp_range(C &c) : at(std::begin(c)), last(std::end(c)) {}
    bool more() { return at != last; }
    decltype(auto) get() { return *at; }
    void step() { ++at; }
};

namespace
{
namespace kpp_glue
{

struct info
{
    int kind, is_reference;
    char const *name;
    std::size_t size, align;
    void (*destroy)(void *);
};

struct text
{
};

/** an array of the language */
template <class T>
struct list
{
    T const *data;
    std::size_t count;
    template <class C, class = std::enable_if_t<std::is_constructible_v<C, T const *, T const *>>>
    operator C() const { return C(data, data + count); }
};
template <class T>
constexpr bool is_list = false;
template <class T>
constexpr bool is_list<list<T>> = true;

/** arguments; when there's more than one way to give them, `Mode` chooses */
template <int Mode, class T>
struct arg
{
    static decltype(auto) get(void *p)
    {
        if constexpr (std::is_reference_v<T>)
            return static_cast<T>(**static_cast<std::remove_reference_t<T> **>(p));
        else if constexpr (!std::is_class_v<T> && !std::is_union_v<T>)
            return static_cast<T>(*static_cast<T *>(p));
        else if constexpr (std::is_copy_constructible_v<T>)
            return static_cast<T const &>(*static_cast<T *>(p));
        else
            return static_cast<T &&>(*static_cast<T *>(p));
    }
};
template <int Mode>
struct arg<Mode, text>
{
    static auto get(void *p)
    {
        auto const &s = **static_cast<std::string const **>(p);
        if constexpr (Mode == 2)
            return s.c_str();
        else
            return std::string(s);
    }
};
template <int Mode, class T>
struct arg<Mode, list<T>>
{
    static auto get(void *p)
    {
        auto const &l = *static_cast<list<T> const *>(p);
        if constexpr (Mode == 0)
            return std::vector<T>(l.data, l.data + l.count);
        else
            return list<T>(l);
    }
};

template <class T, class... A,
          std::enable_if_t<!(is_list<std::decay_t<A>> || ...) && std::is_constructible_v<T, A...>, int> = 0>
T make(A &&...a) { return T(std::forward<A>(a)...); }
template <class T, class... A,
          std::enable_if_t<!(is_list<std::decay_t<A>> || ...) && !std::is_constructible_v<T, A...>, int> = 0,
          class = decltype(T{std::declval<A>()...})>
T make(A &&...a) { return T{std::forward<A>(a)...}; }
template <class T, class E, std::enable_if_t<std::is_constructible_v<T, E const *, E const *>, int> = 0>
T make(list<E> const &l) { return T(l.data, l.data + l.count); }
template <class T, class E, std::enable_if_t<std::is_constructible_v<T, E const *, E const *>, int> = 0>
T make(list<E> &&l) { return T(l.data, l.data + l.count); }

template <class T>
constexpr char const *name() { return __PRETTY_FUNCTION__; }

/** clang puts a trap in this destructor of abstract classes: only the one of the real object works */
template <class T>
void destroy(void *p)
{
    if constexpr (!std::is_abstract_v<T>)
        static_cast<T *>(p)->T::~T();
    else if constexpr (std::has_virtual_destructor_v<T>)
        static_cast<T *>(p)->~T();
}

template <class T, class = void>
struct class_info
{
    static info get() { return {6, 0, name<T>(), 0, 1, nullptr}; }
};
template <class T>
struct class_info<T, std::void_t<decltype(sizeof(T))>>
{
    static info get()
    {
        void (*end)(void *) = nullptr;
        if constexpr (std::is_destructible_v<T> && !std::is_trivially_destructible_v<T>)
            end = &destroy<T>;
        return {6, 0, name<T>(), sizeof(T), alignof(T), end};
    }
};

template <class T>
constexpr bool is_text = std::is_same_v<T, std::string> || std::is_same_v<T, std::string_view>;

template <class R>
info describe()
{
    using T = std::remove_cv_t<std::remove_reference_t<R>>;
    if constexpr (std::is_void_v<T> || std::is_same_v<T, std::nullptr_t>)
        return {0, 0, "", 0, 1, nullptr};
    else if constexpr (std::is_same_v<T, bool>)
        return {1, 0, "", sizeof(T), alignof(T), nullptr};
    else if constexpr (std::is_enum_v<T>)
        return describe<std::underlying_type_t<T>>();
    else if constexpr (std::is_integral_v<T>)
        return {std::is_signed_v<T> ? 2 : 3, 0, "", sizeof(T), alignof(T), nullptr};
    else if constexpr (std::is_floating_point_v<T>)
        return {4, 0, "", sizeof(T), alignof(T), nullptr};
    else if constexpr (is_text<T>)
        return {5, 0, "", sizeof(std::string), alignof(std::string), nullptr};
    else if constexpr (std::is_class_v<T> || std::is_union_v<T>)
    {
        auto i = class_info<T>::get();
        i.is_reference = std::is_lvalue_reference_v<R>;
        return i;
    }
    else
    {
        static_assert(std::is_pointer_v<T> || std::is_array_v<T>, "this type isn't supported");
        using E = std::remove_cv_t<std::remove_pointer_t<std::decay_t<T>>>;
        info i{};
        if constexpr (std::is_class_v<E>)
            i = class_info<E>::get();
        i.kind = 7;
        i.name = name<E>();
        return i;
    }
}

/** the result in the format of `describe` */
template <class R, class F>
void put(void *ret, F &&f)
{
    using T = std::remove_cv_t<std::remove_reference_t<R>>;
    if constexpr (std::is_void_v<T> || std::is_same_v<T, std::nullptr_t>)
        f();
    else if constexpr (is_text<T>)
        ::new (ret) std::string(f());
    else if constexpr (std::is_array_v<T>)
        *static_cast<void const **>(ret) = &f()[0];
    else if constexpr ((std::is_class_v<T> || std::is_union_v<T>) && std::is_lvalue_reference_v<R>)
        *static_cast<void const **>(ret) = std::addressof(f());
    else
        ::new (ret) T(f());
}

/** the result as the C++ type: references are addresses */
template <class R, class F>
void put_raw(void *ret, F &&f)
{
    if constexpr (std::is_void_v<R>)
        f();
    else if constexpr (std::is_lvalue_reference_v<R>)
        *static_cast<void const **>(ret) = (void const *)std::addressof(f());
    else if constexpr (std::is_rvalue_reference_v<R>)
    {
        auto &&r = f();
        *static_cast<void const **>(ret) = (void const *)std::addressof(r);
    }
    else
        ::new (ret) std::remove_cv_t<R>(f());
}

template <class F, int Mode, class... T>
constexpr bool works = std::is_invocable_v<F, decltype(arg<Mode, T>::get(nullptr))...>;

template <class F, class... T>
struct call
{
    static constexpr bool valid = works<F, 0, T...> || works<F, 1, T...> || works<F, 2, T...>;
    static constexpr int mode = works<F, 0, T...> ? 0 : works<F, 1, T...> ? 1 : works<F, 2, T...> ? 2 : 0;

    template <std::size_t... I>
    static decltype(auto) run(void **a, std::index_sequence<I...>)
    {
        (void)a;
        if constexpr (valid)
            return F{}(arg<mode, T>::get(a[I])...);
        else
            return F::real(arg<mode, T>::get(a[I])...); // to show the real error
    }
    using result = decltype(run(nullptr, std::index_sequence_for<T...>{}));
    static void go(void **a, void *ret)
    {
        put<result>(ret, [&]() -> decltype(auto) { return run(a, std::index_sequence_for<T...>{}); });
    }
};

/** ---- virtual methods written in the language ---- */

using callback = bool (*)(void *, void *, char const *, int, void **, info const *, void *);
[[maybe_unused]] callback child_callback;
[[maybe_unused]] void *child_context;

template <class C>
struct child_base : C
{
    template <class... A>
    explicit child_base(void *f, void *context, A &&...a) : C(std::forward<A>(a)...)
    {
        child_callback = reinterpret_cast<callback>(f);
        child_context = context;
    }
    child_base(child_base const &) = delete;
    ~child_base() { child_callback(child_context, this, nullptr, 0, nullptr, nullptr, nullptr); }
    /** the memory belongs to the language */
    static void operator delete(void *) {}
};

/** may be in other library than the constructor, with its own variables */
template <class C>
void finish(void *p, void *f, void *context)
{
    child_callback = reinterpret_cast<callback>(f);
    child_context = context;
    static_cast<C *>(p)->~C();
}

template <class T>
void destroy_text(void *p)
{
    using S = std::string;
    if constexpr (is_text<std::remove_cv_t<std::remove_reference_t<T>>>)
        static_cast<S *>(p)->~S();
}

/** `mem` has what `describe<R>` says, and classes are always addresses */
template <class R>
R take(void *mem)
{
    using T = std::remove_cv_t<std::remove_reference_t<R>>;
    if constexpr (std::is_void_v<R>)
        return;
    else if constexpr (is_text<T>)
    {
        std::string value = std::move(*static_cast<std::string *>(mem));
        destroy_text<T>(mem);
        if constexpr (std::is_same_v<R, std::string>)
            return value;
        else
        {
            static thread_local std::string keep;
            static thread_local T result;
            keep = std::move(value);
            result = keep;
            return static_cast<R>(result);
        }
    }
    else if constexpr (std::is_class_v<T> || std::is_union_v<T>)
    {
        T *p = *static_cast<T **>(mem);
        if (!p)
            throw std::runtime_error("a method returned null, but C++ needs an object");
        if constexpr (std::is_reference_v<R> || std::is_copy_constructible_v<T>)
            return static_cast<R>(*p);
        else
            return std::move(*p);
    }
    else if constexpr (std::is_reference_v<R>)
    {
        static thread_local T keep;
        keep = *static_cast<T *>(mem);
        return static_cast<R>(keep);
    }
    else
        return *static_cast<T *>(mem);
}

template <class R, class... A>
R send(void const *self, char const *name, A &...a)
{
    constexpr int count = sizeof...(A);
    constexpr std::size_t size = sizeof(std::string) < 32 ? 32 : sizeof(std::string);
    alignas(std::max_align_t) unsigned char mem[count + 1][size] = {};
    void *args[count + 1];
    for (int i = 0; i <= count; ++i)
        args[i] = mem[i];
    int next = 0;
    (put<A &>(args[next++], [&]() -> A & { return a; }), ...);
    info const infos[] = {describe<A &>()..., describe<R>()};
    bool const ok = child_callback(
        child_context, const_cast<void *>(self), name, count, args, infos, args[count]);
    next = 0;
    (destroy_text<A>(args[next++]), ...);
    if (!ok)
        throw std::runtime_error("error in a method of the language");
    return take<R>(args[count]);
}

/** if C has something called like a member of `Other`, in any way, the name is ambiguous */
template <class C, class Other>
struct both : C, Other
{
};

} // namespace kpp_glue
} // namespace
)KPP";

/** std::string has to be the same type here and there */
static std::string library_check()
{
#if defined(_LIBCPP_VERSION)
    return "#if !defined(_LIBCPP_VERSION)\n"
           "#error \"kpp was built with libc++, use a compiler with the same library in CXX\"\n"
           "#endif\n";
#elif defined(_GLIBCXX_USE_CXX11_ABI)
    return std::format("#if !defined(_GLIBCXX_USE_CXX11_ABI) || _GLIBCXX_USE_CXX11_ABI != {}\n"
                       "#error \"kpp was built with other C++ library, choose the compiler in CXX\"\n"
                       "#endif\n",
                       _GLIBCXX_USE_CXX11_ABI);
#else
    return "";
#endif
}

/** only the messages, without the long explanations */
static std::string summarize_errors(std::string const &output)
{
    std::string out;
    int count = 0;
    std::istringstream lines{output};
    for (std::string line; std::getline(lines, line);)
    {
        auto at = line.find("error: ");
        if (at == std::string::npos)
            continue;
        out += (out.empty() ? "" : "\n      ") + line.substr(at + 7);
        if (++count == 3)
            break;
    }
    return out.empty() ? output.substr(0, 500) : out;
}

static void *load(fs::path const &path, std::string &error)
{
    /** everything is resolved now, because a missing symbol would end the program later */
    auto *handle = dlopen(path.c_str(), RTLD_NOW | RTLD_GLOBAL);
    if (!handle)
        error = dlerror();
    return handle;
}

/** precompiled headers are big, so they only exist while the program runs */
struct temporary_folder
{
    ~temporary_folder()
    {
        std::error_code ec;
        if (!path.empty() && owner == getpid())
            fs::remove_all(path, ec);
    }
    fs::path path;
    pid_t owner = getpid();
};

/** makes `args` include the code of the unit; returns false if the source has to have it */
static bool use_precompiled(cpp_unit &unit, std::string const &code, std::vector<std::string> &args)
{
    constexpr int worth_it = 3;
    if (unit.compilations++ < worth_it)
        return false;
    static temporary_folder folder;
    if (unit.precompiled.empty())
    {
        if (folder.path.empty())
        {
            auto pattern = (fs::temp_directory_path() / "kpp-XXXXXX").string();
            if (!mkdtemp(pattern.data()))
                return false;
            folder.path = pattern;
        }
        auto const header = folder.path / (digest_of(unit.digest + code) + ".h");
        std::ofstream{header, std::ios::binary} << code;
        auto command = args;
        command[1] = "c++-header";
        std::erase_if(command,
                      [](std::string const &a)
                      {
                          return a == "-shared" || a == "-dynamiclib" || a == "-undefined" ||
                                 a == "dynamic_lookup";
                      });
        command.insert(command.end(), {"-o", header.string() + ".gch", header.string()});
        int status = 0;
        run_compiler(true, command, true, status);
        unit.precompiled = header;
    }
    /** without the compiled one, the compiler uses the original */
    args.insert(args.end(), {"-include", unit.precompiled});
    return true;
}

void *compile_glue(cpp_unit &unit, std::string const &body, std::string &error)
{
    std::vector<std::string> args{"-x", "c++", "-w", "-O1", "-fPIC"};
#if defined(__APPLE__)
    args.insert(args.end(), {"-dynamiclib", "-undefined", "dynamic_lookup", "-arch",
#    if defined(__aarch64__)
                             "arm64"});
#    else
                             "x86_64"});
#    endif
#else
    args.push_back("-shared");
#endif
    args.insert(args.end(), unit.flags.begin(), unit.flags.end());

    auto const code = unit.code + preamble + library_check();
    auto key = unit.digest + code + body;
    for (auto const &a : args)
        key += "\n" + a;
    for (auto const &c : compilers(true))
        key += "\n" + c;
    auto const base = cache_dir() / digest_of(key);
    auto const path = fs::path{base} += ".so";
    auto const failed = fs::path{base} += ".error";

    std::error_code ec;
    if (fs::exists(path, ec))
        if (auto *handle = load(path, error))
            return handle;
    if (fs::exists(failed, ec))
    {
        error = read_file(failed);
        return nullptr;
    }

    /** written with other names first, because other programs may be doing the same */
    auto const mine = std::format(".{}", getpid());
    auto const input = fs::path{base} += mine + ".cpp";
    auto const output = fs::path{base} += mine + ".tmp";
    {
        bool const included = use_precompiled(unit, code, args);
        std::ofstream file{input, std::ios::binary};
        file << (included ? "" : code) << body;
        if (!file.flush())
            panic("can't write in {}", cache_dir().string());
    }
    args.insert(args.end(), {"-o", output.string(), input.string()});
    int status = 0;
    auto const messages = run_compiler(true, args, true, status);
    fs::remove(input, ec);
    if (status != 0)
    {
        fs::remove(output, ec);
        error = summarize_errors(messages);
        auto const temporary = fs::path{base} += mine + ".error";
        std::ofstream{temporary, std::ios::binary} << error;
        fs::rename(temporary, failed, ec);
        return nullptr;
    }
    fs::rename(output, path, ec);
    return load(path, error);
}

/** ---- calls chosen by the compiler ---- */

cpp_unit::call const *find_call(cpp_unit &unit,
                                std::string const &expr,
                                std::vector<std::string> const &types,
                                bool has_self,
                                std::string const &before)
{
    std::string key = before + expr;
    for (auto const &t : types)
        key += "|" + t;
    if (auto it = unit.calls.find(key); it != unit.calls.end())
        return &it->second;

    std::string names, params, list;
    for (std::size_t i = 0; i < types.size(); ++i)
    {
        auto const n = has_self ? i == 0 ? "S" : std::format("A{}", i - 1) : std::format("A{}", i);
        auto const comma = i ? ", " : "";
        names += std::format("{}class T{}", comma, n);
        params += std::format("{}T{} &&{}", comma, n, n);
        list += ", " + types[i];
    }
    auto const header = names.empty() ? std::string{"template <class = void> "}
                                      : "template <" + names + "> ";
    /** arguments keep being temporaries, as they'd be in a normal call */
    std::string full;
    for (std::size_t i = 0; i < expr.size();)
    {
        bool const start = i == 0 || (!std::isalnum(static_cast<unsigned char>(expr[i - 1])) &&
                                      expr[i - 1] != '_');
        auto end = i;
        while (end < expr.size() &&
               (std::isalnum(static_cast<unsigned char>(expr[end])) || expr[end] == '_'))
            end++;
        if (start && expr[i] == '$' && end == i)
        {
            /** $0 is an argument, and $S the object */
            end = i + 1;
            while (end < expr.size() && std::isalnum(static_cast<unsigned char>(expr[end])))
                end++;
            auto const n = expr.substr(i + 1, end - i - 1);
            full += n == "S" ? "S" : std::format("std::forward<TA{0}>(A{0})", n);
            i = end;
            continue;
        }
        end = std::max(end, i + 1);
        full += expr.substr(i, end - i);
        i = end;
    }

    auto const body = before + std::format(
        "namespace {{ struct kpp_expr {{\n"
        "{0}auto operator()({1}) const -> decltype(({2})) {{ return {2}; }}\n"
        "{0}static decltype(auto) real({1}) {{ return {2}; }}\n"
        "}};\n"
        "using kpp_call_type = kpp_glue::call<kpp_expr{3}>; }}\n"
        "KPP_EXPORT void kpp_describe(kpp_glue::info *i) {{ *i = "
        "kpp_glue::describe<kpp_call_type::result>(); }}\n"
        "KPP_EXPORT void kpp_call(void **a, void *r) {{ kpp_call_type::go(a, r); }}\n",
        header,
        params,
        full,
        list);

    cpp_unit::call c;
    if (auto *handle = compile_glue(unit, body, c.error))
    {
        reinterpret_cast<void (*)(glue_info *)>(dlsym(handle, "kpp_describe"))(&c.info);
        c.run = reinterpret_cast<glue_fn>(dlsym(handle, "kpp_call"));
    }
    return &(unit.calls[key] = std::move(c));
}

/** ---- functions with known parameters ---- */

static std::string arguments(cpp_function const &fn, std::size_t first)
{
    std::string out;
    for (std::size_t i = 0; i < fn.sig->params.size(); ++i)
        out += std::format("{}kpp_glue::arg<0, {}>::get(a[{}])",
                           i ? ", " : "",
                           fn.sig->params[i]->declare(),
                           i + first);
    return out;
}

static std::string export_value(std::string const &name, std::string const &expr)
{
    return std::format("KPP_EXPORT void {0}(void **a, void *r) {{ (void)a; "
                       "kpp_glue::put_raw<decltype(({1}))>(r, [&]() -> decltype(auto) {{ return {1}; }}); }}\n",
                       name,
                       expr);
}

static std::string export_function(cpp_function const &fn, std::size_t index)
{
    return export_value(std::format("kpp_{}", index),
                        std::format("(::{})({})", fn.source, arguments(fn, 0)));
}

static glue_fn symbol_of(void *handle, std::string const &name)
{
    return handle ? reinterpret_cast<glue_fn>(dlsym(handle, name.c_str())) : nullptr;
}

glue_fn function_glue(cpp_unit &unit, int index, std::string &error)
{
    auto const i = static_cast<std::size_t>(index);
    unit.compiled.resize(unit.functions.size());
    /** all of them at once, if they aren't too many: it takes almost the same time */
    if (!std::exchange(unit.tried_all, true) && unit.functions.size() <= 200)
    {
        std::string body, ignored;
        for (std::size_t n = 0; n < unit.functions.size(); ++n)
            body += export_function(unit.functions[n], n);
        if (auto *handle = compile_glue(unit, body, ignored))
            for (std::size_t n = 0; n < unit.functions.size(); ++n)
                unit.compiled[n] = symbol_of(handle, std::format("kpp_{}", n));
    }
    if (!unit.compiled[i])
        unit.compiled[i] =
            symbol_of(compile_glue(unit, export_function(unit.functions[i], i), error),
                      std::format("kpp_{}", i));
    return unit.compiled[i];
}

/** ---- classes ---- */

static void find_pure(ctype const &type,
                      std::vector<cpp_function const *> const &overriders,
                      std::vector<cpp_function const *> &out)
{
    auto known = overriders;
    for (auto const &m : type.cls->methods)
    {
        if (!m.is_virtual || m.type != cpp_function::kind::method)
            continue;
        auto const same = [&](auto const *other)
        {
            return same_method(*other, m);
        };
        if (m.is_pure && std::none_of(known.begin(), known.end(), same) &&
            std::none_of(out.begin(), out.end(), same))
            out.push_back(&m);
        if (!m.is_pure)
            known.push_back(&m);
    }
    for (auto const &b : type.cls->bases)
        if (b.type->cls)
            find_pure(*b.type, known, out);
}

/** A class that can be created: abstract ones have missing methods, which will be written in the
 *  language, and protected constructors can only be used by children */
static std::string helper_class(ctype const &type)
{
    std::vector<cpp_function const *> pure;
    find_pure(type, {}, pure);
    std::string text = std::format(
        "namespace {{ struct kpp_child : {0} {{\n"
        "template <class... A> explicit kpp_child(int, A &&...a) : {0}(std::forward<A>(a)...) {{}}\n",
        type.name);
    for (auto const *m : pure)
        text += std::format("{} {} noexcept override {{ __builtin_trap(); }}\n",
                            function_type(*m->sig)->declare(m->source),
                            m->is_const ? "const" : "");
    return text + std::format("}};\nstatic_assert(sizeof(kpp_child) == sizeof({})); }}\n", type.name);
}

static std::string export_method(ctype const &type, cpp_function const &fn, std::size_t index)
{
    auto const name = std::format("kpp_{}", index);
    auto args = arguments(fn, 1);
    if (fn.type == cpp_function::kind::constructor)
    {
        std::vector<cpp_function const *> pure;
        find_pure(type, {}, pure);
        bool const helper = !pure.empty() || fn.access != access_kind::public_;
        if (helper)
            args = args.empty() ? "0" : "0, " + args;
        return std::format("KPP_EXPORT void {}(void **a, void *) {{ ::new (*static_cast<void **>(a[0])) "
                           "{}({}); }}\n",
                           name,
                           helper ? "kpp_child" : type.name,
                           args);
    }
    if (fn.type == cpp_function::kind::function)
        return export_value(name, std::format("{}::{}({})", type.name, fn.source, arguments(fn, 0)));
    return export_value(name,
                        std::format("(*static_cast<{}{} **>(a[0]))->{}::{}({})",
                                    type.name,
                                    fn.is_const ? " const" : "",
                                    type.name,
                                    fn.source,
                                    args));
}

static bool can_compile(ctype const &type, cpp_function const &fn)
{
    return type.cls->unit && fn.has_body && !fn.is_deleted && !fn.sig->variadic &&
           (fn.access == access_kind::public_ ||
            (fn.type == cpp_function::kind::constructor && fn.access == access_kind::protected_)) &&
           fn.type != cpp_function::kind::destructor;
}

static std::string export_destructor(ctype const &type)
{
    return std::format("KPP_EXPORT void kpp_destroy(void *p) {{ kpp_glue::destroy<{}>(p); }}\n", type.name);
}

static std::string export_default(ctype const &type)
{
    std::vector<cpp_function const *> pure;
    find_pure(type, {}, pure);
    return std::format("KPP_EXPORT void kpp_default(void **a, void *) {{ "
                       "::new (*static_cast<void **>(a[0])) {}; }}\n",
                       pure.empty() ? type.name + "()" : "kpp_child(0)");
}

static bool has_constructor(cpp_class const &cls)
{
    return std::any_of(cls.methods.begin(),
                       cls.methods.end(),
                       [](auto const &m)
                       {
                           return m.type == cpp_function::kind::constructor;
                       });
}

/** everything that the class may need, compiled only once */
static void *class_glue(ctype &type)
{
    auto &cls = *type.cls;
    if (!cls.unit || std::exchange(cls.tried_all, true))
        return cls.glue;
    std::string body = helper_class(type), ignored;
    for (std::size_t i = 0; i < cls.methods.size(); ++i)
        if (can_compile(type, cls.methods[i]))
            body += export_method(type, cls.methods[i], i);
    if (type.by_address)
        body += export_destructor(type);
    if (!has_constructor(cls))
        body += export_default(type);
    return cls.glue = compile_glue(*cls.unit, body, ignored);
}

glue_fn method_glue(ctype &type, cpp_function const &fn, std::string &error)
{
    if (!can_compile(type, fn))
        return nullptr;
    auto const index = static_cast<std::size_t>(&fn - type.cls->methods.data());
    auto const name = std::format("kpp_{}", index);
    if (auto f = symbol_of(class_glue(type), name))
        return f;
    /** something in the class can't be compiled, but it may be another method */
    bool const constructor = fn.type == cpp_function::kind::constructor;
    return symbol_of(compile_glue(*type.cls->unit,
                                  (constructor ? helper_class(type) : "") +
                                      export_method(type, fn, index),
                                  error),
                     name);
}

void (*destructor_glue(ctype &type))(void *)
{
    auto &cls = *type.cls;
    if (cls.destroy || cls.tried_destroy || !cls.unit)
        return cls.destroy;
    cls.tried_destroy = true;
    std::string ignored;
    auto *handle = class_glue(type);
    if (!handle)
        handle = compile_glue(*cls.unit, export_destructor(type), ignored);
    if (handle)
        cls.destroy = reinterpret_cast<void (*)(void *)>(dlsym(handle, "kpp_destroy"));
    return cls.destroy;
}

glue_fn default_constructor_glue(ctype &type, std::string &error)
{
    if (!type.cls->unit || has_constructor(*type.cls))
        return nullptr;
    if (auto f = symbol_of(class_glue(type), "kpp_default"))
        return f;
    return symbol_of(
        compile_glue(*type.cls->unit, helper_class(type) + export_default(type), error),
        "kpp_default");
}

/** ---- structs of the language that inherit from a class ---- */

/** a layer with one more method. Its type comes from the compiler */
static std::string child_layer(ctype const &type,
                               std::string const &name,
                               std::string const &parent,
                               std::size_t index)
{
    std::string text = std::format("struct kpp_probe{0} : {1} {{ using type = decltype(&kpp_probe{0}::{2}); }};\n"
                                   "template <class> struct kpp_layer{0};\n",
                                   index,
                                   type.name,
                                   name);
    for (auto const *qualifier : {"", " const"})
        text += std::format(
            "template <class C, class R, class... A, bool N>\n"
            "struct kpp_layer{0}<R (C::*)(A...){1} noexcept(N)> : {2} {{\n"
            "using {2}::{2};\n"
            "R {3}(A... a){1} noexcept(N) override {{ return kpp_glue::send<R, A...>("
            "static_cast<{4} const *>(this), \"{3}\", a...); }} }};\n",
            index,
            qualifier,
            parent,
            name,
            type.name);
    return text + std::format("using kpp_type{0} = kpp_layer{0}<kpp_probe{0}::type>;\n", index);
}

static std::string child_code(ctype const &type, std::vector<std::string> const &overrides)
{
    std::string text =
        std::format("namespace {{ using kpp_root = kpp_glue::child_base<{}>;\n", type.name);
    std::string last = "kpp_root";
    for (std::size_t i = 0; i < overrides.size(); ++i)
    {
        text += child_layer(type, overrides[i], last, i);
        last = std::format("kpp_type{}", i);
    }
    return text + std::format("struct kpp_child : {0} {{\n"
                              "template <class... A> explicit kpp_child(A &&...a) : "
                              "{0}(std::forward<A>(a)...) {{}} }};\n"
                              "static_assert(sizeof(kpp_child) == sizeof({1})); }}\n",
                              last,
                              type.name);
}

cpp_child make_child(ctype const &type, std::vector<std::string> const &methods)
{
    auto &unit = *type.cls->unit;
    cpp_child child;
    child.code = child_code(type, {});
    std::vector<std::string> names;
    for (auto const &m : methods)
        if (std::all_of(m.begin(),
                        m.end(),
                        [](char c)
                        {
                            return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
                        }))
            names.push_back(m);
    if (names.empty())
        return child;

    /** first, which ones exist in C++ */
    std::string body, calls;
    for (std::size_t i = 0; i < names.size(); ++i)
    {
        body += std::format("namespace {{ struct kpp_name{0} {{ int {1}; }};\n"
                            "template <class T, class = void> constexpr bool kpp_has{0} = true;\n"
                            "template <class T> constexpr bool kpp_has{0}<T, "
                            "std::void_t<decltype(&T::{1})>> = false; }}\n",
                            i,
                            names[i]);
        calls += std::format("found[{0}] = std::is_polymorphic_v<{1}> && "
                             "kpp_has{0}<kpp_glue::both<{1}, kpp_name{0}>>;\n",
                             i,
                             type.name);
    }
    body += "KPP_EXPORT void kpp_find(bool *found) {\n" + calls + "}\n";
    std::string error;
    auto *handle = compile_glue(unit, body, error);
    if (!handle)
        panic("can't inherit from {}:\n      {}", type.name, error);
    auto const found = std::make_unique<bool[]>(names.size());
    reinterpret_cast<void (*)(bool *)>(dlsym(handle, "kpp_find"))(found.get());
    std::vector<std::string> wanted;
    for (std::size_t i = 0; i < names.size(); ++i)
        if (found[i])
            wanted.push_back(names[i]);
    if (wanted.empty())
        return child;

    /** defined, but not used: abstract classes are still valid here */
    auto compile = [&](std::vector<std::string> const &list)
    {
        return compile_glue(unit,
                            child_code(type, list) +
                                "KPP_EXPORT std::size_t kpp_size() { return sizeof(kpp_child); }\n",
                            error) != nullptr;
    };
    if (compile(wanted))
        child.overrides = wanted;
    else
        for (auto const &name : wanted)
            if (compile({name}))
                child.overrides.push_back(name);
            else if (error.find("overrid") == std::string::npos)
                /** it isn't the compiler saying that the method isn't virtual */
                panic("the method {} of {} can't be written here. Is it overloaded?\n      {}",
                      name,
                      type.name,
                      error);
    child.code = child_code(type, child.overrides);
    return child;
}

/** ---- types ---- */

static std::string cut_type_name(std::string text)
{
    auto at = text.find("T = ");
    if (at == std::string::npos)
        return text;
    text = text.substr(at + 4);
    /** "[with T = int; other = ...]" */
    int depth = 0;
    for (std::size_t i = 0; i < text.size(); ++i)
    {
        char const c = text[i];
        if (depth == 0 && (c == ';' || c == ']'))
            return text.substr(0, i);
        depth += c == '<' || c == '(' || c == '[';
        depth -= c == '>' || c == ')' || c == ']';
    }
    return text;
}

std::string type_name(glue_info const &info)
{
    auto name = cut_type_name(info.name);
    /** std::__1::vector is how libc++ calls std::vector */
    if (auto const &hidden = std_inline_namespace(); !hidden.empty())
        for (std::size_t at; (at = name.find("std::" + hidden + "::")) != std::string::npos;)
            name.erase(at + 5, hidden.size() + 2);
    return name;
}

void set_type_info(ctype &type, glue_info const &info)
{
    if (type.complete || info.size == 0)
        return;
    if (info.align > alignof(std::max_align_t))
        panic("{} needs a special alignment, which isn't supported", type.name);
    type.size = info.size;
    type.align = info.align;
    type.by_address = true;
    type.complete = true;
    type.cls->data_size = info.size;
    type.cls->base_align = info.align;
    type.cls->destroy = info.destroy;
    type.cls->tried_destroy = true;
    type.cls->dynamic = true;
}

bool complete_type(ctype &type)
{
    if (type.complete || !type.cls || !type.cls->unit || type.cls->tried_complete)
        return type.complete;
    type.cls->tried_complete = true;
    std::string ignored;
    auto const body = std::format("KPP_EXPORT void kpp_describe(kpp_glue::info *i) {{ *i = "
                                  "kpp_glue::describe<{}>(); }}\n",
                                  type.name);
    if (auto *handle = compile_glue(*type.cls->unit, body, ignored))
    {
        glue_info info{};
        reinterpret_cast<void (*)(glue_info *)>(dlsym(handle, "kpp_describe"))(&info);
        if (info.kind == glue_info::object)
            set_type_info(type, info);
    }
    return type.complete;
}

ctype_ref dynamic_type(std::shared_ptr<cpp_unit> const &unit, std::string const &name)
{
    auto t = types().find(name);
    if (!t || !t->is_struct())
    {
        t = parse_cpp_type(name, unit);
        if (!t || !t->is_struct() || !t->cls)
        {
            t = new_struct(name);
            t->cls = std::make_shared<cpp_class>();
            t->cls->path = {{name, {}}};
        }
        types().define(name, t);
    }
    if (!t->complete && t->cls)
    {
        if (!t->cls->unit)
            t->cls->unit = unit;
        t->cls->dynamic = true;
    }
    return t;
}

} // namespace kpp::ffi
