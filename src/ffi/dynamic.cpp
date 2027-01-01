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
#include <deque>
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
    while (t && !t->cls && !t->fields.empty() && t->fields[0].name.empty() &&
           t->fields[0].type->is_struct() && !t->fields[0].type->name.empty())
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

static ctype_ref number_type(glue_info const &info)
{
    if (info.kind == glue_info::boolean)
        return builtin("bool");
    if (info.kind == glue_info::floating)
        return builtin(info.size == 4 ? "float" : info.size == 8 ? "double" : "long double");
    std::string const name = info.size == 1   ? "char"
                             : info.size == 2 ? "short"
                             : info.size == 4 ? "int"
                                              : "long";
    if (info.kind == glue_info::unsigned_)
        return builtin("unsigned " + name);
    return builtin(info.size == 1 ? "signed char" : name);
}

static object_ref read_number(void const *src, glue_info const &info)
{
    if (info.kind != glue_info::boolean && info.kind != glue_info::floating && info.size == 8)
    {
        long v = 0;
        std::memcpy(&v, src, sizeof v);
        return obj::number(v);
    }
    return from_c(src, number_type(info));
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

/** what `put` of the glue has written */
static object_ref read_value(std::shared_ptr<cpp_unit> const &unit,
                             void const *src,
                             glue_info const &info,
                             object_ref const &owner)
{
    auto pointer = [&]
    {
        void *p = nullptr;
        std::memcpy(&p, src, sizeof p);
        return p;
    };
    switch (info.kind)
    {
    case glue_info::nothing:
        return obj::null();
    case glue_info::string:
        return obj::string(*static_cast<std::string const *>(src));
    case glue_info::object:
        return from_c(pointer(), class_of(unit, info), owner ? owner : obj::null());
    case glue_info::pointer:
        return read_pointer(unit, pointer(), info, owner);
    default:
        return read_number(src, info);
    }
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
    obj::ref<obj::struct_object> created;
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

    if (created)
        return created;
    return read_value(share(unit), ret, info, owner);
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
    auto const &c = *find_call(unit, expr, p.types, !self_type.empty());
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
    auto const &c = *find_call(unit, expr, p.types, !self_type.empty());
    return c.run ? run_call(in, unit, c, p.values, p.conv, p.owner) : nullptr;
}

/** ---- structs of the language that inherit from these classes ---- */

ctype_ref dynamic_part(ctype_ref const &type)
{
    auto t = type;
    while (!t->cls && !t->is_union && !t->fields.empty() && t->fields[0].name.empty() &&
           t->fields[0].type->is_struct())
        t = ctype_ref{t->fields[0].type};
    return t->cls && t->cls->dynamic ? t : nullptr;
}

/** the object for C++, after checking that its constructor was called */
static void *constructed(obj::struct_object &s, ctype_ref const &layout)
{
    auto *address = upcast(s, *layout);
    if (s.type() != layout->script_type && !s.owner)
    {
        auto &known = interpreter::current().by_address;
        auto it = known.find(address);
        if (it == known.end() || it->second.lock().get() != &s)
            panic("this {} wasn't constructed: call super(...) in its initialize", s.type()->name);
    }
    return address;
}

/** the value returned by a method of the language, where `take` of the glue expects it */
static void write_value(std::shared_ptr<cpp_unit> const &unit,
                        void *ret,
                        glue_info const &info,
                        object_ref const &value)
{
    /** pointers have to be valid when C++ uses them, and nobody says until when that is */
    static thread_local std::deque<std::pair<object_ref, std::shared_ptr<conversion>>> recent;
    auto keep = std::make_shared<conversion>();
    void *address = nullptr;
    switch (info.kind)
    {
    case glue_info::nothing:
        return;
    case glue_info::string:
        static_cast<std::string *>(ret)->assign(value->to_str());
        return;
    case glue_info::object:
    case glue_info::pointer:
        if (auto *s = as<obj::struct_object>(value))
            address = upcast(*s, *class_of(unit, info));
        else if (auto *p = as<obj::pointer_object>(value))
            address = p->address;
        else if (auto *text = as<obj::string_object>(value);
                 text && info.kind == glue_info::pointer)
            address = text->value.data();
        else if (value->kind() != object_kind::null)
            panic("expected a {}, got {}", type_name(info), value->type()->name);
        std::memcpy(ret, &address, sizeof address);
        break;
    default:
        to_c(ret, *number_type(info), value, *keep);
        return;
    }
    recent.emplace_back(value, std::move(keep));
    if (recent.size() > 64)
        recent.pop_front();
}

/** every virtual method written in the language arrives here */
static bool call_child(void *context,
                       void *self,
                       char const *method,
                       int count,
                       void **args,
                       glue_info const *infos,
                       void *ret)
{
    auto &in = *static_cast<interpreter *>(context);
    interpreter::lock locked{in};
    /** C++ always destroys it */
    if (method && infos[count].kind == glue_info::string)
        std::construct_at(static_cast<std::string *>(ret));

    auto it = in.by_address.find(self);
    auto const object = it == in.by_address.end() ? nullptr : it->second.lock();
    if (!method)
    {
        /** `delete object` in C++: the destructor can't run again */
        if (auto *s = as<obj::struct_object>(object))
            s->destructor = nullptr;
        return true;
    }
    if (in.pending_error)
        return false;
    try
    {
        auto *s = as<obj::struct_object>(object);
        if (!s)
            panic("C++ called {} of an object that doesn't exist anymore", method);
        auto const unit = dynamic_part(s->layout)->cls->unit;
        args_t values;
        for (int i = 0; i < count; ++i)
            values.push_back(read_value(unit, args[i], infos[i], nullptr));
        auto const fn = s->type()->find_method(method);
        write_value(unit, ret, infos[count], in.call_function(fn, object, std::move(values)));
        return true;
    }
    catch (...)
    {
        in.pending_error = std::current_exception();
        return false;
    }
}

/** super(...) */
static object_ref construct_child(interpreter &in,
                                  object_ref const &self,
                                  ctype_ref const &layout,
                                  args_t const &args)
{
    auto &s = static_cast<obj::struct_object &>(*self);
    auto *type = s.type();
    auto child = std::static_pointer_cast<cpp_child>(type->native_data);
    if (!child)
    {
        std::vector<std::string> methods;
        for (auto const *t = type; t != layout->script_type; t = t->base)
            for (auto const &[name, fn] : t->methods)
                if (!static_cast<obj::function_object &>(*fn).fn.is_static && name.str() != "initialize" &&
                    std::find(methods.begin(), methods.end(), name.str()) == methods.end())
                    methods.push_back(name.str());
        std::sort(methods.begin(), methods.end());
        child = std::make_shared<cpp_child>(make_child(*layout, methods));
        type->native_data = child;
    }

    auto *address = upcast(s, *layout);
    prepared_call p{"void *", address, self, args};
    void *callback = reinterpret_cast<void *>(static_cast<child_callback>(call_child));
    void *context = &in;
    p.types.insert(p.types.begin() + 1, {"void *", "void *"});
    p.values.insert(p.values.begin() + 1, {&callback, &context});
    auto list = std::string{"$0, $1"};
    for (std::size_t i = 0; i < args.size(); ++i)
        list += std::format(", ${}", i + 2);

    auto const &c = *find_call(
        *layout->cls->unit, "(void)::new ($S) kpp_child(" + list + ")", p.types, true, child->code);
    if (!c.run)
        panic("can't create a {}: {}", type->name, c.error);
    run_call(in, *layout->cls->unit, c, p.values, p.conv, nullptr);

    auto const offset = static_cast<std::size_t>(static_cast<std::byte *>(address) - s.data);
    auto const &end = *find_call(*layout->cls->unit,
                                "kpp_glue::finish<kpp_child>($S, $0, $1)",
                                {"void *", "void *", "void *"},
                                true,
                                child->code);
    if (!end.run)
        panic("can't destroy a {}: {}", type->name, end.error);
    s.destructor = [run = end.run, offset, callback, context](void *data) mutable
    {
        void *object = static_cast<std::byte *>(data) + offset;
        void *values[] = {&object, &callback, &context};
        run(values, nullptr);
    };
    in.by_address[address] = self;
    return obj::null();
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
    return (name.ends_with('>') ? "$S.template " : "$S.") + name + "(" + argument_list(args) + ")";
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
        auto const &c = *find_call(*unit, expr, p.types, false);
        if (!c.run)
            panic("can't create a {}: {}", layout->name, c.error);
        /** the compiler may know it by other name */
        if (auto const name = type_name(c.info); !types().find(name))
            types().define(name, layout);
        return run_call(in, *unit, c, p.values, p.conv, nullptr, layout);
    };

    /** the objects of this class use `convert`, so this is for the ones that inherit from it */
    type->define_method("initialize",
                        [layout](interpreter &in, object_ref const &self, args_t const &args)
                        {
                            return construct_child(in, self, layout, args);
                        });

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
                       auto *address = constructed(*s, layout);
                       /** super.name(): exactly this version, and not the one of the object */
                       if (std::exchange(in.calling_super, false))
                       {
                           prepared_call p{self_type, address, self, args};
                           auto const &c = *find_call(
                               *unit,
                               "$S.kpp_base::" + text + "(" + argument_list(args.size()) + ")",
                               p.types,
                               true,
                               "namespace { using kpp_base = " + layout->name + "; }\n");
                           if (!c.run)
                               panic("C++: {}", c.error);
                           return run_call(in, *unit, c, p.values, p.conv, p.owner);
                       }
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
                                                        address,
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
                                   try_dynamic(in, *unit, expr, self_type, address, self, args))
                               return v;
                           expr = "$S.at($0)";
                       }
                       return call_dynamic(in, *unit, expr, self_type, address, self, args);
                   });
    };
}

