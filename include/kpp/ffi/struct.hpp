#pragma once

#include <algorithm>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <ffi.h>

#include "kpp/error.hpp"
#include "kpp/ffi/type.hpp"

namespace kpp::ffi
{

struct field_desc
{
    std::string name;
    c_type type;
    std::size_t offset;
};

struct struct_layout
{
    struct_layout(std::string name_, std::vector<std::pair<std::string, c_type>> decls)
        : name{std::move(name_)}
    {
        if (decls.empty())
            panic("extern struct {} has no fields", name);

        std::size_t offset = 0;
        std::size_t max_align = 1;

        for (auto &[field_name, field_type] : decls)
        {
            auto *t = to_ffi_type(field_type);
            if (!t || field_type == c_type::void_)
                panic("invalid type for field {}.{}", name, field_name);

            offset = align_up(offset, t->alignment);
            fields.push_back({std::move(field_name), field_type, offset});
            elements.push_back(t);

            offset += t->size;
            max_align = std::max<std::size_t>(max_align, t->alignment);
        }

        size = align_up(offset, max_align);
        elements.push_back(nullptr);

        type.size = 0;
        type.alignment = 0;
        type.type = FFI_TYPE_STRUCT;
        type.elements = elements.data();
    }

    struct_layout(struct_layout const &) = delete;
    struct_layout &operator=(struct_layout const &) = delete;

    std::string name;
    std::vector<field_desc> fields;
    std::vector<ffi_type *> elements;
    ffi_type type{};
    std::size_t size{};

private:
    static std::size_t align_up(std::size_t value, std::size_t align)
    {
        return (value + align - 1) / align * align;
    }
};

struct type_ref
{
    c_type kind{};
    std::shared_ptr<struct_layout> layout;

    ffi_type *ffi() const
    {
        return kind == c_type::struct_ ? &layout->type : to_ffi_type(kind);
    }

    std::size_t size() const
    {
        return kind == c_type::struct_ ? layout->size : ffi()->size;
    }
};

inline std::unordered_map<std::string, std::shared_ptr<struct_layout>> &struct_registry()
{
    static std::unordered_map<std::string, std::shared_ptr<struct_layout>> registry;
    return registry;
}

inline std::optional<type_ref> resolve_type(std::string_view name)
{
    if (auto c = to_c_type(name))
        return type_ref{*c, nullptr};

    auto &registry = struct_registry();

    /** "Color*": pointer to an extern struct */
    if (name.ends_with('*'))
    {
        auto it = registry.find(std::string{name.substr(0, name.size() - 1)});
        if (it == registry.end())
            return std::nullopt;
        return type_ref{c_type::pointer, it->second};
    }

    if (auto it = registry.find(std::string{name}); it != registry.end())
        return type_ref{c_type::struct_, it->second};

    return std::nullopt;
}

} // namespace kpp::ffi
