#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

#include <ffi.h>

#include "kpp/error.hpp"
#include "kpp/ffi/struct.hpp"
#include "kpp/ffi/type.hpp"
#include "kpp/object/object.hpp"
#include "kpp/object/o_bool.hpp"
#include "kpp/object/o_int.hpp"
#include "kpp/object/o_null.hpp"
#include "kpp/object/o_string.hpp"
#include "kpp/object/o_struct.hpp"

namespace kpp::ffi
{

struct fn
{
    fn(std::vector<type_ref> params_, type_ref ret_, void *sym_)
        : m_sym(sym_),
          m_ret(std::move(ret_)),
          m_params(std::move(params_))
    {
        if (!m_sym)
            panic("sym is nullptr");

        for (auto const &p : m_params)
            m_arg_types.push_back(p.ffi());

        if (ffi_prep_cif(&m_cif,
                         FFI_DEFAULT_ABI,
                         static_cast<unsigned>(m_arg_types.size()),
                         m_ret.ffi(),
                         m_arg_types.data()) != FFI_OK)
        {
            panic("ffi_prep_cif failed");
        }
    }

    obj::object_ref<object> call(std::vector<obj::object_ref<object>> const &args)
    {
        if (args.size() != m_params.size())
            panic("expected {} arguments, got {}", m_params.size(), args.size());

        m_storage.clear();
        m_strings.clear();
        m_values.clear();

        for (std::size_t i = 0; i < args.size(); ++i)
        {
            auto &buf = m_storage.emplace_back(slot_size(m_params[i]));
            write(buf.data(), m_params[i], args[i]);
            m_values.push_back(buf.data());
        }

        std::vector<std::byte> ret(slot_size(m_ret) + 16);
        ffi_call(&m_cif,
                 FFI_FN(m_sym),
                 m_ret.kind == c_type::void_ ? nullptr : ret.data(),
                 m_values.data());

        return read(ret.data(), m_ret);
    }

private:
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

    void write_scalar(void *dst, c_type type, obj::object_ref<object> const &v)
    {
        auto as_int = [&] { return obj::obj_cast<int>(*v); };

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
                m_strings.emplace_back(obj::obj_cast<std::string>(*v));
                ptr = m_strings.back().data();
            }
            put<char *>(dst, ptr);
            break;
        }

        case c_type::void_:
        case c_type::struct_:
            panic("unsupported ffi value type {}", to_string(type));
        }
    }

    void write(void *dst, type_ref const &t, obj::object_ref<object> const &v)
    {
        if (t.kind != c_type::struct_)
        {
            write_scalar(dst, t.kind, v);
            return;
        }

        auto *base = static_cast<std::byte *>(dst);
        for (auto const &f : t.layout->fields)
        {
            auto prop = v->get_property(f.name);
            if (!prop)
                panic("missing field {} for struct {}", f.name, t.layout->name);

            write_scalar(base + f.offset, f.type, *prop);
        }
    }

    static obj::object_ref<object> read_scalar(void const *src, c_type type)
    {
        auto as_int = [](auto v) { return obj::make_object<obj::int_object>(static_cast<int>(v)); };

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

    static obj::object_ref<object> read(void const *src, type_ref const &t)
    {
        if (t.kind == c_type::void_)
            return obj::make_object<obj::null_object>();

        if (t.kind != c_type::struct_)
            return read_scalar(src, t.kind);

        auto type = obj::deftypes.user_types.at(t.layout->name);
        auto ins = obj::make_object<obj::struct_object>(type);
        auto const *base = static_cast<std::byte const *>(src);
        for (auto const &f : t.layout->fields)
            ins->define_property(f.name, read_scalar(base + f.offset, f.type));

        return ins;
    }

    void *m_sym{};
    ffi_cif m_cif{};

    type_ref m_ret;
    std::vector<type_ref> m_params;
    std::vector<ffi_type *> m_arg_types;

    std::vector<std::vector<std::byte>> m_storage;
    std::deque<std::string> m_strings;
    std::vector<void *> m_values;
};

} // namespace kpp::ffi
