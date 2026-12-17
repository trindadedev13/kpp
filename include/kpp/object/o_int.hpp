/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#pragma once

#include <format>
#include <string>

#include "kpp/error.hpp"
#include "kpp/object/object.hpp"
#include "kpp/object/o_bool.hpp"

namespace kpp::obj
{

template <>
inline int obj_cast<int>(object &value);

struct int_object : public object
{
    explicit int_object(int value)
        : object{get_int_type()},
          m_value(value)
    {
        register_methods();
    }

    std::string get_name(void) const override
    {
        return "int";
    }
    std::string to_str() const override
    {
        return std::to_string(m_value);
    }
    std::string repr() const override
    {
        return std::format("<int {}>", m_value);
    }

    int &get_value()
    {
        return m_value;
    }

private:
    void register_methods()
    {
        define_method("plus",
                      make_method("plus",
                                  [](auto self, auto const &args, ast::expr_visitor &)
                                  {
                                      return make_object<int_object>(obj_cast<int>(*self) +
                                                                     obj_cast<int>(*args.at(0)));
                                  }));

        define_method("minus",
                      make_method("minus",
                                  [](auto self, auto const &args, ast::expr_visitor &)
                                  {
                                      return make_object<int_object>(obj_cast<int>(*self) -
                                                                     obj_cast<int>(*args.at(0)));
                                  }));

        define_method("times",
                      make_method("times",
                                  [](auto self, auto const &args, ast::expr_visitor &)
                                  {
                                      return make_object<int_object>(obj_cast<int>(*self) *
                                                                     obj_cast<int>(*args.at(0)));
                                  }));

        define_method("div",
                      make_method("div",
                                  [](auto self, auto const &args, ast::expr_visitor &)
                                  {
                                      return make_object<int_object>(obj_cast<int>(*self) /
                                                                     obj_cast<int>(*args.at(0)));
                                  }));

        define_method("mod",
                      make_method("mod",
                                  [](auto self, auto const &args, ast::expr_visitor &)
                                  {
                                      auto rhs = obj_cast<int>(*args.at(0));
                                      if (rhs == 0)
                                          panic("modulo by zero");
                                      return make_object<int_object>(obj_cast<int>(*self) % rhs);
                                  }));

        define_method("equals",
                      make_method("equals",
                                  [](auto self, auto const &args, ast::expr_visitor &)
                                  {
                                      /** 5 == "5" is just false, not an error */
                                      auto other = std::dynamic_pointer_cast<int_object>(args.at(0));
                                      return make_object<bool_object>(
                                          other && obj_cast<int>(*self) == obj_cast<int>(*other));
                                  }));

        define_method("less_than",
                      make_method("less_than",
                                  [](auto self, auto const &args, ast::expr_visitor &)
                                  {
                                      return make_object<bool_object>(obj_cast<int>(*self) <
                                                                      obj_cast<int>(*args.at(0)));
                                  }));
    }

    int m_value;
};

template <>
inline int obj_cast<int>(object &value)
{
    return static_cast<int_object &>(value).get_value();
}

} // namespace kpp::obj