/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include "kpp/object/o_struct.hpp"

#include <format>
#include <string>
#include <utility>
#include <vector>

#include "kpp/ast.hpp"
#include "kpp/object/o_bool.hpp"
#include "kpp/object/o_null.hpp"
#include "kpp/object/o_string.hpp"

namespace kpp::obj
{

std::string struct_object::get_name() const
{
    return get_type_c()->get_name();
}

std::string
struct_object::to_str(std::size_t indent) const
{
    std::string padding(indent, ' ');
    std::string child_padding(indent + 4, ' ');

    std::string res = get_name() + " {\n";

    for (auto const &[name, value] : m_properties)
    {
        res += child_padding + name + " = ";

        if (auto const *obj = dynamic_cast<struct_object *>(value.get()))
            res += obj->to_str(indent + 4);
        else
            res += value->to_str();

        res += "\n";
    }

    res += padding + "}";
    return res;
}
std::string struct_object::repr() const
{
    return std::format("<struct {}>", get_name());
}

void struct_object::define_property(std::string const &name, object_ref<object> value)
{
    m_properties[name] = value;
}

auto struct_object::set_property(std::string const &name, object_ref<object> &value)
    -> std::expected<void, std::string>
{
    m_properties[name] = value;
    return {};
}

auto struct_object::get_property(std::string const &name)
    -> std::expected<object_ref<object>, std::string>
{
    if (auto it = m_properties.find(name); it != m_properties.end())
        return it->second;

    if (auto ty = get_type())
        if (auto it = ty->properties.find(name); it != ty->properties.end())
            return it->second;

    return std::unexpected{std::format("undefined property: {}", name)};
}

std::vector<std::string> struct_object::list_property_names() const
{
    std::vector<std::string> out;
    out.reserve(m_properties.size());
    for (auto const &[name, _] : m_properties)
        out.push_back(name);
    return out;
}

void struct_object::register_methods(void)
{
    define_method("get_property",
                  make_method("get_property",
                              [](object_ref<object> self,
                                 std::vector<object_ref<object>> const &args,
                                 ast::expr_visitor &) -> object_ref<object>
                              {
                                  auto &s = static_cast<struct_object &>(*self);
                                  auto name = obj_cast<std::string>(*args.at(0));
                                  auto r = s.get_property(name);
                                  if (!r)
                                      return make_object<null_object>();
                                  return *r;
                              }));

    define_method("set_property",
                  make_method("set_property",
                              [](object_ref<object> self,
                                 std::vector<object_ref<object>> const &args,
                                 ast::expr_visitor &) -> object_ref<object>
                              {
                                  auto &s = static_cast<struct_object &>(*self);
                                  auto name = obj_cast<std::string>(*args.at(0));
                                  auto value = args.at(1);
                                  (void)s.set_property(name, value);
                                  return value;
                              }));

    define_method("has_property",
                  make_method("has_property",
                              [](object_ref<object> self,
                                 std::vector<object_ref<object>> const &args,
                                 ast::expr_visitor &) -> object_ref<object>
                              {
                                  auto &s = static_cast<struct_object &>(*self);
                                  auto name = obj_cast<std::string>(*args.at(0));
                                  bool has = s.get_property(name).has_value();
                                  return make_object<bool_object>(has);
                              }));

    define_method("list_properties",
                  make_method("list_properties",
                              [](object_ref<object> self,
                                 std::vector<object_ref<object>> const &,
                                 ast::expr_visitor &) -> object_ref<object>
                              {
                                  auto &s = static_cast<struct_object &>(*self);
                                  std::string res;
                                  for (auto const &name : s.list_property_names())
                                  {
                                      if (!res.empty())
                                          res += ", ";
                                      res += name;
                                  }
                                  return make_object<string_object>(res);
                              }));
}

} // namespace kpp::obj
