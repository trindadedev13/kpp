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
#include "kpp/ffi/scalar.hpp"
#include "kpp/ffi/struct.hpp"
#include "kpp/ffi/type.hpp"
#include "kpp/object/o_bool.hpp"
#include "kpp/object/o_int.hpp"
#include "kpp/object/o_null.hpp"
#include "kpp/object/o_string.hpp"
#include "kpp/object/o_struct.hpp"
#include "kpp/object/object.hpp"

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
    /** takes a kpp `pointer` and returns the buffer of the struct it targets */
    static void *struct_address(struct_layout const &layout, obj::object_ref<object> const &v)
    {
        if (v->get_type() == obj::get_null_type())
            return nullptr;

        auto target = v->get_property("target");
        if (!target)
            panic("expected a pointer to {}, use &", layout.name);

        auto s = std::dynamic_pointer_cast<obj::struct_object>(*target);
        if (!s || s->layout().get() != &layout)
            panic("expected a pointer to {}", layout.name);

        return s->data();
    }

    void write(void *dst, type_ref const &t, obj::object_ref<object> const &v)
    {
        if (t.kind == c_type::pointer && t.layout)
        {
            put<void *>(dst, struct_address(*t.layout, v));
            return;
        }

        if (t.kind != c_type::struct_)
        {
            write_scalar(dst, t.kind, v, m_strings);
            return;
        }

        if (auto s = std::dynamic_pointer_cast<obj::struct_object>(v); s && s->layout() == t.layout)
        {
            std::memcpy(dst, s->data(), t.layout->size);
            return;
        }

        auto *base = static_cast<std::byte *>(dst);
        for (auto const &f : t.layout->fields)
        {
            auto prop = v->get_property(f.name);
            if (!prop)
                panic("missing field {} for struct {}", f.name, t.layout->name);

            write_scalar(base + f.offset, f.type, *prop, m_strings);
        }
    }

    static obj::object_ref<object> read(void const *src, type_ref const &t)
    {
        if (t.kind == c_type::void_)
            return obj::make_object<obj::null_object>();

        if (t.kind != c_type::struct_)
            return read_scalar(src, t.kind);

        auto type = obj::deftypes.user_types.at(t.layout->name);
        auto ins = obj::make_object<obj::struct_object>(type);
        ins->bind_layout(t.layout);
        std::memcpy(ins->data(), src, t.layout->size);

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
