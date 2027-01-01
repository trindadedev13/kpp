/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include <charconv>
#include <climits>
#include <cmath>
#include <limits>
#include <locale>
#include <random>
#include <sstream>
#include <version>

#include "helpers.hpp"

namespace kpp::builtins
{

static double real_arg(char const *name, object_ref const &v)
{
    double d = 0;
    if (!obj::to_real(v, d))
        panic("{} expects a number, got {}", name, v->type()->name);
    return d;
}

/** a double that may not fit in an integer */
static long long truncate(double d)
{
    if (std::isnan(d) || d >= 9223372036854775808.0 || d < -9223372036854775808.0)
        panic("{} can't be converted to an integer", obj::real(d)->repr());
    return static_cast<long long>(d);
}

static std::string trimmed(std::string const &s)
{
    auto const from = s.find_first_not_of(" \t\r\n");
    if (from == std::string::npos)
        return "";
    return s.substr(from, s.find_last_not_of(" \t\r\n") - from + 1);
}

static object_ref parse_integer(std::string const &text, int base)
{
    auto s = trimmed(text);
    bool const negative = s.starts_with('-');
    if (negative || s.starts_with('+'))
        s.erase(0, 1);
    if (s.size() > 2 && s[0] == '0' && (base == 10 || base == 16) && (s[1] == 'x' || s[1] == 'X'))
    {
        s.erase(0, 2);
        base = 16;
    }
    unsigned long long v = 0;
    auto const r = std::from_chars(s.data(), s.data() + s.size(), v, base);
    if (r.ec == std::errc::result_out_of_range ||
        (r.ec == std::errc{} &&
         v > static_cast<unsigned long long>(LLONG_MAX) + (negative ? 1ULL : 0ULL)))
        panic("the number \"{}\" is too big", text);
    if (r.ec != std::errc{} || r.ptr != s.data() + s.size())
        panic("\"{}\" is not an integer", text);
    return obj::number(static_cast<long long>(negative ? 0 - v : v));
}

static object_ref to_integer_object(char const *name, args_t const &args)
{
    check_args(name, args, 1, 2);
    auto const &v = args[0];
    if (auto *s = as<obj::string_object>(v))
    {
        auto const base = args.size() > 1 ? integer_arg(name, args[1]) : 10;
        if (base < 2 || base > 36)
            panic("invalid base {}", base);
        return parse_integer(s->value, static_cast<int>(base));
    }
    if (auto *d = as<obj::double_object>(v))
        return obj::number(truncate(d->value));
    if (auto *p = as<obj::pointer_object>(v))
        return obj::long_integer(static_cast<long>(reinterpret_cast<std::intptr_t>(p->address)));
    long long i = 0;
    if (!obj::to_integer(v, i))
        panic("{} can't be converted to {}", v->type()->name, name);
    return obj::number(i);
}

/** false if there's anything besides the number */
static bool parse_real(std::string const &text, double &out)
{
#if defined(__cpp_lib_to_chars)
    auto const r = std::from_chars(text.data(), text.data() + text.size(), out);
    return r.ec == std::errc{} && r.ptr == text.data() + text.size();
#else
    /** the libc++ of Apple doesn't have from_chars for double */
    std::istringstream stream{text};
    stream.imbue(std::locale::classic());
    return !text.empty() && text[0] != '+' && stream >> out && stream.peek() == EOF;
#endif
}

static object_ref to_double_object(args_t const &args)
{
    check_args("double", args, 1, 1);
    if (auto *s = as<obj::string_object>(args[0]))
    {
        auto const text = trimmed(s->value);
        double d = 0;
        if (!parse_real(text, d))
            panic("\"{}\" is not a number", s->value);
        return obj::real(d);
    }
    return obj::real(real_arg("double", args[0]));
}

void register_numbers(interpreter &)
{
    auto &types = obj::types();
    types.int_->convert = [](interpreter &, object_ref const &, args_t const &args)
    {
        return to_integer_object("int", args);
    };
    types.long_->convert = [](interpreter &, object_ref const &, args_t const &args)
    {
        long long v = 0;
        obj::to_integer(to_integer_object("long", args), v);
        return obj::long_integer(static_cast<long>(v));
    };
    types.double_->convert = [](interpreter &, object_ref const &, args_t const &args)
    {
        return to_double_object(args);
    };

    for (auto *type : {types.int_, types.long_, types.double_})
    {
        using op = ast::binary_expr::op_kind;
        for (auto kind : {op::add,
                          op::sub,
                          op::mul,
                          op::div,
                          op::mod,
                          op::bit_and,
                          op::bit_or,
                          op::bit_xor,
                          op::shift_left,
                          op::shift_right,
                          op::less_than,
                          op::equals})
        {
            auto const name =
                kind == op::equals
                    ? std::string{"equals"}
                    : kind == op::less_than ? std::string{"less_than"}
                                            : ast::binary_expr::op_method(kind).str();
            type->define_method(name,
                                [kind, name](
                                    interpreter &in, object_ref const &self, args_t const &args)
                                {
                                    check_args(name.c_str(), args, 1, 1);
                                    return in.binary(kind, self, args[0]);
                                });
        }
        type->define_method("to_int",
                            [](interpreter &, object_ref const &self, args_t const &args)
                            {
                                check_args("to_int", args, 0, 0);
                                return to_integer_object("int", {self});
                            });
        type->define_method("to_double",
                            [](interpreter &, object_ref const &self, args_t const &args)
                            {
                                check_args("to_double", args, 0, 0);
                                return to_double_object({self});
                            });
        type->define_method(
            "abs",
            [](interpreter &, object_ref const &self, args_t const &args)
            {
                check_args("abs", args, 0, 0);
                if (self->kind() == object_kind::double_)
                    return obj::real(std::fabs(real_arg("abs", self)));
                long long v = 0;
                obj::to_integer(self, v);
                return obj::number(
                    v < 0 ? static_cast<long long>(0 - static_cast<unsigned long long>(v)) : v);
            });
    }
}

/** math::sin(x), math::pi */
static object_ref make_math()
{
    auto math = obj::make_object<obj::module_object>("math");
    auto &values = math->globals->values;
    values.set("pi", obj::real(3.141592653589793));
    values.set("e", obj::real(2.718281828459045));
    values.set("inf", obj::real(std::numeric_limits<double>::infinity()));
    values.set("nan", obj::real(std::numeric_limits<double>::quiet_NaN()));
    values.set("INT_MAX", obj::integer(INT_MAX));
    values.set("INT_MIN", obj::integer(INT_MIN));
    values.set("LONG_MAX", obj::long_integer(LONG_MAX));
    values.set("LONG_MIN", obj::long_integer(LONG_MIN));

    auto def = [&](char const *name, native_fn fn)
    {
        values.set(name, obj::native_function(name, std::move(fn), true));
    };
    struct unary
    {
        char const *name;
        double (*fn)(double);
    };
    for (auto const &[name, fn] : {unary{"sin", std::sin},
                                   unary{"cos", std::cos},
                                   unary{"tan", std::tan},
                                   unary{"asin", std::asin},
                                   unary{"acos", std::acos},
                                   unary{"atan", std::atan},
                                   unary{"exp", std::exp},
                                   unary{"log", std::log},
                                   unary{"log2", std::log2},
                                   unary{"log10", std::log10},
                                   unary{"sqrt", std::sqrt},
                                   unary{"cbrt", std::cbrt}})
        def(name,
            [name, fn](interpreter &, object_ref const &, args_t const &args)
            {
                check_args(name, args, 1, 1);
                return obj::real(fn(real_arg(name, args[0])));
            });
    /** integers when possible */
    for (auto const &[name, fn] :
         {unary{"floor", std::floor}, unary{"ceil", std::ceil}, unary{"round", std::round}})
        def(name,
            [name, fn](interpreter &, object_ref const &, args_t const &args)
            {
                check_args(name, args, 1, 1);
                if (args[0]->kind() != object_kind::double_)
                {
                    real_arg(name, args[0]);
                    return args[0];
                }
                return obj::number(truncate(fn(real_arg(name, args[0]))));
            });
    def("atan2",
        [](interpreter &, object_ref const &, args_t const &args)
        {
            check_args("atan2", args, 2, 2);
            return obj::real(std::atan2(real_arg("atan2", args[0]), real_arg("atan2", args[1])));
        });
    def("pow",
        [](interpreter &in, object_ref const &, args_t const &args)
        {
            check_args("pow", args, 2, 2);
            long long n = 0;
            if (args[0]->kind() != object_kind::double_ &&
                args[1]->kind() != object_kind::double_ && obj::to_integer(args[1], n) && n >= 0)
            {
                real_arg("pow", args[0]);
                auto result = obj::integer(1);
                auto base = args[0];
                using op = ast::binary_expr::op_kind;
                for (; n; n >>= 1)
                {
                    if (n & 1)
                        result = in.binary(op::mul, result, base);
                    if (n > 1)
                        base = in.binary(op::mul, base, base);
                }
                return result;
            }
            return obj::real(std::pow(real_arg("pow", args[0]), real_arg("pow", args[1])));
        });
    def("min",
        [](interpreter &in, object_ref const &, args_t const &args)
        {
            check_args("min", args, 1, SIZE_MAX);
            auto best = args[0];
            for (auto const &v : args)
                if (in.less_than(v, best))
                    best = v;
            return best;
        });
    def("max",
        [](interpreter &in, object_ref const &, args_t const &args)
        {
            check_args("max", args, 1, SIZE_MAX);
            auto best = args[0];
            for (auto const &v : args)
                if (in.less_than(best, v))
                    best = v;
            return best;
        });

    static std::mt19937_64 engine{std::random_device{}()};
    def("seed",
        [](interpreter &, object_ref const &, args_t const &args)
        {
            check_args("seed", args, 1, 1);
            engine.seed(static_cast<std::uint64_t>(integer_arg("seed", args[0])));
            return obj::null();
        });
    /** random() is a double in [0, 1), random(a, b) an integer in [a, b) */
    def("random",
        [](interpreter &, object_ref const &, args_t const &args)
        {
            check_args("random", args, 0, 2);
            if (args.empty())
                return obj::real(std::uniform_real_distribution<double>{}(engine));
            auto const from = args.size() == 2 ? integer_arg("random", args[0]) : 0;
            auto const to = integer_arg("random", args.back());
            if (from >= to)
                panic("random: {} must be less than {}", from, to);
            return obj::number(std::uniform_int_distribution<long long>{from, to - 1}(engine));
        });
    return math;
}

void register_math(interpreter &in)
{
    in.define_builtin("math", make_math());
}

} // namespace kpp::builtins
