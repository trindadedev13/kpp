#pragma once

#include <format>
#include <memory>
#include <string>
#include <unordered_map>

#include "kpp/object/object.hpp"

namespace kpp
{

struct scope
{
    void define(std::string name, obj::object_ref<object> obj)
    {
        m_values->emplace(std::move(name), obj);
    }

    std::expected<void, std::string> set(std::string const &name, obj::object_ref<object> obj)
    {
        auto it = m_values->find(name);
        if (it == m_values->end())
            return std::unexpected{std::format("no object {} in current scopes", name)};

        it->second = obj;
        return {};
    }

    bool contains(std::string const &name) const
    {
        return m_values->contains(name);
    }

    obj::object_ref<object> &get(std::string const &name)
    {
        return m_values->at(name);
    }

private:
    using values_map = std::unordered_map<std::string, obj::object_ref<object>>;
    std::shared_ptr<values_map> m_values = std::make_shared<values_map>();
};

} // namespace kpp