/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#pragma once

#include <format>
#include <string>

#include "kpp/error.hpp"
#include "kpp/invoker.hpp"
#include "kpp/object/o_bool.hpp"
#include "kpp/object/object.hpp"

namespace kpp::obj
{

template <>
inline long obj_cast<long>(object &);

struct long_object : public object
{
    explicit long_object(long value)
        : object{get_long_type()},
          m_value(value)
    {
        register_methods();
    }

    std::string get_name(void) const override
    {
        return "long";
    }

    std::string to_str() const override
    {
        return std::to_string(m_value);
    }

    std::string repr() const override
    {
        return std::format("<long {}>", m_value);
    }

    long &get_value()
    {
        return m_value;
    }

private:
    void register_methods()
    {
        define_method("plus",
                      make_method("plus",
                                  [](auto self, auto const &args, invoker &)
                                  {
                                      return make_object<long_object>(obj_cast<long>(*self) +
                                                                      obj_cast<long>(*args.at(0)));
                                  }));

        define_method("minus",
                      make_method("minus",
                                  [](auto self, auto const &args, invoker &)
                                  {
                                      return make_object<long_object>(obj_cast<long>(*self) -
                                                                      obj_cast<long>(*args.at(0)));
                                  }));

        define_method("times",
                      make_method("times",
                                  [](auto self, auto const &args, invoker &)
                                  {
                                      return make_object<long_object>(obj_cast<long>(*self) *
                                                                      obj_cast<long>(*args.at(0)));
                                  }));

        define_method("div",
                      make_method("div",
                                  [](auto self, auto const &args, invoker &)
                                  {
                                      return make_object<long_object>(obj_cast<long>(*self) /
                                                                      obj_cast<long>(*args.at(0)));
                                  }));

        define_method("mod",
                      make_method("mod",
                                  [](auto self, auto const &args, invoker &)
                                  {
                                      auto rhs = obj_cast<long>(*args.at(0));
                                      if (rhs == 0)
                                          panic("modulo by zero");
                                      return make_object<long_object>(obj_cast<long>(*self) % rhs);
                                  }));

        define_method("equals",
                      make_method("equals",
                                  [](auto self, auto const &args, invoker &)
                                  {
                                      /** 5 == "5" is just false, not an error */
                                      auto other =
                                          std::dynamic_pointer_cast<long_object>(args.at(0));
                                      return make_object<bool_object>(
                                          other && obj_cast<long>(*self) == obj_cast<long>(*other));
                                  }));

        define_method("less_than",
                      make_method("less_than",
                                  [](auto self, auto const &args, invoker &)
                                  {
                                      return make_object<bool_object>(obj_cast<long>(*self) <
                                                                      obj_cast<long>(*args.at(0)));
                                  }));
    }

    long m_value;
};

template <>
inline long obj_cast<long>(object &value)
{
    return static_cast<long_object &>(value).get_value();
}

} // namespace kpp::obj