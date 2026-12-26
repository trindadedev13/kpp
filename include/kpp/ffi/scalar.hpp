#pragma once

#include <cstdint>
#include <cstring>
#include <deque>
#include <math.h>
#include <string>

#include <ffi.h>

#include "kpp/error.hpp"
#include "kpp/ffi/struct.hpp"
#include "kpp/ffi/type.hpp"
#include "kpp/object/o_bool.hpp"
#include "kpp/object/o_int.hpp"
#include "kpp/object/o_null.hpp"
#include "kpp/object/o_string.hpp"
#include "kpp/object/object.hpp"

namespace kpp::ffi
{

template <typename T>
static void put(void *dst, auto value)
{
    T v = static_cast<T>(value);
    std::memcpy(dst, &v, sizeof v);
}

template <typename T>
static T get(void const *src)
{
    T v;
    std::memcpy(&v, src, sizeof v);
    return v;
}

static std::size_t slot_size(type_ref const &t)
{
    return std::max(t.size(), sizeof(ffi_arg));
}

static void write_scalar(void *dst,
                         c_type type,
                         obj::object_ref<object> const &v,
                         std::deque<std::string> &strings)
{
    auto as_int = [&]
    {
        return obj::obj_cast<int>(*v);
    };

    switch (type)
    {
    case c_type::int8_t:
    case c_type::schar:
        put<int8_t>(dst, as_int());
        break;
    case c_type::int16_t:
    case c_type::sshort:
        put<int16_t>(dst, as_int());
        break;
    case c_type::int32_t:
    case c_type::sint:
        put<int32_t>(dst, as_int());
        break;
    case c_type::int64_t:
        put<int64_t>(dst, as_int());
        break;
    case c_type::slong:
        put<long>(dst, as_int());
        break;

    case c_type::uint8_t:
    case c_type::uchar:
        put<uint8_t>(dst, as_int());
        break;
    case c_type::uint16_t:
    case c_type::ushort:
        put<uint16_t>(dst, as_int());
        break;
    case c_type::uint32_t:
    case c_type::uint:
        put<uint32_t>(dst, as_int());
        break;
    case c_type::uint64_t:
        put<uint64_t>(dst, as_int());
        break;
    case c_type::ulong:
        put<unsigned long>(dst, as_int());
        break;

    case c_type::bool_:
        put<uint8_t>(dst, obj::is_true(v));
        break;

    case c_type::pointer:
    {
        char *ptr = nullptr;
        if (v->get_type() != obj::get_null_type())
        {
            strings.emplace_back(obj::obj_cast<std::string>(*v));
            ptr = strings.back().data();
        }
        put<char *>(dst, ptr);
        break;
    }

    case c_type::void_:
    case c_type::struct_:
        panic("unsupported ffi value type {}", to_string(type));
    }
}

static obj::object_ref<object> read_scalar(void const *src, c_type type)
{
    auto as_int = [](auto v)
    {
        return obj::make_object<obj::int_object>(static_cast<int>(v));
    };

    switch (type)
    {
    case c_type::int8_t:
    case c_type::schar:
        return as_int(get<int8_t>(src));
    case c_type::int16_t:
    case c_type::sshort:
        return as_int(get<int16_t>(src));
    case c_type::int32_t:
    case c_type::sint:
        return as_int(get<int32_t>(src));
    case c_type::int64_t:
        return as_int(get<int64_t>(src));
    case c_type::slong:
        return as_int(get<long>(src));

    case c_type::uint8_t:
    case c_type::uchar:
        return as_int(get<uint8_t>(src));
    case c_type::uint16_t:
    case c_type::ushort:
        return as_int(get<uint16_t>(src));
    case c_type::uint32_t:
    case c_type::uint:
        return as_int(get<uint32_t>(src));
    case c_type::uint64_t:
        return as_int(get<uint64_t>(src));
    case c_type::ulong:
        return as_int(get<unsigned long>(src));

    case c_type::bool_:
        return obj::make_object<obj::bool_object>(get<uint8_t>(src) != 0);

    case c_type::pointer:
    {
        auto *ptr = get<char *>(src);
        if (!ptr)
            return obj::make_object<obj::null_object>();
        return obj::make_object<obj::string_object>(ptr);
    }

    case c_type::void_:
    case c_type::struct_:
        break;
    }

    panic("unsupported ffi value type {}", to_string(type));
}

} // namespace kpp::ffi
