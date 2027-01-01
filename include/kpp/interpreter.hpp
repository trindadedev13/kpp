/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#pragma once

#include <cstddef>
#include <exception>
#include <filesystem>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "kpp/ast.hpp"
#include "kpp/bytecode.hpp"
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
struct interpreter final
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

    /** parses and compiles. The result lives as much as the interpreter */
    bytecode::code const &load(std::string const &source, std::string const &name);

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
    std::unordered_map<void *, weak_ref> by_address;

    /** kpp_throw was called by the native function that is running */
    bool thrown_by_c = false;

    /** set while calling `super.method()`, so C++ methods aren't dispatched virtually */
    bool calling_super = false;

    /** registers a type so it can be found by name anywhere */
    void define_type(std::string const &name, obj::type_object *type);

    /** the C type of a parameter, or of the return when `index` is the number of parameters */
    std::string annotation_text(function const &fn, std::size_t index);
    std::shared_ptr<ffi::signature> annotated_signature(function const &fn);

private:
    friend struct lock;
    friend struct unlock;
    friend struct jit::layout;

    /** how a block that was called ended */
    enum class flow
    {
        none,
        break_,
        continue_,
        return_
    };

    struct frame
    {
        /** null for the code of a file */
        std::string const *name = nullptr;
        /** null for native functions */
        bytecode::code const *code = nullptr;
        /** the next instruction */
        bytecode::instruction const *next = nullptr;
        object_ref *registers = nullptr;
        /** the end of the registers of this frame */
        object_ref *top = nullptr;
        /** the piece of the stack where they are */
        std::size_t chunk = 0;
        /** and the end of it */
        object_ref *limit = nullptr;
        object_ref const *captures = nullptr;
        /** where names are searched: a namespace that is open, or the scope of the function */
        scope *env = nullptr;
        scope *own_env = nullptr;
        object_ref callee{};
        /** who called receives the result here */
        std::uint16_t result = 0;
        /** it was called by C++ */
        bool entry = false;
        /** it's `initialize`. Who called receives the new object, which is before the registers */
        bool constructs = false;
        /** machine code that continues this function, after what it asked for is done */
        void *resume = nullptr;
    };

    /** a vector whose memory is known by the JIT */
    struct frame_stack
    {
        frame_stack() = default;
        frame_stack(frame_stack &&other) noexcept
        {
            *this = std::move(other);
        }
        frame_stack &operator=(frame_stack &&other) noexcept
        {
            std::swap(first, other.first);
            std::swap(last, other.last);
            std::swap(limit, other.limit);
            return *this;
        }
        ~frame_stack();

        frame *first = nullptr;
        frame *last = nullptr;
        frame *limit = nullptr;

        void push_back(frame &&f)
        {
            if (last == limit)
                grow();
            new (last++) frame{std::move(f)};
        }
        void pop_back()
        {
            (--last)->~frame();
        }
        std::size_t size() const
        {
            return static_cast<std::size_t>(last - first);
        }
        bool empty() const
        {
            return first == last;
        }
        frame &back()
        {
            return last[-1];
        }
        frame &operator[](std::size_t i)
        {
            return first[i];
        }
        auto rbegin() const
        {
            return std::reverse_iterator{last};
        }
        auto rend() const
        {
            return std::reverse_iterator{first};
        }

    private:
        void grow();
    };

    /** The registers of all the functions that are running. They never move */
    struct value_stack
    {
        struct chunk
        {
            std::unique_ptr<object_ref[]> values;
            std::size_t size = 0;

            object_ref *end() const
            {
                return values.get() + size;
            }
        };
        std::vector<chunk> chunks;

        /** the first registers of a chunk with space for `count`, after the chunk `i` */
        object_ref *grow(std::size_t &i, std::size_t count);
    };

    /** what changes while running; each thread has its own */
    struct state
    {
        frame_stack frames;
        value_stack stack;
        flow control = flow::none;
        /** the result of machine code called by C++ */
        object_ref returned;
        /** the instruction that machine code asked for is done, and if it has opened a frame */
        bool paused = false;
        bool entered = false;
    };

    state m_state;

    scope_ref m_builtins;
    obj::ref<obj::module_object> m_main;
    std::unordered_map<std::string, obj::ref<obj::module_object>> m_modules;
    struct loaded_program
    {
        ast::program tree;
        std::unique_ptr<bytecode::code> code;
    };
    std::vector<std::unique_ptr<loaded_program>> m_programs;
    std::unordered_map<std::string, obj::type_object *> m_types;
    std::vector<object const *> m_printing;
    /** reused by the calls to native functions */
    std::vector<args_t> m_free_args;

    static void describe_error(script_error &error);

    /**** vm.cpp ****/

    object_ref run_program(bytecode::code const &program, scope &env);
    object_ref run_function(object_ref const &callee, object_ref const &self, args_t args);
    /** opens the frame of a function whose arguments are in the stack, after one free register */
    void enter(object_ref callee, object_ref self, object_ref *args, std::size_t count, std::size_t chunk);
    object_ref call_native(object_ref const &callee, object_ref const &self, args_t const &args);
    /** runs until the last frame returns */
    object_ref run();
    /** with `single`, only one instruction: machine code asks for it */
    template <bool single>
    object_ref run_frames(std::size_t depth);
    bool handle_error(std::size_t depth, script_error const &error);
    void close_frame();
    object_ref *free_registers(std::size_t count, std::size_t &chunk);
    /** opens the frame of `initialize`, if the object is a simple one */
    bool enter_constructor(obj::type_object *type, object_ref *args, std::size_t count);
    void check_stack() const;

    frame *current_frame();
    /** where names are searched. Null when nothing is running */
    scope *current_scope();
    /** a variable of the function that is running, or a global */
    object_ref find_variable(symbol name);

    object_ref make_closure(bytecode::code const &code, frame const &f);
    /** a struct while it's being defined */
    struct struct_builder
    {
        ast::struct_expr const &expr;
        std::string name;
        obj::type_object *base = obj::types().object;
        obj::type_object *type = nullptr;
        /** it only adds methods to a built-in type */
        bool extends = false;
        /** the memory, when some field has a type */
        ffi::ctype_ref layout{};
        /** the type that had this name before */
        ffi::ctype_ref previous{};

        void publish(ffi::ctype_ref const &t) const;
    };
    std::shared_ptr<struct_builder>
    begin_struct(ast::struct_expr const &expr, std::string name, object_ref const &base);
    void add_field(struct_builder &b, std::string const &name, object_ref const &type);
    object_ref end_struct(struct_builder &b);

    /**** interpreter.cpp ****/

    object_ref construct(obj::type_object *type);
    void init_fields(object_ref const &ins, obj::type_object *type);
    object_ref find_member(object_ref const &o, symbol name);
    object_ref static_member(object_ref const &o, symbol name);
    object_ref resolve(symbol name);
    /** the struct that an annotation like `time::tm` refers to, or null */
    obj::type_object *resolve_type(std::string const &path);
    /** the types given to a template, with the names that C++ knows */
    std::string template_args(std::string const &text);
    /** the type or variable, for a type written in the code */
    std::string annotation_text(std::string const &type);
    object_ref zero_value(std::string const &type);
    object_ref template_member(object_ref const &o, symbol name, std::string const &args, bool is_member);
    void set_static(object_ref const &o, symbol name, object_ref value);
    object_ref find_super(object_ref const &self, object_ref const &type, symbol name);
    object_ref negate(object_ref const &v);
    object_ref bit_not(object_ref const &v);
    object_ref reference_to_member(object_ref const &o, symbol name);
    object_ref reference_to_index(object_ref const &o, object_ref const &index);
    /** what `o.name()` calls. `self` is the instance, when it's a method */
    object_ref find_callee(object_ref const &o, symbol name, object_ref &self, bool &is_method);
    bool dispatch_call(object_ref const &o, symbol name, args_t &args, object_ref &result);

    object_ref run_module(obj::ref<obj::module_object> const &module, std::string const &source);
    object_ref import_module(std::string const &name);
    std::vector<std::filesystem::path> library_dirs();
    object_ref bind_declarations(ffi::declarations const &decls,
                                 std::string const &library,
                                 std::string const &name);
    /** the names were already changed to text */
    object_ref run_directive(ast::directive_expr const &expr, args_t args);
    object_ref directive_extern(ast::directive_expr const &expr, args_t const &args);
    object_ref directive_declarations(ast::directive_expr const &expr, args_t const &args);
    object_ref directive_include(ast::directive_expr const &expr, args_t const &args);
};

/** *p when p points to a struct, otherwise the object itself */
object_ref see_through(object_ref const &o);

/** methods of the built-in types, and the functions available everywhere */
void register_builtins(interpreter &in);

/** throws if `args` doesn't have between min and max values */
void check_args(char const *name, args_t const &args, std::size_t min, std::size_t max);

} // namespace kpp