static object_ref use_field(obj::struct_object &self, std::string const &expr, args_t const &args)
{
    auto const layout = dynamic_part(self.layout);
    return try_dynamic(interpreter::current(),
                       *layout->cls->unit,
                       expr,
                       layout->name + " &",
                       constructed(self, layout),
                       self.self_ref(),
                       args);
}

object_ref dynamic_field(obj::struct_object &self, std::string const &name)
{
    if (is_common(name) || name.empty() || name[0] == '<' || name.ends_with('>') || !self.data ||
        self.type()->methods.find(name))
        return nullptr;
    return use_field(self, "$S." + name, {});
}

bool set_dynamic_field(obj::struct_object &self, std::string const &name, object_ref const &value)
{
    return use_field(self, "(void)($S." + name + " = $0)", {value}) != nullptr;
}

object_ref template_method(ctype_ref const &layout, std::string const &name, bool is_static)
{
    return obj::native_function(
        name,
        [layout, name, is_static](interpreter &in, object_ref const &self, args_t const &args)
        {
            auto const call = name + "(" + argument_list(args.size()) + ")";
            auto *s = as<obj::struct_object>(self);
            if (is_static || !s)
                return call_dynamic(
                    in, *layout->cls->unit, layout->name + "::" + call, "", nullptr, nullptr, args);
            return call_dynamic(in,
                                *layout->cls->unit,
                                "$S.template " + call,
                                layout->name + " &",
                                upcast(*s, *layout),
                                self,
                                args);
        },
        is_static);
}

