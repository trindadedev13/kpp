/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include "kpp/interpreter.hpp"

#include <algorithm>
#include <cctype>
#include <climits>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <fstream>
#include <iterator>
#include <mutex>
#include <pthread.h>
#include <thread>

#if defined(__FreeBSD__)
#    include <pthread_np.h>
#endif

#include "kpp/ffi/marshal.hpp"
#include "kpp/ffi/objc.hpp"
#include "kpp/lexer.hpp"
#include "kpp/parser.hpp"

namespace kpp
{

using obj::as;

/** evaluates an expression in a new variable, and stops when it had a break, continue or return */
#define KPP_EVAL(var, expression)                                                                  \
    auto var = eval(expression);                                                                   \
    if (m_state.control != flow::none)                                                             \
    return

/**** locking ****/

/** a recursive mutex that can be released completely, no matter how many times it was locked */
struct runtime_lock
{
    void acquire(unsigned depth = 1)
    {
        auto const me = std::this_thread::get_id();
        std::unique_lock guard{mutex};
        if (owner == me)
        {
            count += depth;
            return;
        }
        waiting.wait(guard,
                     [&]
                     {
                         return count == 0;
                     });
        /** from now on, references need atomic operations */
        if (!object_base::has_threads && first != me)
        {
            if (first == std::thread::id{})
                first = me;
            else
                object_base::has_threads = true;
        }
        owner = me;
        count = depth;
    }

    /** returns how many times it was locked before */
    unsigned release(bool everything)
    {
        std::unique_lock guard{mutex};
        auto const old = count;
        count = everything ? 0 : count - 1;
        if (count == 0)
        {
            owner = {};
            guard.unlock();
            waiting.notify_one();
        }
        return old;
    }

