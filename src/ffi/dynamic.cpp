/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
/*
 * Templates. Instead of trying to understand them, each call is given to the compiler with the
 * types of the arguments, and it says what the result is. See glue.hpp.
 */
#include <algorithm>
#include <cstring>
#include <format>
#include <map>

#include "kpp/error.hpp"
#include "kpp/ffi/decls.hpp"
#include "kpp/ffi/marshal.hpp"
#include "kpp/interpreter.hpp"

namespace kpp::ffi
{

using obj::as;

/** an array of the language, `kpp_glue::list` has the same fields */
struct glue_list
{
    void const *data;
    std::size_t count;
};

std::string argument_list(std::size_t count)
{
    std::string out;
    for (std::size_t i = 0; i < count; ++i)
        out += std::format("{}${}", i ? ", " : "", i);
    return out;
}

/** ---- arguments ---- */

template <typename T>
static void *hold(conversion &conv, T value)
{
    auto *mem = conv.allocate(sizeof(T));
    std::memcpy(mem, &value, sizeof(T));
    return mem;
}

/** the part of the object that C++ knows */
static std::pair<ctype const *, void *> cpp_part(obj::struct_object const &s)
{
    auto const *t = s.layout.get();
    while (t && !t->cls && !types().find(t->name) && !t->fields.empty() &&
           t->fields[0].name.empty() && t->fields[0].type->is_struct())
        t = t->fields[0].type.get(); // the parent is always in the beginning
    return {t, s.data};
}

static void *pass_array(obj::array_object const &arr, conversion &conv, std::string &type)
{
    auto const &values = arr.values;
    auto const all = [&](auto... kinds)
    {
        return std::all_of(values.begin(),
                           values.end(),
                           [&](auto const &v)
                           {
                               return ((v->kind() == kinds) || ...);
                           });
    };
    using k = object_kind;
    if (!values.empty() && all(k::string))
    {
        auto list = std::make_shared<std::vector<std::string>>();
        for (auto const &v : values)
            list->push_back(v->to_str());
        conv.cleanup.push_back([list] {});
        type = "kpp_glue::list<std::string>";
        return hold(conv, glue_list{list->data(), list->size()});
    }

    std::string const elem = all(k::int_)                       ? "int"
                             : all(k::int_, k::long_)           ? "long"
                             : all(k::boolean)                  ? "bool"
                             : all(k::int_, k::long_, k::double_) ? "double"
                                                                : "";
    if (elem.empty())
        panic("only arrays of numbers or strings can be given to C++ templates");
    auto const t = builtin(elem);
    auto *data = static_cast<std::byte *>(conv.allocate(t->size * values.size() + 1));
    for (std::size_t i = 0; i < values.size(); ++i)
        to_c(data + i * t->size, *t, values[i], conv);
    type = "kpp_glue::list<" + elem + ">";
    return hold(conv, glue_list{data, values.size()});
}

/** the value in the memory, and its type in C++ */
static void *pass(object_ref const &v, conversion &conv, std::string &type)
{
    switch (v->kind())
    {
    case object_kind::null:
        type = "std::nullptr_t";
        return hold<void *>(conv, nullptr);
    case object_kind::string:
        conv.objects.push_back(v);
        type = "kpp_glue::text";
        return hold<void const *>(conv, &static_cast<obj::string_object &>(*v).value);
    case object_kind::array:
        return pass_array(static_cast<obj::array_object &>(*v), conv, type);
    case object_kind::struct_:
    {
        auto [t, address] = cpp_part(static_cast<obj::struct_object &>(*v));
        if (!t || t->name.empty())
            panic("{} doesn't exist in C++", v->type()->name);
        conv.objects.push_back(v);
        type = t->name + " &";
        return hold(conv, address);
    }
    case object_kind::reference:
    {
        auto current = static_cast<obj::reference_object &>(*v).get();
        if (current->kind() == object_kind::struct_)
        {
            auto *mem = pass(current, conv, type);
            type.back() = '*';
            return mem;
        }
        if (current->kind() == object_kind::string)
        {
            auto text = std::make_shared<std::string>(current->to_str());
            conv.after.push_back(
                [v, text]
                {
                    static_cast<obj::reference_object &>(*v).set(obj::string(*text));
                });
            type = "std::string *";
            return hold<void *>(conv, text.get());
        }
        auto const t = pointer_to(natural_type(current));
        type = t->declare();
        auto *mem = conv.allocate(sizeof(void *));
        to_c(mem, *t, v, conv);
        return mem;
    }
    case object_kind::function:
    case object_kind::method:
    {
        auto const &fn = v->kind() == object_kind::function
                             ? static_cast<obj::function_object &>(*v).fn
                             : static_cast<obj::method_object &>(*v).fn();
        auto const sig = interpreter::current().annotated_signature(fn);
        conv.objects.push_back(v);
        type = pointer_to(function_type(*sig))->declare();
        return hold(conv, function_pointer(v, sig));
    }
    case object_kind::boolean:
    case object_kind::int_:
    case object_kind::long_:
    case object_kind::double_:
    case object_kind::pointer:
    {
        auto *p = as<obj::pointer_object>(v);
        auto const t = p ? pointer_to(p->elem) : natural_type(v);
        type = t->declare();
        auto *mem = conv.allocate(t->size);
        to_c(mem, *t, v, conv);
        return mem;
    }
    default:
        panic("{} can't be given to C++", v->type()->name);
    }
}

/** ---- results ---- */

static ctype_ref class_of(std::shared_ptr<cpp_unit> const &unit, glue_info const &info)
{
    auto const name = type_name(info);
    auto t = dynamic_type(unit, name);
    set_type_info(*t, info);
    if (info.size && t->size != info.size)
        panic("{} has {} bytes in C++, and not {}: is the declaration complete?",
              name,
              info.size,
              t->size);
    return t;
}

static object_ref read_number(void const *src, glue_info const &info)
{
    auto const name = info.kind == glue_info::floating
                          ? (info.size == 4   ? "float"
                             : info.size == 8 ? "double"
                                              : "long double")
                          : (info.size == 1   ? "signed char"
                             : info.size == 2 ? "short"
                             : info.size == 4 ? "int"
                                              : "long");
    auto const full = (info.kind == glue_info::unsigned_
                           ? (info.size == 1 ? std::string{"unsigned char"} : std::string{"unsigned "} + name)
                           : std::string{name});
    if (info.kind != glue_info::boolean && info.kind != glue_info::floating && info.size == 8)
    {
        long v = 0;
        std::memcpy(&v, src, sizeof v);
        return obj::number(v);
    }
    return from_c(src, builtin(full));
}

static object_ref read_pointer(std::shared_ptr<cpp_unit> const &unit,
                               void *address,
                               glue_info const &info,
                               object_ref const &owner)
{
    if (!address)
        return obj::null();
    auto const name = type_name(info);
    if (name == "char")
        return obj::string(static_cast<char const *>(address));
    ctype_ref elem;
    if (info.align > 1 || info.size > 0)
        elem = class_of(unit, info);
    else if (name.find("::") != std::string::npos || name.ends_with('>'))
        elem = dynamic_type(unit, name);
    else
        try
        {
            elem = parse_type(name);
        }
        catch (script_error const &)
        {
            elem = builtin("void");
        }
    return obj::make_object<obj::pointer_object>(address, elem, owner);
}

/** units are kept alive by their types, but here they're only references */
static std::shared_ptr<cpp_unit> share(cpp_unit &unit)
{
    return std::shared_ptr<cpp_unit>{std::shared_ptr<void>{}, &unit};
}

/** runs it after the errors of the compiler were checked. New objects are constructed in `target`
 *  if there's one */
static object_ref run_call(interpreter &in,
                           cpp_unit &unit,
                           cpp_unit::call const &c,
                           std::vector<void *> &values,
                           conversion &conv,
                           object_ref const &owner,
                           ctype_ref target = nullptr)
{
    auto const info = c.info;
    std::shared_ptr<obj::struct_object> created;
    void *ret;
    if (info.kind == glue_info::object && !info.is_reference)
    {
        if (target)
            set_type_info(*target, info);
        else
            target = class_of(share(unit), info);
        created = obj::make_object<obj::struct_object>(type_for(target));
        ret = created->data;
    }
    else
        ret = conv.allocate(std::max(info.size, sizeof(long double)));

    run_native(in,
               [&]
               {
                   c.run(values.data(), ret);
               });
    if (info.kind == glue_info::string)
        conv.cleanup.push_back(
            [ret]
            {
                std::destroy_at(static_cast<std::string *>(ret));
            });
    if (created)
        created->destructor = info.destroy;
    in.check_pending_error();
    for (auto &f : conv.after)
        f();

    auto pointer = [&]
    {
        void *p = nullptr;
        std::memcpy(&p, ret, sizeof p);
        return p;
    };
    switch (info.kind)
    {
    case glue_info::nothing:
        return obj::null();
    case glue_info::boolean:
        return obj::boolean(*static_cast<unsigned char const *>(ret) != 0);
    case glue_info::string:
        return obj::string(*static_cast<std::string const *>(ret));
    case glue_info::object:
        if (created)
            return created;
        return from_c(pointer(), class_of(share(unit), info), owner ? owner : obj::null());
    case glue_info::pointer:
        return read_pointer(share(unit), pointer(), info, owner);
    default:
        return read_number(ret, info);
    }
}

struct prepared_call
{
    conversion conv;
    std::vector<std::string> types;
    std::vector<void *> values;
    void *self = nullptr;
    object_ref owner;

