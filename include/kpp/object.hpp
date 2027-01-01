/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
/*
 * Every value of the language is an object, always handled by an object_ref.
 */
#pragma once

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "kpp/ast.hpp"
#include "kpp/error.hpp"
#include "kpp/ffi/abi.hpp"
#include "kpp/ffi/ctype.hpp"
#include "kpp/symbol.hpp"

namespace kpp
{

struct object;
struct interpreter;
using object_ref = std::shared_ptr<object>;
using args_t = std::vector<object_ref>;

namespace obj
{
struct type_object;
struct module_object;
} // namespace obj

/** what the object is in C++, checked instead of using dynamic_cast */
enum class object_kind : std::uint8_t
{
    null,
    boolean,
    int_,
    long_,
    double_,
    string,
    array,
    map,
    block,
    function,
    method,
    type,
    module,
    struct_,
    pointer,
    reference,
    error,
    c_variable,
    objc,
};

struct object : public std::enable_shared_from_this<object>
{
    virtual ~object() = default;
    object(object const &) = delete;
    object &operator=(object const &) = delete;

    object_kind kind() const
    {
        return m_kind;
    }
    obj::type_object *type() const
    {
        return m_type;
    }

    /** simple conversion, that doesn't run any code of the language.
     *  Prefer interpreter::to_string */
    virtual std::string to_str() const
    {
        return repr();
    }
    virtual std::string repr() const;

    /** null when it doesn't exist */
    virtual object_ref get_property(symbol name);
    /** false when this object can't have it */
    virtual bool set_property(symbol name, object_ref value);
    virtual std::vector<std::string> list_properties() const;

    /** Fields of the language. Any object can have them, since structs can inherit from any type */
    std::unique_ptr<symbol_map<object_ref>> slots;
    void define_slot(symbol name, object_ref value);

    /** references held by C code, see kpp.h */
    void c_retain();
    void c_release();

    void set_type(obj::type_object *type)
    {
        m_type = type;
    }

protected:
    object(object_kind kind, obj::type_object *type)
        : m_type{type},
          m_kind{kind}
    {
    }

private:
    obj::type_object *m_type;
    object_ref m_c_self;
    std::uint32_t m_c_refs = 0;
    object_kind m_kind;
};

/** Variables of a block, function or module. The parent is where the code was written, not where
 *  it was called from. */
struct scope
{
    explicit scope(std::shared_ptr<scope> parent_ = nullptr)
        : parent{std::move(parent_)},
          module{parent ? parent->module : nullptr}
    {
    }

    symbol_map<object_ref> values;
    std::shared_ptr<scope> parent;
    obj::module_object *module;

    object_ref *find(symbol name)
    {
        for (auto *s = this; s; s = s->parent.get())
            if (auto *v = s->values.find(name))
                return v;
        return nullptr;
    }
};
using scope_ref = std::shared_ptr<scope>;

using native_fn =
    std::function<object_ref(interpreter &, object_ref const &self, args_t const &args)>;

/** Something that can be called: written in the language, in C++, or a C function */
struct function
{
    std::string name;

    /** language */
    ast::function_expr const *expr = nullptr;
    scope_ref env;

    /** native */
    native_fn native;
    /** Type::fn(x) passes x as an argument, never as self */
    bool is_static = false;

    /** the struct where it was declared, `super` starts from its parent */
    obj::type_object *owner = nullptr;

    /** C signature, when it has one */
    std::shared_ptr<ffi::signature> sig;
};

namespace obj
{

template <std::derived_from<object> T, typename... Args>
std::shared_ptr<T> make_object(Args &&...args)
{
    return std::make_shared<T>(std::forward<Args>(args)...);
}

/** the object as a T, or nullptr if it isn't one */
template <std::derived_from<object> T>
T *as(object *o)
{
    return o && o->kind() == T::object_kind_value ? static_cast<T *>(o) : nullptr;
}
template <std::derived_from<object> T>
T *as(object_ref const &o)
{
    return as<T>(o.get());
}

struct type_object : object
{
    static constexpr auto object_kind_value = object_kind::type;

    std::string name;
    type_object *base;
    /** only for C++ classes with more than one base */
    std::vector<type_object *> extra_bases;

    symbol_map<object_ref> methods; // function_object
    symbol_map<object_ref> static_properties;

    struct field
    {
        symbol name;
        ast::expr const *default_value; // may be null
        bool in_memory;                 // it's part of the C layout
    };
    std::vector<field> fields;
    /** where the default values of the fields are evaluated */
    scope_ref env;

    /** how it's stored in memory, null when there are no typed fields */
    ffi::ctype_ref layout;
    bool is_extern = false;

    /** creates an empty instance. When null, the one from the base is used */
    std::function<object_ref(type_object *)> allocate;
    /** int("10") */
    native_fn convert;

    /** used by the C++ and Objective-C bridges */
    std::shared_ptr<void> native_data;
    void *native_class = nullptr;
    /** methods which are only known at runtime */
    std::function<object_ref(symbol name, bool is_static)> dynamic_method;

