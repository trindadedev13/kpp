/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#pragma once

#include <cstddef>
#include <exception>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "kpp/ast.hpp"
#include "kpp/error.hpp"
#include "kpp/object.hpp"

namespace kpp
{

namespace ffi
{
struct declarations;
}

/** Runs the code.
 *
 *  Only one thread runs code of the language at a time, but the lock is released while C functions
 *  are running, so callbacks can come from any thread. Everything public takes the lock. */
struct interpreter final : private ast::expr_visitor
{
    interpreter();
    ~interpreter();
    interpreter(interpreter const &) = delete;
    interpreter &operator=(interpreter const &) = delete;

    /** Runs source code in the main module; the variables are kept between calls.
     *  All of them throw script_error */
    object_ref eval(std::string const &source, std::string const &name = "<string>");
    object_ref run_file(std::filesystem::path const &path);
    object_ref run_bundle(std::string const &main);

    object_ref call(object_ref const &callee, args_t args);
    object_ref call_method(object_ref const &self, symbol name, args_t args);
    /** `fn` must be a function_object; `self` may be null */
    object_ref call_function(object_ref const &fn, object_ref const &self, args_t args);

    /** like println shows it; uses the to_str method of the structs */
    std::string to_string(object_ref const &o);
    /** the same, without the to_str of the object itself */
    std::string default_string(object_ref const &o);
    bool equals(object_ref const &a, object_ref const &b);
    bool less_than(object_ref const &a, object_ref const &b);
    object_ref binary(ast::binary_expr::op_kind op, object_ref const &a, object_ref const &b);

    object_ref get_member(object_ref const &o, symbol name);
    void set_member(object_ref const &o, symbol name, object_ref value);
    object_ref get_index(object_ref const &o, object_ref const &index);
    void set_index(object_ref const &o, object_ref const &index, object_ref value);

    /** Type::new(args) */
    object_ref instantiate(obj::type_object *type, args_t args);

    object_ref get_global(std::string const &name);
    /** the names defined by the main module */
    std::vector<std::string> list_globals();
    void set_global(std::string const &name, object_ref value);
    void define_function(std::string const &name, native_fn fn);
    /** available in all the modules */
    void define_builtin(std::string const &name, object_ref value);

    /** where modules and libraries are searched, after the folder of the importer */
    std::vector<std::filesystem::path> search_paths;
    /** modules that don't come from the disk, used by `kpp build` */
    struct bundle
    {
        /** name -> source */
        std::map<std::string, std::string> sources;
        /** {importer, name in @import} -> name of the module */
        std::map<std::pair<std::string, std::string>, std::string> imports;
    };
    bundle bundled;
    /** the file that `@import(name)` loads, or nothing if it doesn't exist */
    std::optional<std::string> find_module(std::string const &importer, std::string const &name) const;
    /** errno after the last C function */
    int last_errno = 0;

    /** reads and parses, keeping the AST alive */
    ast::program const &load(std::string const &source, std::string const &name);

    /** ---- for the bridges with other languages ---- */

    /** the interpreter running in this moment */
    static interpreter &current();
    /** the same, null if there's none in this thread */
    static interpreter *running();

    struct lock
    {
        explicit lock(interpreter &in);
        /** doesn't change who is running, only used to touch the objects */
        explicit lock(std::nullptr_t);
        ~lock();
        lock(lock const &) = delete;

    private:
        interpreter *m_previous;
    };
    /** lets other threads run while it exists */
    struct unlock
    {
        explicit unlock(interpreter &in);
        ~unlock();
        unlock(unlock const &) = delete;

    private:
        struct impl;
        std::unique_ptr<impl> m_impl;
        interpreter &m_in;
    };

    /** an error raised inside of a callback, waiting for the C function to return */
    std::exception_ptr pending_error;
    void check_pending_error();

    /** C addresses that belong to an object: instances of C++ and Objective-C subclasses */
    std::unordered_map<void *, std::weak_ptr<object>> by_address;

    /** kpp_throw was called by the native function that is running */
    bool thrown_by_c = false;

    /** set while calling `super.method()`, so C++ methods aren't dispatched virtually */
    bool calling_super = false;

    /** registers a type so it can be found by name anywhere */
    void define_type(std::string const &name, obj::type_object *type);

    /** the type written in an annotation */
    std::string annotation_text(ast::type_annotation const &type);
    std::shared_ptr<ffi::signature> annotated_signature(function const &fn);

private:
    friend struct lock;
    friend struct unlock;