    prepared_call(std::string const &self_type,
                  void *self_address,
                  object_ref const &object,
                  args_t const &args)
        : self{self_address}
    {
        if (!self_type.empty())
        {
            types.push_back(self_type);
            values.push_back(&self);
        }
        /** the result can be a reference to any of them: std::max(a, b) */
        args_t sources;
        if (object)
            sources.push_back(object);
        for (auto const &a : args)
        {
            std::string type;
            values.push_back(pass(a, conv, type));
            types.push_back(std::move(type));
            if (a->kind() == object_kind::struct_ || a->kind() == object_kind::pointer)
                sources.push_back(a);
        }
        if (sources.size() == 1)
            owner = sources[0];
        else if (!sources.empty())
            owner = obj::array(std::move(sources));
    }
};

object_ref call_dynamic(interpreter &in,
                        cpp_unit &unit,
                        std::string const &expr,
                        std::string const &self_type,
                        void *self_address,
                        object_ref const &self,
                        args_t const &args)
{
    prepared_call p{self_type, self_address, self, args};
    auto const &c = find_call(unit, expr, p.types, !self_type.empty());
    if (!c.run)
        panic("C++: {}", c.error);
    return run_call(in, unit, c, p.values, p.conv, p.owner);
}

/** null if the compiler doesn't accept it */
static object_ref try_dynamic(interpreter &in,
                              cpp_unit &unit,
                              std::string const &expr,
                              std::string const &self_type,
                              void *self_address,
                              object_ref const &self,
                              args_t const &args)
{
    prepared_call p{self_type, self_address, self, args};
    auto const &c = find_call(unit, expr, p.types, !self_type.empty());
    return c.run ? run_call(in, unit, c, p.values, p.conv, p.owner) : nullptr;
}

/** ---- types ---- */

static std::string expression_for(std::string const &name, std::size_t args)
{
    static std::map<std::string, std::string> const binary{
        {"plus", "+"},         {"minus", "-"},      {"times", "*"},       {"div", "/"},
        {"mod", "%"},          {"equals", "=="},    {"less_than", "<"},   {"bit_and", "&"},
        {"bit_or", "|"},       {"bit_xor", "^"},    {"shift_left", "<<"}, {"shift_right", ">>"}};
    if (auto it = binary.find(name); it != binary.end() && args == 1)
        return "$S " + it->second + " $0";
    if (name == "negate" && args == 0)
        return "-$S";
    if (name == "bit_not" && args == 0)
        return "~$S";
    if (name == "call")
        return "$S(" + argument_list(args) + ")";
    if (name == "set_at" && args == 2)
        return "(void)($S[$0] = $1)";
    return "$S." + name + "(" + argument_list(args) + ")";
}

static bool is_common(symbol name)
{
    return obj::types().object->methods.find(name) != nullptr;
}

static object_ref to_array(interpreter &in, object_ref const &self)
{
    args_t values;
    iterate(in,
            self,
            [&](object_ref v)
            {
                values.push_back(std::move(v));
                return true;
            });
    return obj::array(std::move(values));
}

void bind_dynamic(obj::type_object *type, ctype_ref const &layout)
{
    auto const unit = layout->cls->unit;
    type->layout = layout;
    type->is_extern = true;
    layout->script_type = type;

    type->convert = [unit, layout](interpreter &in, object_ref const &, args_t const &args)
    {
        prepared_call p{"", nullptr, nullptr, args};
        auto const expr =
            "kpp_glue::make<" + layout->name + ">(" + argument_list(args.size()) + ")";
        auto const &c = find_call(*unit, expr, p.types, false);
        if (!c.run)
            panic("can't create a {}: {}", layout->name, c.error);
        /** the compiler may know it by other name */
        if (auto const name = type_name(c.info); !types().find(name))
            types().define(name, layout);
        return run_call(in, *unit, c, p.values, p.conv, nullptr, layout);
    };

    auto const known = std::make_shared<std::map<std::pair<std::string, bool>, object_ref>>();
    type->dynamic_method = [unit, layout, known](symbol name, bool is_static) -> object_ref
    {
        auto const &text = name.str();
        /** the language looks for these ones by itself */
        if (is_common(name) || text == "initialize" || text == "init" || text[0] == '<')
            return nullptr;
        auto &method = (*known)[{text, is_static}];
        if (method)
            return method;

        if (is_static)
            return method = obj::native_function(
                       text,
                       [unit, layout, text](
                           interpreter &in, object_ref const &, args_t const &args)
                       {
                           auto const full = layout->name + "::" + text;
                           /** constants too: std::numeric_limits<int>::digits */
                           if (args.empty())
                               if (auto v = try_dynamic(
                                       in, *unit, full + "()", "", nullptr, nullptr, {}))
                                   return v;
                           return call_dynamic(
                               in,
                               *unit,
                               args.empty() ? full : full + "(" + argument_list(args.size()) + ")",
                               "",
                               nullptr,
                               nullptr,
                               args);
                       },
                       true);

        return method = obj::native_function(
                   text,
                   [unit, layout, text](
                       interpreter &in, object_ref const &self, args_t const &args) -> object_ref
                   {
                       auto *s = as<obj::struct_object>(self);
                       if (!s)
                           panic("{} needs an instance of {}", text, layout->name);
                       auto const self_type = layout->name + " &";
                       if (text == "to_array" && args.empty())
                           return to_array(in, self);
                       if (text == "equals")
                       {
                           /** without an operator, only the same object is equal */
                           auto const kind = args.at(0)->kind();
                           if (kind != object_kind::null && kind != object_kind::array)
                               if (auto v = try_dynamic(in,
                                                        *unit,
                                                        "$S == $0",
                                                        self_type,
                                                        s->data,
                                                        self,
                                                        args))
                                   return v;
                           return obj::boolean(self == args[0]);
                       }
                       auto expr = expression_for(text, args.size());
                       if (text == "at" && args.size() == 1)
                       {
                           expr = "$S[$0]";
                           if (auto v =
                                   try_dynamic(in, *unit, expr, self_type, s->data, self, args))
                               return v;
                           expr = "$S.at($0)";
                       }
                       return call_dynamic(in, *unit, expr, self_type, s->data, self, args);
                   });
    };
}

object_ref dynamic_field(obj::struct_object &self, std::string const &name)
{
    if (is_common(name) || name.empty() || name[0] == '<' || !self.data)
        return nullptr;
    return try_dynamic(interpreter::current(),
                       *self.layout->cls->unit,
                       "$S." + name,
                       self.layout->name + " &",
                       self.data,
                       self.shared_from_this(),
                       {});
}

bool set_dynamic_field(obj::struct_object &self, std::string const &name, object_ref const &value)
{
    return try_dynamic(interpreter::current(),
                       *self.layout->cls->unit,
                       "(void)($S." + name + " = $0)",
                       self.layout->name + " &",
                       self.data,
                       self.shared_from_this(),
                       {value}) != nullptr;
}

/** ---- templates ---- */

/** the text between < and > */
static std::string template_arguments(interpreter &in, object_ref const &index)
{
    if (auto *list = as<obj::array_object>(index))
    {
        std::string out;
        for (auto const &v : list->values)
            out += (out.empty() ? "" : ", ") + template_arguments(in, v);
        return out;
    }
    if (auto *type = as<obj::type_object>(index))
        return type->layout ? type->layout->name : type->name;
    return in.to_string(index);
}

object_ref make_template(std::shared_ptr<cpp_unit> unit, std::string name, bool is_class)
{
    static auto *const type = obj::make_type("template", obj::types().function);

    auto call = [unit, name](interpreter &in, object_ref const &, args_t const &args)
    {
        return call_dynamic(
            in, *unit, "::" + name + "(" + argument_list(args.size()) + ")", "", nullptr, nullptr, args);
    };
    auto o = obj::native_function(name, std::move(call), true);
    o->set_type(type);
    o->define_slot("at",
                   obj::native_function(
                       "at",
                       [unit, name, is_class](
                           interpreter &in, object_ref const &, args_t const &args) -> object_ref
                       {
                           check_args("template", args, 1, 1);
                           auto const full =
                               name + "<" + template_arguments(in, args[0]) + ">";
                           if (is_class)
                               return type_for(dynamic_type(unit, full))->shared_from_this();
                           return make_template(unit, full, false);
                       },
                       true));
    return o;
}

/** ---- for ---- */

bool iterate(interpreter &in, object_ref const &o, std::function<bool(object_ref)> const &step)
{
    auto *s = as<obj::struct_object>(o);
    if (!s || !s->layout || !s->layout->cls || !s->layout->cls->unit)
        return false;
    bool const dynamic = s->layout->cls->dynamic;
    if (!dynamic && !s->type()->find_method("begin"))
        return false;
    auto &unit = *s->layout->cls->unit;
    auto const range_type = "kpp_range<" + s->layout->name + ">";
    auto range =
        call_dynamic(in, unit, range_type + "($S)", s->layout->name + " &", s->data, o, {});
    auto &r = static_cast<obj::struct_object &>(*range);
    auto call = [&](char const *expr)
    {
        return call_dynamic(in, unit, expr, range_type + " &", r.data, o, {});
    };
    while (obj::is_true(call("$S.more()")) && step(call("$S.get()")))
        call("$S.step()");
    return true;
}

} // namespace kpp::ffi