    std::mutex mutex;
    std::condition_variable waiting;
    std::thread::id owner;
    std::thread::id first;
    unsigned count = 0;
    interpreter *current = nullptr;
};

static runtime_lock &global_lock()
{
    static auto *l = new runtime_lock;
    return *l;
}

interpreter &interpreter::current()
{
    auto *in = global_lock().current;
    if (!in)
        panic("there's no interpreter running");
    return *in;
}

/** who called the C function that is running in this thread, while the lock is released */
static thread_local interpreter *t_caller = nullptr;

interpreter *interpreter::running()
{
    auto &lock = global_lock();
    std::unique_lock guard{lock.mutex};
    return lock.owner == std::this_thread::get_id() ? lock.current : t_caller;
}

interpreter::lock::lock(std::nullptr_t)
{
    global_lock().acquire();
    m_previous = global_lock().current;
}

interpreter::lock::lock(interpreter &in)
{
    global_lock().acquire();
    m_previous = std::exchange(global_lock().current, &in);
}

interpreter::lock::~lock()
{
    global_lock().current = m_previous;
    global_lock().release(false);
}

struct interpreter::unlock::impl
{
    interpreter *caller;
    state saved;
    interpreter *current;
    bool calling_super;
    unsigned depth;
};

interpreter::unlock::unlock(interpreter &in)
    : m_impl{new impl{std::exchange(t_caller, &in),
                      std::exchange(in.m_state, {}),
                      std::exchange(global_lock().current, nullptr),
                      std::exchange(in.calling_super, false),
                      0}},
      m_in{in}
{
    m_impl->depth = global_lock().release(true);
}

interpreter::unlock::~unlock()
{
    global_lock().acquire(m_impl->depth);
    global_lock().current = m_impl->current;
    m_in.calling_super = m_impl->calling_super;
    t_caller = m_impl->caller;
    m_in.m_state = std::move(m_impl->saved);
}

void interpreter::check_pending_error()
{
    if (pending_error)
        std::rethrow_exception(std::exchange(pending_error, nullptr));
}

/**** errors ****/

void interpreter::describe_error(script_error &error)
{
    auto *in = global_lock().current;
    if (!in || global_lock().owner != std::this_thread::get_id())
        return;
    auto const &state = in->m_state;
    auto const *pos = state.pos;
    constexpr std::size_t max_lines = 20;
    for (auto it = state.frames.rbegin(); it != state.frames.rend(); ++it)
    {
        if (error.trace.size() == max_lines)
        {
            error.trace.push_back("...");
            return;
        }
        error.trace.push_back(std::format("at {} in {}",
                                          pos ? pos->to_string() : "<native>",
                                          it->name->empty() ? "<anonymous>" : *it->name));
        pos = it->call_site;
    }
    if (pos)
        error.trace.push_back("at " + pos->to_string());
}

/** lowest address the stack of this thread can reach */
static std::uintptr_t stack_limit()
{
    /** enough for the C functions we call */
    constexpr std::size_t reserve = 192 * 1024;
    std::uintptr_t low = 0;
    std::size_t size = 0;
#if defined(__APPLE__)
    size = pthread_get_stacksize_np(pthread_self());
    low = reinterpret_cast<std::uintptr_t>(pthread_get_stackaddr_np(pthread_self())) - size;
#else
    pthread_attr_t attr;
#    if defined(__FreeBSD__)
    pthread_attr_init(&attr);
    bool const ok = pthread_attr_get_np(pthread_self(), &attr) == 0;
#    else
    bool const ok = pthread_getattr_np(pthread_self(), &attr) == 0;
#    endif
    if (ok)
    {
        void *address = nullptr;
        pthread_attr_getstack(&attr, &address, &size);
        low = reinterpret_cast<std::uintptr_t>(address);
        pthread_attr_destroy(&attr);
    }
#endif
    /** `ulimit -s unlimited`: don't let a runaway recursion eat the whole memory */
    constexpr std::size_t biggest = 64 * 1024 * 1024;
    auto const here = reinterpret_cast<std::uintptr_t>(&low);
    if (size > biggest && here > biggest)
        low = std::max(low, here - biggest);
    return low + std::min(reserve, size / 4);
}

void interpreter::check_stack() const
{
    static thread_local std::uintptr_t const limit = stack_limit();
    if (reinterpret_cast<std::uintptr_t>(__builtin_frame_address(0)) < limit)
        panic("stack overflow: too much recursion");
}

/**** setup ****/

interpreter::interpreter()
{
    lock locked{*this};
    script_error::capture_trace = describe_error;
    m_builtins = std::make_shared<scope>();
    m_main = obj::make_object<obj::module_object>("<main>", m_builtins);
    m_main->globals->module = m_main.get();
    register_builtins(*this);
}

interpreter::~interpreter()
{
    lock locked{*this};
    /** functions and the scopes where they live point to each other */
    auto clear = [](scope &s)
    {
        auto values = std::exchange(s.values, {});
    };
    clear(*m_main->globals);
    for (auto &[_, m] : m_modules)
        clear(*m->globals);
    clear(*m_builtins);
    m_result = nullptr;
}

ast::program const &interpreter::load(std::string const &source, std::string const &name)
{
    file_data fd{name, source};
    lexer{}.tokenize(&fd);
    m_programs.push_back(std::make_unique<ast::program>(parser{}.parse(fd)));
    return *m_programs.back();
}

object_ref interpreter::run_program(ast::program const &program, scope_ref scope)
{
    auto const old = std::exchange(m_state.scope, std::move(scope));
    struct restore
    {
        state &st;
        scope_ref const &old;
        ~restore()
        {
            st.scope = old;
        }
    } guard{m_state, old};

    object_ref last = obj::null();
    for (auto const &expr : program.body)
    {
        last = nullptr; // it may be the last reference to something
        last = eval(*expr);
        if (m_state.control != flow::none)
        {
            /** `return` outside of a function finishes the file */
            bool const returned = std::exchange(m_state.control, flow::none) == flow::return_;
            if (!returned)
                panic("break and continue can only be used inside of a loop");
            break;
        }
    }
    return last;
}

object_ref interpreter::eval(std::string const &source, std::string const &name)
{
    lock locked{*this};
    return run_program(load(source, name), m_main->globals);
}

static std::string read_file(std::filesystem::path const &path)
{
    std::ifstream ifs{path, std::ios::binary};
    if (!ifs.is_open() || std::filesystem::is_directory(path))
        panic("cannot open file {}", path.string());
    return {std::istreambuf_iterator<char>{ifs}, {}};
}

object_ref interpreter::run_file(std::filesystem::path const &path)
{
    lock locked{*this};
    auto source = read_file(path);
    m_main->path = std::filesystem::canonical(path).string();
    /** errors are easier to read with the name that was given */
    return run_program(load(source, path.string()), m_main->globals);
}

object_ref interpreter::run_bundle(std::string const &main)
{
    lock locked{*this};
    m_main->path = main;
    return run_program(load(bundled.sources.at(main), main), m_main->globals);
}

object_ref interpreter::get_global(std::string const &name)
{
    lock locked{*this};
    auto *v = m_main->globals->find(name);
    return v ? *v : nullptr;
}

std::vector<std::string> interpreter::list_globals()
{
    lock locked{*this};
    std::vector<std::string> out;
    for (auto const &[name, _] : m_main->globals->values)
        out.push_back(name.str());
    return out;
}

void interpreter::set_global(std::string const &name, object_ref value)
{
    lock locked{*this};
    m_main->globals->values.set(name, std::move(value));
}

void interpreter::define_function(std::string const &name, native_fn fn)
{
    define_builtin(name, obj::native_function(name, std::move(fn), true));
}

void interpreter::define_builtin(std::string const &name, object_ref value)
{
    lock locked{*this};
    m_builtins->values.set(name, std::move(value));
}

void interpreter::define_type(std::string const &name, obj::type_object *type)
{
    m_types[name] = type;
}

/**** modules ****/

std::optional<std::string> interpreter::find_module(std::string const &importer,
                                                    std::string const &name) const
{
    namespace fs = std::filesystem;
    if (auto it = bundled.imports.find({importer, name}); it != bundled.imports.end())
        return it->second;

    std::vector<fs::path> dirs;
    if (!importer.empty() && importer[0] != '<')
        dirs.push_back(fs::path{importer}.parent_path());
    dirs.push_back(fs::current_path());
    dirs.insert(dirs.end(), search_paths.begin(), search_paths.end());
    for (auto const &dir : dirs)
        for (auto const &file : {name + ".kpp", name})
        {
            auto path = dir / file;
            if (fs::is_regular_file(path))
                return fs::canonical(path).string();
        }
    return {};
}

object_ref interpreter::run_module(obj::ref<obj::module_object> const &module,
                                   std::string const &source)
{
    module->loading = true;
    module->globals->module = module.get();
    try
    {
        run_program(load(source, module->path), module->globals);
    }
    catch (...)
    {
        /** so it can be imported again after the error is fixed */
        m_modules.erase(module->path);
        throw;
    }
    module->loading = false;
    return module;
}

object_ref interpreter::import_module(std::string const &name)
{
    auto const importer = m_state.scope->module ? m_state.scope->module->path : m_main->path;
    auto key = find_module(importer, name);
    if (!key)
        panic("cannot import {}: {}.kpp not found", name, name);

    if (auto it = m_modules.find(*key); it != m_modules.end())
    {
        if (it->second->loading)
            panic("circular import of {}", name);
        return it->second;
    }

    auto it = bundled.sources.find(*key);
    auto source = it != bundled.sources.end() ? it->second : read_file(*key);
    auto module = obj::make_object<obj::module_object>(*key, m_builtins);
    m_modules.emplace(*key, module);
    return run_module(module, source);
}

/**** evaluation ****/

object_ref interpreter::eval(ast::expr const &expr)
{
    m_state.pos = &expr.pos;
    expr.accept(*this);
    return std::move(m_result);
}

object_ref interpreter::run_block(ast::block_expr const &block)
{
    /** the last expr is the value of the block */
    object_ref last = obj::null();
    for (auto const &e : block.body)
    {
        last = nullptr;
        last = eval(*e);
        if (m_state.control != flow::none)
            break;
    }
    return last;
}

object_ref interpreter::run_in(scope_ref scope, ast::block_expr const &block)
{
    auto old = std::exchange(m_state.scope, std::move(scope));
    struct restore
    {
        state &st;
        scope_ref &old;
        ~restore()
        {
            st.scope = std::move(old);
        }
    } guard{m_state, old};
    return run_block(block);
}

void interpreter::visit(ast::literal_expr<std::string> const &expr)
{
    m_result = obj::string(expr.val);
}

void interpreter::visit(ast::literal_expr<int> const &expr)
{
    m_result = obj::integer(expr.val);
}

void interpreter::visit(ast::literal_expr<long> const &expr)
{
    m_result = obj::long_integer(expr.val);
}

void interpreter::visit(ast::literal_expr<double> const &expr)
{
    m_result = obj::real(expr.val);
}

void interpreter::visit(ast::literal_expr<bool> const &expr)
{
    m_result = obj::boolean(expr.val);
}

void interpreter::visit(ast::literal_expr<std::nullptr_t> const &)
{
    m_result = obj::null();
}

void interpreter::visit(ast::block_expr const &expr)
{
    m_result = obj::make_object<obj::block_object>(&expr, m_state.scope);
}

static object_ref make_function(ast::function_expr const &expr,
                                scope_ref env,
                                obj::type_object *owner = nullptr)
{
    function fn;
    fn.name = expr.name;
    fn.expr = &expr;
    fn.env = std::move(env);
    fn.owner = owner;
    return obj::make_object<obj::function_object>(std::move(fn));
}

void interpreter::visit(ast::function_expr const &expr)
{
    auto fn = make_function(expr, m_state.scope);
    if (!expr.name.empty())
        m_state.scope->values.set(expr.name, fn);
    m_result = std::move(fn);
}

bool interpreter::eval_args(ast::exprs const &exprs, args_t &out)
{
    out.reserve(exprs.size());
    for (auto const &e : exprs)
    {
        out.push_back(eval(*e));
        if (m_state.control != flow::none)
        {
            m_result = std::move(out.back());
            return false;
        }
    }
    return true;
}

/**** calls ****/

static symbol const &self_name()
{
    static symbol const s{"self"};
    return s;
}

object_ref interpreter::call_written(function const &fn, object_ref const &self, args_t args)
{
    check_stack();
    auto const &expr = *fn.expr;
    auto const &params = expr.params;
    auto env = std::make_shared<scope>(fn.env);

    /** the first parameter of a method is the instance. Struct functions without a `self`, called
     *  with one value for each parameter, don't receive it */
    std::size_t first = 0;
    if (self && !params.empty() &&
        (params[0].name == self_name() || args.size() != params.size()))
    {
        env->values.set(params[0].name, self);
        first = 1;
    }

    auto const given = args.size();
    auto const expected = params.size() - first;
    auto const required = expr.required > first ? expr.required - first : 0;
    bool const has_rest = !expr.simple && params.back().rest;
    if (given < required || (given > expected && !has_rest))
        panic("{} expects {}{} argument{}, got {}",
              expr.name.empty() ? "function" : expr.name,
              expr.simple ? "" : "at least ",
              required,
              required == 1 ? "" : "s",
              given);

    if (expr.uses_super && self && fn.owner)
    {
        static symbol const super_self{"<super self>"}, super_type{"<super type>"};
        env->values.set(super_self, self);
        env->values.set(super_type, fn.owner->self_ref());
    }

    m_state.frames.push_back({&fn.name, m_state.pos});
    auto old = std::exchange(m_state.scope, std::move(env));
    struct leave
    {
        state &st;
        scope_ref &old;
        ~leave()
        {
            st.scope = std::move(old);
            st.pos = st.frames.back().call_site;
            st.frames.pop_back();
        }
    } guard{m_state, old};

    for (std::size_t i = first; i < params.size(); ++i)
    {
        auto const &p = params[i];
        auto const n = i - first;
        object_ref value;
        if (p.rest)
        {
            args_t rest;
            for (auto j = n; j < given; ++j)
                rest.push_back(std::move(args[j]));
            value = obj::array(std::move(rest));
        }
        else if (n < given)
            value = std::move(args[n]);
        else
            value = eval(*p.default_value);
        m_state.scope->values.set(p.name, std::move(value));
    }

    auto result = run_block(*expr.block);
    if (m_state.control == flow::return_)
        m_state.control = flow::none;
    else if (m_state.control != flow::none)
    {
        m_state.control = flow::none;
        panic("break and continue can only be used inside of a loop");
    }
    return result;
}

object_ref interpreter::call_function(object_ref const &callee, object_ref const &self, args_t args)
{
    auto const &fn = static_cast<obj::function_object &>(*callee).fn;
    /** the function could be redefined while it's running */
    auto const keep = callee;
    if (fn.expr)
        return call_written(fn, self, std::move(args));

    m_state.frames.push_back({&fn.name, m_state.pos});
    struct leave
    {
        state &st;
        ~leave()
        {
            st.pos = st.frames.back().call_site;
            st.frames.pop_back();
        }
    } guard{m_state};
    /** native code has no position */
    auto const *pos = std::exchange(m_state.pos, nullptr);
    (void)pos;
    auto result = fn.native(*this, self, args);
    return result ? result : obj::null();
}

object_ref interpreter::call(object_ref const &callee, args_t args)
{
    lock locked{*this};
    switch (callee->kind())
    {
    case object_kind::function:
        return call_function(callee, nullptr, std::move(args));

    case object_kind::method:
    {
        auto const &m = static_cast<obj::method_object &>(*callee);
        if (m.from_type && !m.fn().is_static && !args.empty())
        {
            /** car::get_engine(instance): the instance is the self, not the type */
            auto *type = as<obj::type_object>(m.self);
            if (args[0]->type()->is_a(type))
            {
                auto self = args[0];
                args.erase(args.begin());
                return call_function(m.function, self, std::move(args));
            }
        }
        return call_function(m.function, m.self, std::move(args));
    }

    case object_kind::type:
    {
        auto *type = static_cast<obj::type_object *>(callee.get());
        if (type->convert)
            return type->convert(*this, callee, args);
        return instantiate(type, std::move(args));
    }

    case object_kind::block:
    {
        auto const &b = static_cast<obj::block_object &>(*callee);
        if (!args.empty())
            panic("blocks don't have arguments");
        return run_in(std::make_shared<scope>(b.env), *b.block);
    }

    case object_kind::string:
        /** run from string */
        if (auto *fn = m_state.scope ? m_state.scope->find(callee->to_str()) : nullptr)
            if ((*fn)->kind() != object_kind::string)
                return call(object_ref{*fn}, std::move(args));
        panic("there's no function named {}", callee->to_str());

    case object_kind::pointer:
    {
        /** a C function pointer */
        auto const &p = static_cast<obj::pointer_object &>(*callee);
        if (p.elem->kind != ffi::c_kind::function)
            break;
        if (!p.address)
            panic("null function pointer");
        ffi::cpp_function fn;
        fn.name = "function pointer";
        fn.sig = p.elem->sig;
        return ffi::call_c(*this, fn, p.address, {}, args);
    }

    default:
        break;
    }
    if (auto m = callee->type()->find_method("call"))
        return call_function(m, callee, std::move(args));
    panic("{} can't be called", callee->type()->name);
}

/** *p when p points to a struct, otherwise the object itself */
static object_ref see_through(object_ref const &o)
{
    auto *p = as<obj::pointer_object>(o);
    if (p && p->address && p->elem->is_struct() && p->elem->complete)
        return ffi::from_c(p->address, p->elem, o);
    return o;
}

static bool is_common_method(symbol name, object_ref const &method)
{
    auto *m = obj::types().object->methods.find(name);
    return m && *m == method;
}

bool interpreter::dispatch_call(object_ref const &o, symbol name, args_t &args, object_ref &result)
{
    auto target = see_through(o);
    auto method = target->type()->find_method(name);
    if (target != o && (!method || is_common_method(name, method)))
    {
        target = o;
        method = target->type()->find_method(name);
    }
    if (method && !(is_common_method(name, method) && find_member(target, name)))
    {
        result = call_function(method, target, std::move(args));
        return true;
    }
    if (auto property = find_member(o, name))
    {
        result = call(property, std::move(args));
        return true;
    }
    return false;
}

object_ref interpreter::call_method(object_ref const &self, symbol name, args_t args)
{
    lock locked{*this};
    object_ref result;
    if (!dispatch_call(self, name, args, result))
        panic("method {} not found in {}", name.str(), self->type()->name);
    return result;
}

void interpreter::visit(ast::call_expr const &expr)
{
    /** a.b(c) doesn't need to create a method object */
    if (auto *member = dynamic_cast<ast::member_access_expr const *>(expr.callee.get()))
    {
        KPP_EVAL(o, *member->obj);
        args_t args;
        if (!eval_args(expr.args, args))
            return;
        m_state.pos = &member->pos;
        object_ref result;
        if (!dispatch_call(o, member->name, args, result))
            panic("neither property nor method found for name {} in {}",
                  member->name.str(),
                  o->kind() == object_kind::type ? o->to_str() : o->type()->name);
        m_result = std::move(result);
        return;
    }

    KPP_EVAL(callee, *expr.callee);
    args_t args;
    if (!eval_args(expr.args, args))
        return;
    m_state.pos = &expr.pos;

    if (dynamic_cast<ast::super_expr const *>(expr.callee.get()))
        calling_super = static_cast<obj::method_object &>(*callee).fn().native != nullptr;
    auto result = call(callee, std::move(args));
    calling_super = false;
    m_result = std::move(result);
}

void interpreter::visit(ast::super_expr const &expr)
{
    static symbol const super_self{"<super self>"}, super_type{"<super type>"};
    static symbol const initialize{"initialize"}, init{"init"};
    auto *self = m_state.scope->find(super_self);
    auto *owner = m_state.scope->find(super_type);
    if (!self || !owner)
        panic("super can only be used in the methods of a struct");

    auto *type = static_cast<obj::type_object &>(**owner).base;
    bool const is_static = (*self)->kind() == object_kind::type;
    auto method = type ? type->find_method(expr.name, is_static) : nullptr;
    if (!method && expr.name == initialize)
    {
        /** a parent without constructor has nothing to do */
        method = type && objc::native_base(type)
                     ? type->find_method(init)
                     : obj::native_function("initialize",
                                            [](interpreter &, object_ref const &, args_t const &args)
                                            {
                                                check_args("super.initialize", args, 0, 0);
                                                return obj::null();
                                            });
    }
    if (!method)
        panic("{} has no method {}", type ? type->name : "object", expr.name.str());
    m_result = obj::make_object<obj::method_object>(*self, method);
}

/**** variables ****/

object_ref interpreter::resolve(symbol name)
{
    if (auto *v = m_state.scope->find(name))
        return *v;
    if (auto it = m_types.find(name.str()); it != m_types.end())
        return it->second->self_ref();
    auto const &builtin = obj::types().by_name;
    if (auto it = builtin.find(name.str()); it != builtin.end())
        return it->second->self_ref();
    return nullptr;
}

/** where the component that starts in `i` finishes: box<a::b> is only one */
static std::size_t component_end(std::string const &path, std::size_t i)
{
    int depth = 0;
    for (; i < path.size(); ++i)
    {
        depth += path[i] == '<';
        depth -= path[i] == '>';
        if (depth == 0 && path.compare(i, 2, "::") == 0)
            break;
    }
    return i;
}

obj::type_object *interpreter::resolve_type(std::string const &path)
{
    object_ref found;
    for (std::size_t start = 0;; start += 2)
    {
        auto const end = component_end(path, start);
        auto const part = path.substr(start, end - start);
        auto const open = part.find('<');
        symbol const name{part.substr(0, open)};
        if (start == 0)
            found = resolve(name);
        else if (auto *type = as<obj::type_object>(found))
        {
            auto *v = type->find_static(name);
            found = v ? *v : nullptr;
        }
        else
            found = found->get_property(name);
        if (found && open != std::string::npos)
            found = part.back() == '>'
                        ? ffi::apply_template(
                              found, template_args(part.substr(open + 1, part.size() - open - 2)))
                        : nullptr;
        if (!found)
            return nullptr;
        if (end == path.size())
            return as<obj::type_object>(found);
        start = end;
    }
}

std::string interpreter::template_args(std::string const &text)
{
    std::string out;
    auto is_name = [](char c)
    {
        return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == ':';
    };
    for (std::size_t i = 0; i < text.size();)
    {
        auto end = i;
        while (end < text.size() && is_name(text[end]))
            end++;
        if (end == i)
        {
            out += text[i++];
            continue;
        }
        if (end < text.size() && text[end] == '<')
        {
            int depth = 0;
            do
            {
                depth += text[end] == '<';
                depth -= text[end] == '>';
            } while (++end < text.size() && depth);
        }
        auto part = text.substr(i, end - i);
        if (part == "string")
            part = "std::string";
        else if (!std::isdigit(static_cast<unsigned char>(part[0])))
        {
            if (auto *type = resolve_type(part); type && type->layout)
                part = type->layout->name;
            else if (auto const open = part.find('<'); open != std::string::npos)
                part = part.substr(0, open + 1) +
                       template_args(part.substr(open + 1, part.size() - open - 2)) + ">";
        }
        out += part;
        i = end;
    }
    return out;
}

void interpreter::visit(ast::template_expr const &expr)
{
    auto const args = template_args(expr.args);
    auto const *member = dynamic_cast<ast::member_access_expr const *>(expr.left.get());
    auto const *scoped = dynamic_cast<ast::namespace_access_expr const *>(expr.left.get());

    /** the templates inside of classes: b.as<int>(), box<int>::make<char>() */
    if (member || scoped)
    {
        KPP_EVAL(o, *(member ? member->obj : scoped->obj));
        m_state.pos = &expr.pos;
        auto const &name = member ? member->name : scoped->name;
        auto *type = as<obj::type_object>(o);
        if (member || (type && type->dynamic_method && !type->find_static(name)))
        {
            auto const full = name.str() + "<" + args + ">";
            m_result = member ? get_member(o, full) : static_member(o, full);
            return;
        }
        m_result = ffi::apply_template(static_member(o, name), args);
    }
    else
    {
        KPP_EVAL(value, *expr.left);
        m_state.pos = &expr.pos;
        m_result = ffi::apply_template(value, args);
    }
    if (!m_result)
        panic("this isn't a template, so it can't receive <{}>", expr.args);
}

/** `let x: int[4]` starts with zeros, like a static variable in C */
static object_ref zero_value(ffi::ctype_ref const &type)
{
    if (type->is_struct())
        return type->is_std_string ? obj::string("")
                                   : interpreter::current().instantiate(ffi::type_for(type), {});
    std::vector<ffi::memory_block> zeros(type->size / sizeof(ffi::memory_block) + 1);
    return ffi::from_c(zeros.data(), type);
}

void interpreter::visit(ast::var_decl_expr const &expr)
{
    object_ref value;
    if (expr.val)
    {
        KPP_EVAL(v, *expr.val);
        value = std::move(v);
    }
    else
    {
        auto text = annotation_text(expr.type);
        auto *type = resolve_type(text);
        if (type && type->layout)
            value = instantiate(type, {});
        else if (type && !ffi::builtin(text))
            value = obj::null();
        else
            value = zero_value(ffi::parse_type(text));
    }
    m_state.scope->values.set(expr.name, value);
    m_result = std::move(value);
}

void interpreter::visit(ast::identifier_expr const &expr)
{
    m_result = resolve(expr.name);
    if (!m_result)
        panic("undefined object or type {}", expr.name.str());
}

void interpreter::visit(ast::assignment_expr const &expr)
{
    auto combine = [&](object_ref const &old, object_ref const &value)
    {
        m_state.pos = &expr.pos;
        return expr.op ? binary(*expr.op, old, value) : value;
    };

    if (auto *id = dynamic_cast<ast::identifier_expr const *>(expr.target.get()))
    {
        KPP_EVAL(value, *expr.val);
        auto *var = m_state.scope->find(id->name);
        m_state.pos = &expr.pos;
        if (!var)
            panic("undefined object: {}. Use `let` to create a variable", id->name.str());
        auto result = combine(object_ref{*var}, value);
        /** the operator may have created new variables */
        *m_state.scope->find(id->name) = result;
        m_result = std::move(result);
        return;
    }

    if (auto *member = dynamic_cast<ast::member_access_expr const *>(expr.target.get()))
    {
        KPP_EVAL(o, *member->obj);
        KPP_EVAL(value, *expr.val);
        auto result = combine(expr.op ? get_member(o, member->name) : nullptr, value);
        set_member(o, member->name, result);
        m_result = std::move(result);
        return;
    }

    if (auto *index = dynamic_cast<ast::index_access_expr const *>(expr.target.get()))
    {
        KPP_EVAL(o, *index->left);
        KPP_EVAL(i, *index->index);
        KPP_EVAL(value, *expr.val);
        auto result = combine(expr.op ? get_index(o, i) : nullptr, value);
        set_index(o, i, result);
        m_result = std::move(result);
        return;
    }

    auto const &ns = static_cast<ast::namespace_access_expr const &>(*expr.target);
    KPP_EVAL(o, *ns.obj);
    KPP_EVAL(value, *expr.val);
    auto result = combine(expr.op ? static_member(o, ns.name) : nullptr, value);

    object_ref *slot = nullptr;
    if (auto *module = as<obj::module_object>(o))
        slot = module->globals->values.find(ns.name);
    else if (auto *type = as<obj::type_object>(o))
        slot = type->find_static(ns.name);
    if (!slot)
        panic("{} has no member {}", o->to_str(), ns.name.str());
    if (auto *var = as<obj::c_variable_object>(*slot))
        var->keep_alive = ffi::store(var->address(), *var->ctype, result);
    else
        *slot = result;
    m_result = std::move(result);
}

/**** members ****/

object_ref interpreter::find_member(object_ref const &o, symbol name)
{
    auto v = o->get_property(name);
    if (v || o->kind() != object_kind::type)
        return v;
    /** car.get_name() is about the type, not about its instances */
    auto m = static_cast<obj::type_object &>(*o).find_method(name, true);
    if (!m || (is_common_method(name, m) && !static_cast<obj::function_object &>(*m).fn.is_static))
        return nullptr;
    return obj::make_object<obj::method_object>(o, m, true);
}

object_ref interpreter::get_member(object_ref const &o, symbol name)
{
    lock locked{*this};
    if (auto v = find_member(o, name))
    {
        if (auto *var = as<obj::c_variable_object>(v))
            return ffi::from_c(var->address(), var->ctype, v);
        return v;
    }
    auto target = see_through(o);
    if (auto m = target->type()->find_method(name))
        if (target == o || !is_common_method(name, m))
            return obj::make_object<obj::method_object>(target, m);
    if (auto m = o->type()->find_method(name))
        return obj::make_object<obj::method_object>(o, m);
    panic("neither property nor method found for name {} in {}", name.str(), o->type()->name);
}

void interpreter::set_member(object_ref const &o, symbol name, object_ref value)
{
    lock locked{*this};
    if (!o->set_property(name, std::move(value)))
        panic("property {} not defined in {}", name.str(), o->type()->name);
}

object_ref interpreter::static_member(object_ref const &o, symbol name)
{
    if (auto *module = as<obj::module_object>(o))
    {
        auto v = module->get_property(name);
        if (!v)
            panic("module {} has no member {}", module->path, name.str());
        if (auto *var = as<obj::c_variable_object>(v))
            return ffi::from_c(var->address(), var->ctype, v);
        return v;
    }

    auto *type = as<obj::type_object>(o);
    if (!type)
        panic("'::' can only be used on types and modules, not on {}", o->type()->name);
    if (auto *v = type->find_static(name))
    {
        if (auto *var = as<obj::c_variable_object>(*v))
            return ffi::from_c(var->address(), var->ctype, *v);
        return *v;
    }
    if (auto m = type->find_method(name, true))
        return obj::make_object<obj::method_object>(o, m, true);
    panic("neither static property nor static method found for name {} in {}",
          name.str(),
          type->name);
}

void interpreter::visit(ast::member_access_expr const &expr)
{
    KPP_EVAL(o, *expr.obj);
    m_state.pos = &expr.pos;
    m_result = get_member(o, expr.name);
}

void interpreter::visit(ast::namespace_access_expr const &expr)
{
    KPP_EVAL(o, *expr.obj);
    m_state.pos = &expr.pos;
    m_result = static_member(o, expr.name);
}

/** accepts negative indexes, counted from the end */
static std::size_t check_index(object_ref const &index, std::size_t size)
{
    long long i = 0;
    if ((index->kind() != object_kind::int_ && index->kind() != object_kind::long_) ||
        !obj::to_integer(index, i))
        panic("the index must be an integer, not {}", index->type()->name);
    auto const real = i < 0 ? i + static_cast<long long>(size) : i;
    if (real < 0 || static_cast<std::size_t>(real) >= size)
        panic("index out of bounds: {}, the size is {}", i, size);
    return static_cast<std::size_t>(real);
}

static std::byte *element_address(obj::pointer_object const &p, object_ref const &index)
{
    long long i = 0;
    if (!obj::to_integer(index, i))
        panic("the index must be an integer, not {}", index->type()->name);
    if (!p.address)
        panic("null pointer dereference");
    if (p.elem->size == 0)
        panic("{} has no elements, use cast to give it a type", ffi::pointer_to(p.elem)->declare());
    return static_cast<std::byte *>(p.address) + i * static_cast<long long>(p.elem->size);
}

object_ref interpreter::get_index(object_ref const &o, object_ref const &index)
{
    lock locked{*this};
    static symbol const at{"at"};
    /** builtins extended with `struct array do work at ...` use their own */
    if (o->type() == obj::types().array || o->type() == obj::types().string ||
        o->type() == obj::types().map || o->type() == obj::types().pointer)
        switch (o->kind())
        {
        case object_kind::array:
        {
            auto &values = static_cast<obj::array_object &>(*o).values;
            return values[check_index(index, values.size())];
        }
        case object_kind::string:
        {
            auto &s = static_cast<obj::string_object &>(*o).value;
            return obj::string(std::string(1, s[check_index(index, s.size())]));
        }
        case object_kind::map:
        {
            auto *v = static_cast<obj::map_object &>(*o).find(index);
            return v ? *v : obj::null();
        }
        case object_kind::pointer:
        {
            auto &p = static_cast<obj::pointer_object &>(*o);
            auto *address = element_address(p, index);
            /** C++ containers have their own operator[] */
            if (!p.elem->is_struct() || !ffi::type_for(p.elem)->find_method(at))
                return ffi::from_c(address, p.elem, o);
            break;
        }
        default:
            break;
        }
    object_ref result;
    args_t args{index};
    if (!dispatch_call(o, at, args, result))
        panic("Method 'at(idx)' not found for {}", o->type()->name);
    return result;
}

void interpreter::set_index(object_ref const &o, object_ref const &index, object_ref value)
{
    lock locked{*this};
    static symbol const set_at{"set_at"};
    switch (o->kind())
    {
    case object_kind::array:
    {
        auto &values = static_cast<obj::array_object &>(*o).values;
        std::swap(values[check_index(index, values.size())], value);
        return;
    }
    case object_kind::map:
        static_cast<obj::map_object &>(*o).set(index, std::move(value));
        return;
    case object_kind::string:
    {
        auto &s = static_cast<obj::string_object &>(*o).value;
        auto const text = value->to_str();
        if (text.size() != 1)
            panic("only one character can be assigned to a position of a string");
        s[check_index(index, s.size())] = text[0];
        return;
    }
    case object_kind::pointer:
    {
        auto &p = static_cast<obj::pointer_object &>(*o);
        auto *address = element_address(p, index);
        p.keep_alive[static_cast<std::size_t>(address - static_cast<std::byte *>(p.address))] =
            ffi::store(address, *p.elem, value);
        return;
    }
    default:
        break;
    }
    object_ref result;
    args_t args{index, std::move(value)};
    if (!dispatch_call(o, set_at, args, result))
        panic("Method 'set_at(idx, value)' not found for {}", o->type()->name);
}

void interpreter::visit(ast::index_access_expr const &expr)
{
    KPP_EVAL(left, *expr.left);
    KPP_EVAL(index, *expr.index);
    m_state.pos = &expr.pos;
    m_result = get_index(left, index);
}

/**** operators ****/

static bool is_number(object_ref const &o)
{
    return o->kind() == object_kind::int_ || o->kind() == object_kind::long_ ||
           o->kind() == object_kind::double_;
}

using op = ast::binary_expr::op_kind;

/** an int that doesn't fit becomes a long; a long that doesn't fit wraps around, like in C */
static object_ref arithmetic(op kind, object_ref const &a, object_ref const &b)
{
    if (a->kind() == object_kind::double_ || b->kind() == object_kind::double_)
    {
        double x = 0, y = 0;
        obj::to_real(a, x);
        obj::to_real(b, y);
        switch (kind)
        {
        case op::add:
            return obj::real(x + y);
        case op::sub:
            return obj::real(x - y);
        case op::mul:
            return obj::real(x * y);
        case op::div:
            return obj::real(x / y);
        case op::mod:
            return obj::real(std::fmod(x, y));
        default:
            panic("the operator {} needs integers", ast::binary_expr::op_text(kind));
        }
    }

    long long x = 0, y = 0;
    obj::to_integer(a, x);
    obj::to_integer(b, y);
    auto const ux = static_cast<unsigned long long>(x);
    auto const uy = static_cast<unsigned long long>(y);
    auto const is_long = a->kind() == object_kind::long_ || b->kind() == object_kind::long_;
    auto make = [is_long](unsigned long long v)
    {
        auto const r = static_cast<long long>(v);
        return is_long ? obj::long_integer(static_cast<long>(r)) : obj::number(r);
    };
    auto shift = [&]
    {
        if (y < 0 || y > 63)
            panic("invalid shift by {}", y);
        return uy;
    };
    switch (kind)
    {
    case op::add:
        return make(ux + uy);
    case op::sub:
        return make(ux - uy);
    case op::mul:
        return make(ux * uy);
    case op::div:
        if (y == 0)
            panic("division by zero");
        return make(y == -1 ? 0 - ux : static_cast<unsigned long long>(x / y));
    case op::mod:
        if (y == 0)
            panic("modulo by zero");
        return make(y == -1 ? 0 : static_cast<unsigned long long>(x % y));
    case op::bit_and:
        return make(ux & uy);
    case op::bit_or:
        return make(ux | uy);
    case op::bit_xor:
        return make(ux ^ uy);
    case op::shift_left:
        return make(ux << shift());
    case op::shift_right:
        return make(static_cast<unsigned long long>(x >> shift()));
    default:
        panic("invalid operator");
    }
}

static int compare_numbers(object_ref const &a, object_ref const &b)
{
    if (a->kind() == object_kind::double_ || b->kind() == object_kind::double_)
    {
        double x = 0, y = 0;
        obj::to_real(a, x);
        obj::to_real(b, y);
        return x < y ? -1 : x > y ? 1 : x == y ? 0 : 2; // 2: nan
    }
    long long x = 0, y = 0;
    obj::to_integer(a, x);
    obj::to_integer(b, y);
    return x < y ? -1 : x > y;
}

bool interpreter::equals(object_ref const &a, object_ref const &b)
{
    lock locked{*this};
    static symbol const method{"equals"};
    if (is_number(a) && is_number(b))
        return compare_numbers(a, b) == 0;
    if (a == b)
        return true;
    if (a->kind() == object_kind::pointer || b->kind() == object_kind::pointer)
    {
        auto address = [](object_ref const &o) -> void const *
        {
            auto *p = as<obj::pointer_object>(o);
            auto *s = as<obj::struct_object>(o);
            if (p)
                return p->address;
            if (s && s->data)
                return s->data;
            if (o->kind() == object_kind::null)
                return nullptr;
            return o->is_object() ? static_cast<void const *>(o.get()) : &o;
        };
        return address(a) == address(b);
    }
    if (auto m = a->type()->find_method(method))
        return obj::is_true(call_function(m, a, {b}));
    if (a->kind() != b->kind())
        return false;

    check_stack();
    switch (a->kind())
    {
    case object_kind::string:
        return static_cast<obj::string_object &>(*a).value ==
               static_cast<obj::string_object &>(*b).value;
    case object_kind::array:
    {
        auto const &x = static_cast<obj::array_object &>(*a).values;
        auto const &y = static_cast<obj::array_object &>(*b).values;
        if (x.size() != y.size())
            return false;
        for (std::size_t i = 0; i < x.size() && i < y.size(); ++i)
            if (!equals(x[i], y[i]))
                return false;
        return true;
    }
    case object_kind::map:
    {
        auto &x = static_cast<obj::map_object &>(*a);
        auto &y = static_cast<obj::map_object &>(*b);
        if (x.entries().size() != y.entries().size())
            return false;
        for (auto const &[k, v] : x.entries())
        {
            auto *other = y.find(k);
            if (!other || !equals(v, *other))
                return false;
        }
        return true;
    }
    case object_kind::method:
    {
        auto const &x = static_cast<obj::method_object &>(*a);
        auto const &y = static_cast<obj::method_object &>(*b);
        return x.self == y.self && x.function == y.function;
    }
    case object_kind::objc:
        return objc::id_of(a) == objc::id_of(b);
    default:
        return false;
    }
}

bool interpreter::less_than(object_ref const &a, object_ref const &b)
{
    lock locked{*this};
    static symbol const method{"less_than"};
    if (is_number(a) && is_number(b))
        return compare_numbers(a, b) == -1;
    if (a->kind() == object_kind::string && b->kind() == object_kind::string)
        return static_cast<obj::string_object &>(*a).value <
               static_cast<obj::string_object &>(*b).value;
    args_t args{b};
    object_ref result;
    if (!a->type()->find_method(method) || !dispatch_call(a, method, args, result))
        panic("can't compare {} with {}", a->type()->name, b->type()->name);
    return obj::is_true(result);
}

object_ref interpreter::binary(op kind, object_ref const &a, object_ref const &b)
{
    lock locked{*this};
    switch (kind)
    {
    case op::equals:
        return obj::boolean(equals(a, b));
    case op::not_equals:
        return obj::boolean(!equals(a, b));
    case op::less_than:
        return obj::boolean(less_than(a, b));
    case op::greater_than:
        return obj::boolean(less_than(b, a));
    /** nan isn't less, greater nor equal to anything */
    case op::less_than_or_equal:
        if (is_number(a) && is_number(b))
            return obj::boolean(compare_numbers(a, b) <= 0);
        return obj::boolean(!less_than(b, a));
    case op::greater_than_or_equal:
        if (is_number(a) && is_number(b))
            return obj::boolean(compare_numbers(b, a) <= 0);
        return obj::boolean(!less_than(a, b));
    default:
        break;
    }

    if (is_number(a) && is_number(b))
        return arithmetic(kind, a, b);
    if (is_number(a) && kind == op::add && b->kind() == object_kind::string)
        return obj::string(to_string(a) + b->to_str());
    if (is_number(a))
        panic("can't use {} between {} and {}",
              ast::binary_expr::op_text(kind),
              a->type()->name,
              b->type()->name);

    auto const name = ast::binary_expr::op_method(kind);
    args_t args{b};
    object_ref result;
    if (!dispatch_call(a, name, args, result))
        panic("Method '{}(other)' not found for {}", name.str(), a->type()->name);
    return result;
}

void interpreter::visit(ast::binary_expr const &expr)
{
    KPP_EVAL(left, *expr.left);
    KPP_EVAL(right, *expr.right);
    m_state.pos = &expr.pos;
    m_result = binary(expr.kind, left, right);
}

void interpreter::visit(ast::logical_expr const &expr)
{
    /** like || in other dynamic languages, the result is one of the values */
    KPP_EVAL(left, *expr.left);
    if (obj::is_true(left) != expr.is_and)
    {
        m_result = std::move(left);
        return;
    }
    KPP_EVAL(right, *expr.right);
    m_result = std::move(right);
}

object_ref interpreter::make_reference(ast::expr const &target)
{
    auto reference = [](auto get, auto set)
    {
        return obj::make_object<obj::reference_object>(get, set);
    };

    if (auto *id = dynamic_cast<ast::identifier_expr const *>(&target))
        if (m_state.scope->find(id->name))
        {
            auto scope = m_state.scope;
            auto name = id->name;
            return reference(
                [scope, name]
                {
                    return *scope->find(name);
                },
                [scope, name](object_ref v)
                {
                    *scope->find(name) = std::move(v);
                });
        }

    if (auto *member = dynamic_cast<ast::member_access_expr const *>(&target))
    {
        auto o = eval(*member->obj);
        auto view = see_through(o);
        if (auto *s = as<obj::struct_object>(view); s && s->layout)
            if (auto f = s->layout->find_field(member->name.str(), s->data))
            {
                if (f->bit_width)
                    panic("bit-fields have no address");
                return obj::make_object<obj::pointer_object>(s->data + f->offset, f->type, view);
            }
        auto name = member->name;
        return reference(
            [this, o, name]
            {
                return get_member(o, name);
            },
            [this, o, name](object_ref v)
            {
                set_member(o, name, std::move(v));
            });
    }

    if (auto *access = dynamic_cast<ast::index_access_expr const *>(&target))
    {
        auto o = eval(*access->left);
        auto index = eval(*access->index);
        if (auto *p = as<obj::pointer_object>(o))
            return obj::make_object<obj::pointer_object>(element_address(*p, index), p->elem, o);
        return reference(
            [this, o, index]
            {
                return get_index(o, index);
            },
            [this, o, index](object_ref v)
            {
                set_index(o, index, std::move(v));
            });
    }
    return nullptr;
}

void interpreter::visit(ast::unary_expr const &expr)
{
    using kind = ast::unary_expr::op_kind;
    KPP_EVAL(v, *expr.operand);
    m_state.pos = &expr.pos;

    switch (expr.kind)
    {
    case kind::logical_not:
        m_result = obj::boolean(!obj::is_true(v));
        return;

    case kind::negate:
        if (is_number(v))
            m_result = v->kind() == object_kind::double_
                           ? obj::real(-v->as_double())
                           : arithmetic(op::sub, obj::integer(0), v);
        else
            m_result = call_method(v, "negate", {});
        return;

    case kind::bit_not:
        if (v->kind() == object_kind::int_ || v->kind() == object_kind::long_)
            m_result = arithmetic(op::bit_xor, v, obj::integer(-1));
        else
            m_result = call_method(v, "bit_not", {});
        return;

    case kind::address_accessor:
        if (auto *s = as<obj::struct_object>(v); s && s->layout)
        {
            m_result = obj::make_object<obj::pointer_object>(s->data, s->layout, v);
            return;
        }
        m_result = make_reference(*expr.operand);
        if (!m_result)
            panic("& only works on variables, fields, elements and structs with typed fields");
        return;
    }
}

/**** control flow ****/

void interpreter::visit(ast::return_expr const &expr)
{
    object_ref value = obj::null();
    if (expr.val)
    {
        KPP_EVAL(v, *expr.val);
        value = std::move(v);
    }
    m_state.control = flow::return_;
    m_result = std::move(value);
}

void interpreter::visit(ast::loop_control_expr const &expr)
{
    m_state.control = expr.is_break ? flow::break_ : flow::continue_;
    m_result = obj::null();
}

void interpreter::visit(ast::conditional_expr const &expr)
{
    auto run = [this](ast::block_expr const &block)
    {
        return block.needs_scope ? run_in(std::make_shared<scope>(m_state.scope), block)
                                 : run_block(block);
    };

    if (expr.cond_kind == ast::conditional_expr::kind::cond_while)
    {
        object_ref last = obj::null();
        while (true)
        {
            KPP_EVAL(cond, *expr.cond);
            if (!obj::is_true(cond))
                break;
            last = run(*expr.then_block);
            if (m_state.control == flow::return_)
                break;
            if (std::exchange(m_state.control, flow::none) == flow::break_)
                break;
        }
        m_result = std::move(last);
        return;
    }

    KPP_EVAL(cond, *expr.cond);
    if (obj::is_true(cond))
        m_result = run(*expr.then_block);
    else if (!expr.else_branch)
        m_result = obj::null();
    else if (auto *block = dynamic_cast<ast::block_expr const *>(expr.else_branch.get()))
        m_result = run(*block);
    else
        m_result = eval(*expr.else_branch);
}

static std::size_t utf8_length(char c)
{
    auto const u = static_cast<unsigned char>(c);
    return u < 0xC0 ? 1 : u < 0xE0 ? 2 : u < 0xF0 ? 3 : 4;
}

void interpreter::visit(ast::for_expr const &expr)
{
    object_ref last = obj::null();

    /** returns false to stop */
    auto step = [&](object_ref first, object_ref second)
    {
        auto env = std::make_shared<scope>(m_state.scope);
        if (expr.second)
        {
            env->values.set(expr.var, std::move(first));
            env->values.set(*expr.second, std::move(second));
        }
        else
            env->values.set(expr.var, second ? std::move(second) : std::move(first));
        last = run_in(std::move(env), *expr.block);
        if (m_state.control == flow::return_)
            return false;
        return std::exchange(m_state.control, flow::none) != flow::break_;
    };
    auto finish = [&]
    {
        m_result = std::move(last);
    };

    if (auto *range = dynamic_cast<ast::range_expr const *>(expr.iterable.get()))
    {
        KPP_EVAL(from, *range->from);
        KPP_EVAL(to, *range->to);
        long long a = 0, b = 0;
        if (!obj::to_integer(from, a) || !obj::to_integer(to, b))
            panic("ranges only work with integers");
        for (auto const start = a; a < b; ++a)
            if (!step(obj::number(a - start), obj::number(a)))
                break;
        return finish();
    }

    KPP_EVAL(values, *expr.iterable);
    switch (values->kind())
    {
    case object_kind::array:
    {
        /** the size is always checked, because the block may change the array */
        auto &list = static_cast<obj::array_object &>(*values).values;
        for (std::size_t i = 0; i < list.size(); ++i)
            if (!step(obj::number(static_cast<long long>(i)), list[i]))
                break;
        return finish();
    }
    case object_kind::map:
    {
        auto const entries = static_cast<obj::map_object &>(*values).entries();
        for (auto const &[k, v] : entries)
            if (!step(k, expr.second ? v : nullptr))
                break;
        return finish();
    }
    case object_kind::string:
    {
        auto const text = static_cast<obj::string_object &>(*values).value;
        long long index = 0;
        for (std::size_t i = 0; i < text.size();)
        {
            auto const size = utf8_length(text[i]);
            if (!step(obj::number(index++), obj::string(text.substr(i, size))))
                break;
            i += size;
        }
        return finish();
    }
    default:
        break;
    }

    /** containers of C++. The ones with two values, like std::map, give the key and the value */
    long long position = 0;
    if (ffi::iterate(*this,
                     see_through(values),
                     [&](object_ref v)
                     {
                         auto index = obj::number(position++);
                         if (expr.second && v->type()->name.starts_with("std::pair<"))
                             return step(get_member(v, "first"), get_member(v, "second"));
                         return step(index, std::move(v));
                     }))
        return finish();

    /** anything with size() and at(i) */
    static symbol const size{"size"}, at{"at"};
    if (!values->type()->find_method(size) || !values->type()->find_method(at))
        panic("can't iterate over {}: it needs the methods size(self) and at(self, i)",
              values->type()->name);
    for (long long i = 0;; ++i)
    {
        long long count = 0;
        if (!obj::to_integer(call_method(values, size, {}), count) || i >= count)
            break;
        auto index = obj::number(i);
        if (!step(index, call_method(values, at, {index})))
            break;
    }
    finish();
}

void interpreter::visit(ast::try_expr const &expr)
{
    auto const old_scope = m_state.scope;
    auto const frames = m_state.frames.size();
    object_ref error;
    try
    {
        m_result = run_in(std::make_shared<scope>(m_state.scope), *expr.block);
        return;
    }
    catch (script_error const &e)
    {
        error = e.value ? e.value : obj::make_object<obj::error_object>(e.what(), e.trace);
    }
    m_state.scope = old_scope;
    m_state.frames.resize(frames);
    m_state.control = flow::none;

    auto env = std::make_shared<scope>(m_state.scope);
    if (expr.var)
        env->values.set(*expr.var, error);
    m_result = run_in(std::move(env), *expr.handler);
}

void interpreter::visit(ast::throw_expr const &expr)
{
    KPP_EVAL(v, *expr.val);
    m_state.pos = &expr.pos;
    auto message = to_string(v);
    m_state.pos = &expr.pos;
    script_error error{message, v};
    if (auto *e = as<obj::error_object>(v); e && e->trace.empty())
        e->trace = error.trace;
    throw error;
}

/**** collections ****/

void interpreter::visit(ast::range_expr const &expr)
{
    KPP_EVAL(from, *expr.from);
    KPP_EVAL(to, *expr.to);
    long long a = 0, b = 0;
    if (!obj::to_integer(from, a) || !obj::to_integer(to, b))
        panic("ranges only work with integers");
    args_t values;
    for (; a < b; ++a)
        values.push_back(obj::number(a));
    m_result = obj::array(std::move(values));
}

void interpreter::visit(ast::array_expr const &expr)
{
    args_t values;
    if (eval_args(expr.values, values))
        m_result = obj::array(std::move(values));
}

void interpreter::visit(ast::map_expr const &expr)
{
    auto map = obj::make_object<obj::map_object>();
    for (auto const &[k, v] : expr.entries)
    {
        KPP_EVAL(key, *k);
        KPP_EVAL(value, *v);
        map->set(key, value);
    }
    m_result = map;
}

/**** structs ****/

std::string interpreter::annotation_text(ast::type_annotation const &type)
{
    if (type.computed)
        return directive_text(*type.computed);
    /** std::vector<int>& */
    if (auto const close = type.text.rfind('>'); close != std::string::npos)
        if (auto *t = resolve_type(type.text.substr(0, close + 1)); t && t->layout)
            return t->layout->name + type.text.substr(close + 1);
    return type.text;
}

std::shared_ptr<ffi::signature> interpreter::annotated_signature(function const &fn)
{
    if (fn.sig)
        return fn.sig;
    if (!fn.expr)
        panic("{} can't be called from C", fn.name);
    std::vector<std::string> params;
    for (auto const &p : fn.expr->params)
    {
        if (!p.type || p.rest)
            panic("C needs to know the types of {}: declare them, `work {}(a: int) -> int`, or use "
                  "callback(\"int (int)\", fn)",
                  fn.name.empty() ? "this function" : fn.name,
                  fn.name);
        params.push_back(annotation_text(p.type));
    }
    return std::make_shared<ffi::signature>(ffi::make_signature(
        fn.expr->ret_type ? annotation_text(fn.expr->ret_type) : "void", params));
}

/** a class that only the C++ compiler understands */
static bool is_dynamic_class(obj::type_object const *type)
{
    return type->layout && type->layout->script_type == type && type->layout->cls &&
           type->layout->cls->dynamic;
}

object_ref interpreter::construct(obj::type_object *type)
{
    for (auto *t = type; t; t = t->base)
        if (t->allocate)
            return t->allocate(type);
    return obj::make_object<obj::struct_object>(type);
}

void interpreter::init_fields(object_ref const &ins, obj::type_object *type)
{
    if (type->base)
        init_fields(ins, type->base);
    if (type->fields.empty())
        return;
    auto old = std::exchange(m_state.scope, type->env);
    struct restore
    {
        state &st;
        scope_ref &old;
        ~restore()
        {
            st.scope = std::move(old);
        }
    } guard{m_state, old};
    for (auto const &f : type->fields)
    {
        /** each instance has its own defaults, so `let items = []` isn't shared */
        if (f.in_memory)
        {
            if (f.default_value)
                ins->set_property(f.name, eval(*f.default_value));
        }
        else
            (*ins).define_slot(f.name, f.default_value ? eval(*f.default_value) : obj::null());
    }
}

object_ref interpreter::instantiate(obj::type_object *type, args_t args)
{
    lock locked{*this};
    static symbol const initialize{"initialize"}, init{"init"};
    /** extern structs are just memory, there's nothing to inherit from int */
    for (auto *t = type; t; t = t->base)
        /** the children of a C++ template are created by their constructors */
        if (t != type && is_dynamic_class(t))
            break;
        else if (t->convert && !t->allocate)
            return t->convert(*this, type->self_ref(), args);

    bool const is_objc = objc::native_base(type) != nullptr;
    auto ins = is_objc ? objc::allocate(type) : construct(type);
    init_fields(ins, type);

    if (auto m = type->find_method(initialize))
    {
        call_function(m, ins, std::move(args));
        return ins;
    }
    if (is_objc)
        return call_method(ins, init, std::move(args));
    if (args.empty())
        return ins;
    if (auto *array = as<obj::array_object>(ins))
    {
        array->values = std::move(args);
        return ins;
    }

    /** extern structs receive all the fields */
    auto const fields = ins->list_properties();
    if (!type->is_extern)
        panic("{} has no initialize method, but new received {} arguments",
              type->name,
              args.size());
    if (args.size() != fields.size())
        panic("{} expects {} fields, got {}", type->name, fields.size(), args.size());
    for (std::size_t i = 0; i < args.size(); ++i)
        set_member(ins, fields[i], args[i]);
    return ins;
}

/** the C type of a field, or null if it isn't one. The names that exist in both (string, object)
 *  are only from C in extern structs */
static ffi::ctype_ref field_type(std::string const &text, bool is_extern)
{
    if (is_extern)
        return ffi::parse_type(text);
    if (text == "string" || text == "object")
        return nullptr;
    if (auto t = ffi::types().find(text))
        return t;
    if (text.find_first_of("*[( ") != std::string::npos)
        return ffi::parse_type(text);
    return nullptr;
}

static bool is_constant_name(std::string const &name)
{
    bool letters = false;
    for (char c : name)
    {
        if (std::islower(static_cast<unsigned char>(c)))
            return false;
        letters |= std::isupper(static_cast<unsigned char>(c)) != 0;
    }
    return letters;
}

void interpreter::visit(ast::struct_expr const &expr)
{
    auto const name = expr.computed_name ? directive_text(*expr.computed_name) : expr.name;

    obj::type_object *base = obj::types().object;
    if (expr.base)
    {
        KPP_EVAL(b, *expr.base);
        m_state.pos = &expr.pos;
        base = as<obj::type_object>(b);
        if (!base)
            panic("{} can't inherit from {}, it isn't a struct", name, b->type()->name);
        if (base == obj::types().type || base == obj::types().null ||
            (base->convert && !base->allocate && !is_dynamic_class(base)) ||
            (!base->allocate && obj::types().by_name.contains(base->name) &&
             obj::types().by_name.at(base->name) == base && base != obj::types().object))
            panic("{} can't inherit from {}", name, base->name);
        if (is_dynamic_class(base) && !ffi::complete_type(*base->layout))
            panic("{} can't inherit from {}, C++ doesn't know its size", name, base->name);
    }

    /** `struct array do ... end` adds methods to the built-in type */
    auto const &builtin = obj::types().by_name;
    auto it = builtin.find(name);
    bool const extends = it != builtin.end() && !expr.base && !expr.is_extern;
    auto *type = extends ? it->second : obj::make_type(name, base);
    auto self = type->self_ref();
    if (!extends)
    {
        type->env = m_state.scope;
        type->is_extern = expr.is_extern;
    }

    /** ---- memory ---- */
    bool has_types = false;
    for (auto const &e : expr.block->body)
        if (auto *var = dynamic_cast<ast::var_decl_expr const *>(e.get()))
            has_types |= static_cast<bool>(var->type);
    if (extends && has_types)
        panic("built-in types can't have new fields");

    ffi::ctype_ref layout;
    if (has_types)
    {
        /** registered now, because a field can point to the same struct */
        layout = ffi::new_struct(name, expr.is_union);
        layout->script_type = type;
    }
    auto registry = [&](ffi::ctype_ref const &t)
    {
        ffi::types().define(name, t);
        ffi::types().define((expr.is_union ? "union " : "struct ") + name, t);
    };
    auto const previous = ffi::types().find(name);
    if (layout)
        registry(layout);

    for (auto const &e : expr.block->body)
    {
        m_state.pos = &e->pos;
        if (auto *fn = dynamic_cast<ast::function_expr const *>(e.get()))
        {
            type->methods.set(fn->name, make_function(*fn, m_state.scope, type));
            continue;
        }

        auto const &var = static_cast<ast::var_decl_expr const &>(*e);
        auto const field_name =
            var.computed_name ? directive_text(*var.computed_name) : var.name.str();
        if (!expr.is_extern && is_constant_name(field_name))
        {
            type->static_properties.set(field_name, var.val ? eval(*var.val) : obj::null());
            continue;
        }
        if (extends)
            panic("built-in types can't have new fields");

        ffi::ctype_ref ctype;
        if (var.type)
        {
            auto const text = annotation_text(var.type);
            auto *named = text.find("::") != std::string::npos ? resolve_type(text) : nullptr;
            ctype = named && named->layout ? named->layout : field_type(text, expr.is_extern);
        }
        else if (expr.is_extern)
            panic("the field {} of an extern struct needs a type", field_name);
        if (ctype)
        {
            if (ctype->kind == ffi::c_kind::void_ || ctype->kind == ffi::c_kind::function)
                panic("invalid type {} for field {}.{}", ctype->declare(), name, field_name);
            if (ctype->by_address)
                panic("field {}.{}: C++ classes can only be used through pointers",
                      name,
                      field_name);
            layout->fields.push_back({field_name, ctype, 0, 0, 0});
        }
        type->fields.push_back({field_name, var.val.get(), ctype != nullptr});
    }

    if (base->layout && !(layout && !layout->fields.empty()))
        layout = base->layout; // the same memory, with more methods
    else if (layout && !layout->fields.empty())
    {
        if (base->layout)
        {
            if (expr.is_union)
                panic("a union can't inherit");
            layout->fields.insert(layout->fields.begin(), {"", base->layout, 0, 0, 0});
            layout->by_address = base->layout->by_address;
        }
        ffi::compute_layout(*layout);
    }
    else
    {
        /** none of the types was from C */
        if (layout)
            registry(previous);
        layout = nullptr;
    }
    if (!extends)
        type->layout = layout;

    if (!extends)
    {
        if (objc::native_base(base))
        {
            objc::register_subclass(*this, type);
            type->define_method(
                "new",
                [](interpreter &in, object_ref const &self, args_t const &args)
                {
                    return in.instantiate(static_cast<obj::type_object *>(self.get()), args);
                },
                true);
        }
        define_type(name, type);
        m_state.scope->values.set(name, self);
    }
    m_result = std::move(self);
}

void interpreter::visit(ast::namespace_expr const &expr)
{
    /** opening it again adds more things */
    obj::ref<obj::module_object> module;
    if (auto *v = m_state.scope->values.find(expr.name); v && as<obj::module_object>(*v))
        module = obj::ref{as<obj::module_object>(*v)};
    else
    {
        module = obj::make_object<obj::module_object>(expr.name.str(), m_state.scope);
        m_state.scope->values.set(expr.name, module);
    }
    run_in(module->globals, *expr.block);
    m_result = module;
}

/**** text ****/

std::string interpreter::to_string(object_ref const &o)
{
    lock locked{*this};
    static symbol const to_str{"to_str"};

    /** written by the user */
    if (o->kind() != object_kind::type)
        if (auto m = o->type()->find_method(to_str); m && !is_common_method(to_str, m))
        {
            auto text = call_function(m, o, {});
            if (text->kind() == object_kind::string)
                return text->to_str();
            return to_string(text);
        }

    return default_string(o);
}

std::string interpreter::default_string(object_ref const &o)
{
    bool const nested =
        o->kind() == object_kind::array || o->kind() == object_kind::map ||
        o->kind() == object_kind::struct_;
    if (!nested)
        return o->to_str();
    if (std::find(m_printing.begin(), m_printing.end(), o.get()) != m_printing.end())
        return "...";
    check_stack();
    m_printing.push_back(o.get());
    struct pop
    {
        std::vector<object const *> &list;
        ~pop()
        {
            list.pop_back();
        }
    } guard{m_printing};

    auto show = [this](object_ref const &v)
    {
        return v->kind() == object_kind::string ? v->repr() : to_string(v);
    };
    std::string out;
    if (auto *array = as<obj::array_object>(o))
    {
        auto const values = array->values;
        for (auto const &v : values)
            out += (out.empty() ? "" : ", ") + show(v);
        return "[" + out + "]";
    }
    if (auto *map = as<obj::map_object>(o))
    {
        auto const entries = map->entries();
        for (auto const &[k, v] : entries)
            out += (out.empty() ? "" : ", ") + show(k) + ": " + show(v);
        return out.empty() ? "[:]" : "[" + out + "]";
    }
    for (auto const &name : o->list_properties())
        out += (out.empty() ? " " : ", ") + name + " = " + show(o->get_property(name));
    return o->type()->name + " {" + out + " }";
}

} // namespace kpp
