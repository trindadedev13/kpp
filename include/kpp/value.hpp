/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
/*
 * A value of the language. Numbers, booleans and null are stored directly, without any memory of
 * their own. Everything else is an object with a reference count.
 */
#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "kpp/symbol.hpp"

namespace kpp
{

struct object;
namespace jit
{
/** knows where everything is in memory */
struct layout;
}
namespace obj
{
struct type_object;
}

/** what the value is, checked instead of using dynamic_cast. The first ones have no object */
enum class object_kind : std::uint8_t
{
    none, // there's no value, like a null pointer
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
    boxed, // only seen by C, see kpp.h
    owner, // keeps something of C++ alive
    cell,  // a variable shared between functions, see bytecode.hpp
};

/** the reference count, separated so values can be copied without knowing what an object is */
struct object_base
{
    virtual ~object_base() = default;
    object_base() = default;
    object_base(object_base const &) = delete;
    object_base &operator=(object_base const &) = delete;

    void retain()
    {
        if (has_threads) [[unlikely]]
            __atomic_add_fetch(&m_refs, 1, __ATOMIC_RELAXED);
        else
            ++m_refs;
    }
    void release()
    {
        auto const left = has_threads ? __atomic_sub_fetch(&m_refs, 1, __ATOMIC_ACQ_REL) : --m_refs;
        if (left == 0)
            destroy();
    }

    /** Becomes true when a second thread uses the language. Only one runs at a time, but C code can
     *  drop its references without the lock */
    static inline bool has_threads = false;

protected:
    friend struct weak_ref;
    friend struct jit::layout;
    /** says if the object is still alive, after it's gone */
    struct weak_state
    {
        object_base *object;
        std::uint32_t refs;
    };
    weak_state *m_weak = nullptr;
    /** starts with the one of who creates it */
    std::uint32_t m_refs = 1;

private:
    void destroy();
};

struct object_ref
{
    object_ref() = default;
    object_ref(std::nullptr_t)
    {
    }
    /** another reference */
    explicit object_ref(object *o);
    /** takes the reference that `o` was created with */
    static object_ref adopt(object *o);

    object_ref(object_ref const &other)
        : m_data{other.m_data},
          m_kind{other.m_kind}
    {
        if (is_object())
            counted()->retain();
    }
    object_ref(object_ref &&other) noexcept
        : m_data{other.m_data},
          m_kind{std::exchange(other.m_kind, object_kind::none)}
    {
    }
    object_ref &operator=(object_ref const &other)
    {
        return *this = object_ref{other};
    }
    object_ref &operator=(object_ref &&other) noexcept
    {
        if (this == &other)
            return *this;
        /** the old one is destroyed in the end, because its destructor may use this variable */
        auto const old = m_data;
        auto const kind = m_kind;
        m_data = other.m_data;
        m_kind = std::exchange(other.m_kind, object_kind::none);
        if (is_object(kind))
            old.object->release();
        return *this;
    }
    ~object_ref()
    {
        if (is_object())
            counted()->release();
    }

    static object_ref null()
    {
        return {{}, object_kind::null};
    }
    static object_ref boolean(bool v)
    {
        return {{.boolean = v}, object_kind::boolean};
    }
    static object_ref integer(int v)
    {
        return {{.integer = v}, object_kind::int_};
    }
    static object_ref long_integer(long v)
    {
        return {{.long_integer = v}, object_kind::long_};
    }
    static object_ref real(double v)
    {
        return {{.real = v}, object_kind::double_};
    }

    object_kind kind() const
    {
        return m_kind;
    }
    bool is(object_kind k) const
    {
        return m_kind == k;
    }
    bool is_object() const
    {
        return is_object(m_kind);
    }
    explicit operator bool() const
    {
        return m_kind != object_kind::none;
    }

    /** only when the kind is the right one */
    bool as_bool() const
    {
        return m_data.boolean;
    }
    int as_int() const
    {
        return m_data.integer;
    }
    long as_long() const
    {
        return m_data.long_integer;
    }
    double as_double() const
    {
        return m_data.real;
    }

    /** null when it's stored here */
    object *get() const;
    object &operator*() const;

    /** What all values can do. `v->type()` works with any of them */
    object_ref const *operator->() const
    {
        return this;
    }
    obj::type_object *type() const;
    std::string to_str() const;
    std::string repr() const;
    object_ref get_property(symbol name) const;
    bool set_property(symbol name, object_ref value) const;
    std::vector<std::string> list_properties() const;

    /** the same object, or the same number */
    bool operator==(object_ref const &other) const
    {
        if (m_kind != other.m_kind)
            return false;
        switch (m_kind)
        {
        case object_kind::none:
        case object_kind::null:
            return true;
        case object_kind::boolean:
            return m_data.boolean == other.m_data.boolean;
        case object_kind::int_:
            return m_data.integer == other.m_data.integer;
        case object_kind::long_:
            return m_data.long_integer == other.m_data.long_integer;
        case object_kind::double_:
            return m_data.real == other.m_data.real;
        default:
            return m_data.object == other.m_data.object;
        }
    }

private:
    friend struct jit::layout;
    union data
    {
        bool boolean;
        int integer;
        long long_integer;
        double real;
        object_base *object;
        unsigned char nothing[8] = {};
    };

    object_ref(data d, object_kind kind)
        : m_data{d},
          m_kind{kind}
    {
    }
    static bool is_object(object_kind kind)
    {
        return kind >= object_kind::string;
    }

    /** only when is_object(), which GCC can't always see */
    object_base *counted() const
    {
        if (!m_data.object)
            __builtin_unreachable();
        return m_data.object;
    }

    data m_data{};
    object_kind m_kind = object_kind::none;
};

using args_t = std::vector<object_ref>;

/** knows an object without keeping it alive */
struct weak_ref
{
    weak_ref() = default;
    weak_ref(object_ref const &o);
    weak_ref(weak_ref const &other)
        : m_state{other.m_state}
    {
        if (m_state)
            __atomic_add_fetch(&m_state->refs, 1, __ATOMIC_RELAXED);
    }
    weak_ref(weak_ref &&other) noexcept
        : m_state{std::exchange(other.m_state, nullptr)}
    {
    }
    weak_ref &operator=(weak_ref other) noexcept
    {
        std::swap(m_state, other.m_state);
        return *this;
    }
    ~weak_ref()
    {
        drop(m_state);
    }

    /** nothing when it was already destroyed */
    object_ref lock() const;

private:
    friend struct object_base;
    static void drop(object_base::weak_state *state)
    {
        if (state && __atomic_sub_fetch(&state->refs, 1, __ATOMIC_ACQ_REL) == 0)
            delete state;
    }
    object_base::weak_state *m_state = nullptr;
};

} // namespace kpp