/** ---- templates ---- */

struct template_object : obj::function_object
{
    template_object(function fn_, std::shared_ptr<cpp_unit> unit_, bool is_class_)
        : function_object{std::move(fn_)},
          unit{std::move(unit_)},
          is_class{is_class_}
    {
    }
    std::shared_ptr<cpp_unit> unit;
    bool is_class;
};

object_ref make_template(std::shared_ptr<cpp_unit> unit, std::string name, bool is_class)
{
    function fn;
    fn.name = name;
    fn.is_static = true;
    fn.native = [unit, name](interpreter &in, object_ref const &, args_t const &args)
    {
        return call_dynamic(
            in, *unit, "::" + name + "(" + argument_list(args.size()) + ")", "", nullptr, nullptr, args);
    };
    return obj::make_object<template_object>(std::move(fn), std::move(unit), is_class);
}

object_ref apply_template(object_ref const &o, std::string const &args)
{
    auto const *t = dynamic_cast<template_object const *>(o.get());
    if (!t)
        return nullptr;
    auto const name = t->fn.name + "<" + args + ">";
    if (t->is_class)
        return type_for(dynamic_type(t->unit, name))->self_ref();
    return make_template(t->unit, name, false);
}

/** ---- for ---- */

std::function<object_ref()> make_iterator(interpreter &in, object_ref const &o)
{
    auto *s = as<obj::struct_object>(o);
    if (!s || !s->layout || !s->layout->cls || !s->layout->cls->unit)
        return nullptr;
    if (!s->layout->cls->dynamic && !s->type()->find_method("begin"))
        return nullptr;
    auto const range_type = "kpp_range<" + s->layout->name + ">";
    auto const range = call_dynamic(
        in, *s->layout->cls->unit, range_type + "($S)", s->layout->name + " &", s->data, o, {});
    return [&in, o, range, range_type, started = false]() mutable -> object_ref
    {
        auto call = [&](char const *expr)
        {
            return call_dynamic(in,
                                *static_cast<obj::struct_object &>(*o).layout->cls->unit,
                                expr,
                                range_type + " &",
                                static_cast<obj::struct_object &>(*range).data,
                                o,
                                {});
        };
        if (std::exchange(started, true))
            call("$S.step()");
        return obj::is_true(call("$S.more()")) ? call("$S.get()") : nullptr;
    };
}

bool iterate(interpreter &in, object_ref const &o, std::function<bool(object_ref)> const &step)
{
    auto next = make_iterator(in, o);
    if (!next)
        return false;
    for (auto v = next(); v && step(v); v = next())
        ;
    return true;
}

} // namespace kpp::ffi
