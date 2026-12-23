/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#pragma once

#include <format>
#include <string>

#include "kpp/invoker.hpp"
#include "kpp/object/o_int.hpp"
#include "kpp/object/object.hpp"

namespace kpp::obj
{

template <>
inline std::string obj_cast<std::string>(object &);

struct string_object : public object
{
    explicit string_object(std::string value)
        : object{get_string_type()},
          m_value(std::move(value))
    {
        register_methods();
    }

    std::string get_name(void) const override
    {
        return "string";
    }

    std::string to_str() const override
    {
        return m_value;
    }

    std::string repr() const override
    {
        return std::format("<string {}>", m_value);
    }

    std::string &get_value()
    {
        return m_value;
    }

private:
    void register_methods()
    {
        define_method("get_len",
                      make_method("get_len",
                                  [](auto self, auto const &, invoker &)
                                  {
                                      return make_object<int_object>(
                                          static_cast<int>(obj_cast<std::string>(*self).size()));
                                  }));

        define_method("plus",
                      make_method("plus",
                                  [](auto self, auto const &args, invoker &)
                                  {
                                      return make_object<string_object>(
                                          obj_cast<std::string>(*self) +
                                          obj_cast<std::string>(*args.at(0)));
                                  }));
    }

    std::string m_value;
};

template <>
inline std::string obj_cast<std::string>(object &value)
{
    return value.to_str();
}

} // namespace kpp::obj