    type_object(std::string name_, type_object *base_);

    std::string to_str() const override
    {
        return name;
    }
    std::string repr() const override
    {
        return "<type " + name + ">";
    }
    object_ref get_property(symbol name) override;
    bool set_property(symbol name, object_ref value) override;

    /** looks in the bases too */
    object_ref find_method(symbol name, bool is_static = false);
    object_ref *find_static(symbol name);
    bool is_a(type_object const *other) const;

    void define_method(std::string const &name, native_fn fn, bool is_static = false);
};

/** all the built-in types. They're never destroyed, like all the other types */
struct builtin_types
{
    type_object *object, *type, *null, *boolean, *int_, *long_, *double_, *string, *array, *map,
        *block, *function, *method, *module, *pointer, *reference, *error;
    std::unordered_map<std::string, type_object *> by_name;
};
builtin_types &types();

/** types live forever: objects only have a plain pointer to them */
type_object *make_type(std::string name, type_object *base);

struct null_object : object
{
    static constexpr auto object_kind_value = object_kind::null;
    null_object()
        : object{object_kind_value, types().null}
    {
    }
    std::string repr() const override
    {
        return "null";
    }
};

struct bool_object : object
{
    static constexpr auto object_kind_value = object_kind::boolean;
    explicit bool_object(bool v)
        : object{object_kind_value, types().boolean},
          value{v}
    {
    }
    std::string repr() const override
    {
        return value ? "true" : "false";
    }
    bool value;
};

struct int_object : object
{
    static constexpr auto object_kind_value = object_kind::int_;
    explicit int_object(int v)
        : object{object_kind_value, types().int_},
          value{v}
    {
    }
    std::string repr() const override
    {
        return std::to_string(value);
    }
    int value;
};

struct long_object : object
{
    static constexpr auto object_kind_value = object_kind::long_;
    explicit long_object(long v)
        : object{object_kind_value, types().long_},
          value{v}
    {
    }
    std::string repr() const override
    {
        return std::to_string(value);
    }
    long value;
};

struct double_object : object
{
    static constexpr auto object_kind_value = object_kind::double_;
    explicit double_object(double v)
        : object{object_kind_value, types().double_},
          value{v}
    {
    }
    std::string repr() const override;
    double value;
};

struct string_object : object
{
    static constexpr auto object_kind_value = object_kind::string;
    explicit string_object(std::string v)
        : object{object_kind_value, types().string},
          value{std::move(v)}
    {
    }
    std::string to_str() const override
    {
        return value;
    }
    std::string repr() const override;
    std::string value;
};

struct array_object : object
{
    static constexpr auto object_kind_value = object_kind::array;
    explicit array_object(args_t v = {}, type_object *type = types().array)
        : object{object_kind_value, type},
          values{std::move(v)}
    {
    }
    args_t values;
};

/** keeps the insertion order */
struct map_object : object
{
    static constexpr auto object_kind_value = object_kind::map;
    explicit map_object(type_object *type = types().map)
        : object{object_kind_value, type}
    {
    }

    std::vector<std::pair<object_ref, object_ref>> const &entries() const
    {
        return m_entries;
    }
    object_ref *find(object_ref const &key);
    void set(object_ref const &key, object_ref value);
    bool remove(object_ref const &key);
    void clear();

private:
    /** 1, 1L and 1.0 are the same key; other objects are compared by identity */
    static std::string encode(object_ref const &key);

    std::vector<std::pair<object_ref, object_ref>> m_entries;
    std::unordered_map<std::string, std::size_t> m_index;
};

struct block_object : object
{
    static constexpr auto object_kind_value = object_kind::block;
    block_object(ast::block_expr const *block_, scope_ref env_)
        : object{object_kind_value, types().block},
          block{block_},
          env{std::move(env_)}
    {
    }
    ast::block_expr const *block;
    scope_ref env;
};

struct function_object : object
{
    static constexpr auto object_kind_value = object_kind::function;
    explicit function_object(kpp::function fn_)
        : object{object_kind_value, types().function},
          fn{std::move(fn_)}
    {
    }
    std::string repr() const override
    {
        return "<function " + (fn.name.empty() ? "<anonymous>" : fn.name) + ">";
    }
    kpp::function fn;

    /** the C function pointers created for it, valid while the function is alive */
    std::vector<std::pair<std::shared_ptr<ffi::signature>, std::unique_ptr<ffi::closure>>> closures;
};

/** a function with its self */
struct method_object : object
{
    static constexpr auto object_kind_value = object_kind::method;
    method_object(object_ref self_, object_ref fn_, bool from_type_ = false)
        : object{object_kind_value, types().method},
          self{std::move(self_)},
          function{std::move(fn_)},
          from_type{from_type_}
    {
    }
    kpp::function const &fn() const
    {
        return static_cast<function_object &>(*function).fn;
    }
    std::string repr() const override
    {
        return "<method " + fn().name + ">";
    }
    object_ref self;
    object_ref function;
    /** Type::method, where the first argument may be the instance */
    bool from_type;
    std::vector<std::pair<std::shared_ptr<ffi::signature>, std::unique_ptr<ffi::closure>>> closures;
};

/** a file, a namespace, or the declarations of a C library */
struct module_object : object
{
    static constexpr auto object_kind_value = object_kind::module;
    explicit module_object(std::string path_, scope_ref parent = nullptr)
        : object{object_kind_value, types().module},
          path{std::move(path_)},
          globals{std::make_shared<scope>(std::move(parent))}
    {
    }
    std::string repr() const override
    {
        return "<module " + path + ">";
    }
    object_ref get_property(symbol name) override;
    std::vector<std::string> list_properties() const override;