    enum class flow
    {
        none,
        break_,
        continue_,
        return_
    };

    struct frame
    {
        std::string const *name;
        source_pos const *call_site;
    };

    /** what changes while running; each thread has its own */
    struct state
    {
        scope_ref scope;
        source_pos const *pos = nullptr;
        std::vector<frame> frames;
        flow control = flow::none;
    };

    state m_state;
    object_ref m_result;

    scope_ref m_builtins;
    std::shared_ptr<obj::module_object> m_main;
    std::unordered_map<std::string, std::shared_ptr<obj::module_object>> m_modules;
    std::vector<std::unique_ptr<ast::program>> m_programs;
    std::unordered_map<std::string, obj::type_object *> m_types;
    std::vector<object const *> m_printing;

    static void describe_error(script_error &error);

    object_ref eval(ast::expr const &expr);
    object_ref run_program(ast::program const &program, scope_ref scope);
    object_ref run_block(ast::block_expr const &block);
    object_ref run_in(scope_ref scope, ast::block_expr const &block);
    /** false when break or return was used inside */
    bool eval_args(ast::exprs const &exprs, args_t &out);
    object_ref call_written(function const &fn, object_ref const &self, args_t args);
    void check_stack() const;

    object_ref construct(obj::type_object *type);
    void init_fields(object_ref const &ins, obj::type_object *type);
    object_ref find_member(object_ref const &o, symbol name);
    object_ref static_member(object_ref const &o, symbol name);
    object_ref resolve(symbol name);
    /** the struct that an annotation like `time::tm` refers to, or null */
    obj::type_object *resolve_type(std::string const &path);
    /** the types given to a template, with the names that C++ knows */
    std::string template_args(std::string const &text);
    object_ref make_reference(ast::expr const &target);
    bool dispatch_call(object_ref const &o, symbol name, args_t &args, object_ref &result);

    object_ref run_module(std::shared_ptr<obj::module_object> const &module, std::string const &source);
    object_ref import_module(std::string const &name);
    std::vector<std::filesystem::path> library_dirs() const;
    object_ref bind_declarations(ffi::declarations const &decls,
                                 std::string const &library,
                                 std::string const &name);
    std::string directive_text(ast::expr const &e);
    object_ref directive_extern(ast::directive_expr const &expr);
    object_ref directive_declarations(ast::directive_expr const &expr);
    object_ref directive_include(ast::directive_expr const &expr);

    void visit(ast::literal_expr<std::string> const &) override;
    void visit(ast::literal_expr<int> const &) override;
    void visit(ast::literal_expr<long> const &) override;
    void visit(ast::literal_expr<double> const &) override;
    void visit(ast::literal_expr<bool> const &) override;
    void visit(ast::literal_expr<std::nullptr_t> const &) override;
    void visit(ast::block_expr const &) override;
    void visit(ast::function_expr const &) override;
    void visit(ast::call_expr const &) override;
    void visit(ast::var_decl_expr const &) override;
    void visit(ast::return_expr const &) override;
    void visit(ast::loop_control_expr const &) override;
    void visit(ast::binary_expr const &) override;
    void visit(ast::logical_expr const &) override;
    void visit(ast::assignment_expr const &) override;
    void visit(ast::identifier_expr const &) override;
    void visit(ast::member_access_expr const &) override;
    void visit(ast::namespace_access_expr const &) override;
    void visit(ast::namespace_expr const &) override;
    void visit(ast::struct_expr const &) override;
    void visit(ast::conditional_expr const &) override;
    void visit(ast::for_expr const &) override;
    void visit(ast::try_expr const &) override;
    void visit(ast::throw_expr const &) override;
    void visit(ast::super_expr const &) override;
    void visit(ast::unary_expr const &) override;
    void visit(ast::range_expr const &) override;
    void visit(ast::array_expr const &) override;
    void visit(ast::map_expr const &) override;
    void visit(ast::index_access_expr const &) override;
    void visit(ast::template_expr const &) override;
    void visit(ast::directive_expr const &) override;
};

/** methods of the built-in types, and the functions available everywhere */
void register_builtins(interpreter &in);

/** throws if `args` doesn't have between min and max values */
void check_args(char const *name, args_t const &args, std::size_t min, std::size_t max);

} // namespace kpp