    std::string path;
    scope_ref globals;
    bool loading = false;
};

/** An instance of a struct.
 *
 *  The typed fields live in a block of memory with the exact layout of a C struct. That memory
 *  may belong to someone else: an array of structs, another struct, or C itself. */
struct struct_object : object
{
    static constexpr auto object_kind_value = object_kind::struct_;

    explicit struct_object(type_object *type);
    /** a view of existing memory. `owner` is kept alive while the view exists */
    struct_object(type_object *type, ffi::ctype_ref layout, void *address, object_ref owner);
    ~struct_object() override;

    std::string repr() const override;
    object_ref get_property(symbol name) override;
    bool set_property(symbol name, object_ref value) override;
    std::vector<std::string> list_properties() const override;

    ffi::ctype_ref layout;
    std::byte *data = nullptr;
    object_ref owner;
    /** things that C needs while they're in a field, such as strings */
    std::map<std::string, std::shared_ptr<void>> keep_alive;
    /** set after a C++ constructor runs: called with `data` when the object dies */
    std::function<void(void *)> destructor;

private:
    std::vector<ffi::memory_block> m_storage;
};

struct pointer_object : object
{
    static constexpr auto object_kind_value = object_kind::pointer;
    pointer_object(void *address_, ffi::ctype_ref elem_, object_ref owner_ = nullptr)
        : object{object_kind_value, types().pointer},
          address{address_},
          elem{std::move(elem_)},
          owner{std::move(owner_)}
    {
    }
    std::string repr() const override;
    object_ref get_property(symbol name) override;
    bool set_property(symbol name, object_ref value) override;

    void *address;
    ffi::ctype_ref elem;
    /** whoever owns the memory */
    object_ref owner;
    std::map<std::size_t, std::shared_ptr<void>> keep_alive;
};

/** memory allocated by pointer::alloc */
struct buffer
{
    explicit buffer(std::size_t size)
        : storage(size / sizeof(ffi::memory_block) + 1)
    {
    }
    std::vector<ffi::memory_block> storage;
};

/** `&variable`. When it's given to C, a temporary with the right type is used and then copied
 *  back to the variable */
struct reference_object : object
{
    static constexpr auto object_kind_value = object_kind::reference;
    reference_object(std::function<object_ref()> get_, std::function<void(object_ref)> set_)
        : object{object_kind_value, types().reference},
          get{std::move(get_)},
          set{std::move(set_)}
    {
    }
    object_ref get_property(symbol name) override;
    bool set_property(symbol name, object_ref value) override;
    std::function<object_ref()> get;
    std::function<void(object_ref)> set;
};

/** the `e` of catch (e), when the error came from the runtime */
struct error_object : object
{
    static constexpr auto object_kind_value = object_kind::error;
    explicit error_object(std::string message_,
                          std::vector<std::string> trace_ = {},
                          type_object *type = types().error)
        : object{object_kind_value, type},
          message{std::move(message_)},
          trace{std::move(trace_)}
    {
    }
    std::string to_str() const override
    {
        return message;
    }
    object_ref get_property(symbol name) override;
    bool set_property(symbol name, object_ref value) override;

    std::string message;
    std::vector<std::string> trace;
};

/** global variable of a C library: reads and writes go directly to its memory */
struct c_variable_object : object
{
    static constexpr auto object_kind_value = object_kind::c_variable;
    c_variable_object(std::function<void *()> address_, ffi::ctype_ref type_)
        : object{object_kind_value, types().object},
          address{std::move(address_)},
          ctype{std::move(type_)}
    {
    }
    std::function<void *()> address;
    ffi::ctype_ref ctype;
    std::shared_ptr<void> keep_alive;
};

object_ref const &null();
object_ref const &boolean(bool v);
object_ref integer(int v);
/** int when it fits, long otherwise */
object_ref number(long long v);
object_ref long_integer(long v);
object_ref real(double v);
object_ref string(std::string v);
object_ref array(args_t v = {});
object_ref native_function(std::string name, native_fn fn, bool is_static = false);

/** null, false and 0 are false, everything else is true */
bool is_true(object_ref const &o);

/** any number (or bool) as an integer; false if it isn't one */
bool to_integer(object_ref const &o, long long &out);
bool to_real(object_ref const &o, double &out);

} // namespace obj
} // namespace kpp
