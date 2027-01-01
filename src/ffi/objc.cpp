/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include "kpp/ffi/objc.hpp"

#include <algorithm>
#include <cstring>
#include <dlfcn.h>
#include <unordered_map>

#include "kpp/error.hpp"
#include "kpp/ffi/marshal.hpp"
#include "kpp/interpreter.hpp"

namespace kpp::objc
{

using ffi::builtin;
using ffi::ctype_ref;
using ffi::signature;

/** The part of Apple's runtime that we use, <objc/runtime.h>, <objc/message.h> and the functions
 *  that the compiler calls with ARC. Everything is a void *, so no header is needed */
struct runtime
{
    using ptr = void *;

    ptr (*getClass)(char const *);
    ptr (*object_getClass)(ptr);
    char const *(*class_getName)(ptr);
    ptr (*class_getSuperclass)(ptr);
    signed char (*class_isMetaClass)(ptr);
    ptr (*class_getInstanceMethod)(ptr, ptr);
    char const *(*method_getTypeEncoding)(ptr);
    ptr (*sel_registerName)(char const *);
    char const *(*sel_getName)(ptr);
    ptr (*allocateClassPair)(ptr, char const *, std::size_t);
    void (*registerClassPair)(ptr);
    signed char (*class_addMethod)(ptr, ptr, ptr, char const *);

    ptr msgSend;
    /** ARC */
    ptr (*retain)(ptr);
    void (*release)(ptr);
    ptr (*autorelease)(ptr);
    ptr (*poolPush)();
    void (*poolPop)(ptr);
    ptr (*initWeak)(ptr *, ptr);
    ptr (*loadWeakRetained)(ptr *);
    void (*destroyWeak)(ptr *);

    /** optional, they only exist in some architectures */
    ptr msgSend_stret;
    ptr msgSend_fpret;
    ptr msgSendSuper;
    ptr msgSendSuper_stret;
    ptr (*class_getMethodImplementation)(ptr, ptr);
    ptr (*class_getMethodImplementation_stret)(ptr, ptr);

    static runtime &get()
    {
        static runtime *r = load();
        if (!r)
            panic("the Objective-C runtime (libobjc) isn't available");
        return *r;
    }

private:
    static runtime *load()
    {
        void *handle = RTLD_DEFAULT;
        bool found = dlsym(handle, "objc_msgSend") != nullptr;
        for (auto const *name : {"/usr/lib/libobjc.A.dylib", "libobjc.so", "libobjc.so.4.6"})
            if (!found)
                found = (handle = dlopen(name, RTLD_LAZY | RTLD_GLOBAL)) != nullptr;
        if (!found)
            return nullptr;

        auto *r = new runtime{};
        auto optional = [&](auto &fn, char const *name)
        {
            fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(dlsym(handle, name));
        };
        auto find = [&](auto &fn, char const *name)
        {
            optional(fn, name);
            if (!fn)
                panic("{} not found: the Objective-C runtime must be the one from Apple, or "
                      "compatible with it",
                      name);
        };
        find(r->getClass, "objc_getClass");
        find(r->object_getClass, "object_getClass");
        find(r->class_getName, "class_getName");
        find(r->class_getSuperclass, "class_getSuperclass");
        find(r->class_isMetaClass, "class_isMetaClass");
        find(r->class_getInstanceMethod, "class_getInstanceMethod");
        find(r->method_getTypeEncoding, "method_getTypeEncoding");
        find(r->sel_registerName, "sel_registerName");
        find(r->sel_getName, "sel_getName");
        find(r->allocateClassPair, "objc_allocateClassPair");
        find(r->registerClassPair, "objc_registerClassPair");
        find(r->class_addMethod, "class_addMethod");
        find(r->msgSend, "objc_msgSend");
        find(r->retain, "objc_retain");
        find(r->release, "objc_release");
        find(r->autorelease, "objc_autorelease");
        find(r->poolPush, "objc_autoreleasePoolPush");
        find(r->poolPop, "objc_autoreleasePoolPop");
        find(r->initWeak, "objc_initWeak");
        find(r->loadWeakRetained, "objc_loadWeakRetained");
        find(r->destroyWeak, "objc_destroyWeak");
        optional(r->msgSend_stret, "objc_msgSend_stret");
        optional(r->msgSend_fpret, "objc_msgSend_fpret");
        optional(r->msgSendSuper, "objc_msgSendSuper");
        optional(r->msgSendSuper_stret, "objc_msgSendSuper_stret");
        optional(r->class_getMethodImplementation, "class_getMethodImplementation");
        optional(r->class_getMethodImplementation_stret, "class_getMethodImplementation_stret");

        /** there's always a pool, otherwise every autoreleased object would complain */
        r->poolPush();
        return r;
    }
};

/** the first argument of objc_msgSendSuper */
struct super_receiver
{
    void *receiver;
    void *super_class;
};

/** @autoreleasepool { } */
struct autorelease_pool
{
    autorelease_pool()
        : token{runtime::get().poolPush()}
    {
    }
    ~autorelease_pool()
    {
        runtime::get().poolPop(token);
    }
    autorelease_pool(autorelease_pool const &) = delete;
    void *token;
};

static bool responds(void *cls, char const *name)
{
    auto &rt = runtime::get();
    return rt.class_getInstanceMethod(cls, rt.sel_registerName(name)) != nullptr;
}

/** calls a method whose types we already know */
template <typename Ret, typename... Args>
static Ret send(void *id, char const *name, Args... args)
{
    auto &rt = runtime::get();
    return reinterpret_cast<Ret (*)(void *, void *, Args...)>(rt.msgSend)(
        id, rt.sel_registerName(name), args...);
}

/** ---- type encodings, like "v24@0:8i16" ---- */

struct encoding_parser
{
    char const *p;

    static void skip_digits(char const *&p)
    {
        if (*p == '-' || *p == '+')
            p++;
        while (*p >= '0' && *p <= '9')
            p++;
    }

    /** name of a struct or union */
    std::string name()
    {
        std::string out;
        while (*p && *p != '=' && *p != '}' && *p != ')')
            out += *p++;
        if (*p == '=')
            p++;
        return out == "?" ? "" : out;
    }

    ctype_ref aggregate(char close, bool is_union)
    {
        auto tag = name();
        auto type = ffi::new_struct(tag, is_union);
        while (*p && *p != close)
        {
            std::string field;
            if (*p == '"')
            {
                for (p++; *p && *p != '"'; p++)
                    field += *p;
                p++;
            }
            unsigned bits = 0;
            ctype_ref t;
            if (*p == 'b')
            {
                bits = static_cast<unsigned>(std::strtoul(p + 1, const_cast<char **>(&p), 10));
                t = builtin("uint");
            }
            else
                t = next();
            if (field.empty())
                field = "f" + std::to_string(type->fields.size());
            type->fields.push_back({field, t, 0, bits, 0});
        }
        if (*p)
            p++;
        /** the names of the fields only exist if somebody has declared it */
        if (!tag.empty())
            if (auto known = ffi::types().find(tag); known && known->is_struct() && known->complete)
                return known;
        if (type->fields.empty()) // opaque
            return type;
        ffi::compute_layout(*type);
        if (!tag.empty())
            ffi::types().define(tag, type);
        return type;
    }

    ctype_ref next()
    {
        while (*p && std::strchr("rnNoORVA", *p))
            p++;
        switch (char const c = *p++)
        {
        case 'c':
            /** BOOL is a signed char in the 64 bits Intel macs, and there's no way to know */
            return builtin("signed char");
        case 'i':
        case 'l':
            return builtin("int");
        case 's':
            return builtin("short");
        case 'q':
            return builtin("int64_t");
        case 'C':
            return builtin("uchar");
        case 'I':
        case 'L':
            return builtin("uint");
        case 'S':
            return builtin("ushort");
        case 'Q':
            return builtin("uint64_t");
        case 'f':
            return builtin("float");
        case 'd':
            return builtin("double");
        case 'D':
            return builtin("long double");
        case 'B':
            return builtin("bool");
        case 'v':
            return builtin("void");
        case '*':
            return builtin("string");
        case '@':
            if (*p == '?')
                p++;
            else if (*p == '"')
            {
                for (p++; *p && *p != '"'; p++)
                    ;
                p++;
            }
            return builtin("id");
        case '#':
            return builtin("Class");
        case ':':
            return builtin("SEL");
        case '^':
            if (*p == '?')
            {
                p++;
                return builtin("pointer");
            }
            return ffi::pointer_to(next());
        case '{':
            return aggregate('}', false);
        case '(':
            return aggregate(')', true);
        case '[':
        {
            auto const count = std::strtoul(p, const_cast<char **>(&p), 10);
            auto elem = next();
            if (*p == ']')
                p++;
            return ffi::array_of(elem, count);
        }
        default:
            panic("unsupported Objective-C type '{}'", c);
        }
    }
};

/** without the receiver and the selector */
static std::shared_ptr<signature> parse_method_types(char const *encoding)
{
    static auto *cache = new std::unordered_map<std::string, std::shared_ptr<signature>>;
    auto &sig = (*cache)[encoding];
    if (sig)
        return sig;

    encoding_parser parser{encoding};
    std::vector<ctype_ref> types;
    while (*parser.p)
    {
        auto t = parser.next();
        if (t->kind == ffi::c_kind::array && !types.empty())
            t = ffi::pointer_to(t->elem);
        types.push_back(t);
        encoding_parser::skip_digits(parser.p);
    }
    if (types.size() < 3)
        panic("invalid Objective-C method type: {}", encoding);
    sig = std::make_shared<signature>();
    sig->ret = types[0];
    sig->params.assign(types.begin() + 3, types.end());
    return sig;
}

static std::string encode(ffi::ctype const &t)
{
    using ffi::c_kind;
    switch (t.kind)
    {
    case c_kind::void_:
        return "v";
    case c_kind::bool_:
        return "B";
    case c_kind::i8:
        return "c";
    case c_kind::u8:
        return "C";
    case c_kind::i16:
        return "s";
    case c_kind::u16:
        return "S";
    case c_kind::i32:
        return "i";
    case c_kind::u32:
        return "I";
    case c_kind::i64:
        return "q";
    case c_kind::u64:
        return "Q";
    case c_kind::f32:
        return "f";
    case c_kind::f64:
        return "d";
    case c_kind::long_double:
        return "D";
    case c_kind::objc_id:
        return t.name == "Class" ? "#" : "@";
    case c_kind::objc_sel:
        return ":";
    case c_kind::pointer:
        return t.is_c_string() ? "*" : "^v";
    case c_kind::array:
        return "[" + std::to_string(t.count) + encode(*t.elem) + "]";
    case c_kind::struct_:
    {
        std::string out = (t.is_union ? "(" : "{") + (t.name.empty() ? "?" : t.name) + "=";
        for (auto const &f : t.fields)
            out += encode(*f.type);
        return out + (t.is_union ? ")" : "}");
    }
    default:
        return "?";
    }
}

/** ---- names ---- */

/** setObject_forKey_(a, b) is setObject:forKey:. With one argument the last _ is optional */
static std::string selector_name(std::string const &name, std::size_t args)
{
    std::string out = name;
    auto const start = name.find_first_not_of('_');
    if (start == std::string::npos || args == 0)
        return name;
    if (out.back() != '_')
        out += '_';
    std::replace(out.begin() + static_cast<std::ptrdiff_t>(start), out.end(), '_', ':');
    if (static_cast<std::size_t>(std::count(out.begin(), out.end(), ':')) == args)
        return out;
    /** the name has an underscore of its own, do_something: */
    return args == 1 ? (name.back() == '_' ? name.substr(0, name.size() - 1) : name) + ":" : out;
}

static void *find_method(void *cls, std::string const &name, std::size_t args)
{
    auto &rt = runtime::get();
    return rt.class_getInstanceMethod(cls,
                                      rt.sel_registerName(selector_name(name, args).c_str()));
}

/** ---- classes ---- */

struct subclass_data
{
    std::vector<std::unique_ptr<ffi::closure>> closures;
};

static std::unordered_map<void *, obj::type_object *> &known_classes()
{
    static auto *classes = new std::unordered_map<void *, obj::type_object *>;
    return *classes;
}

static bool belongs_to_family(std::string const &selector, std::string_view family)
{
    auto const start = selector.find_first_not_of('_');
    if (start == std::string::npos || selector.compare(start, family.size(), family) != 0)
        return false;
    auto const end = start + family.size();
    return end == selector.size() || !std::islower(static_cast<unsigned char>(selector[end]));
}

static bool returns_reference(std::string const &selector)
{
    for (auto const *family : {"init", "alloc", "new", "copy", "mutableCopy"})
        if (belongs_to_family(selector, family))
            return true;
    return false;
}

/** stringWithFormat:, arrayWithObjects:... The runtime doesn't know which methods have variable
 *  arguments, only the headers do, so it has to be guessed by the name */
static bool is_variadic(std::string selector)
{
    for (char &c : selector)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    auto const end = selector.rfind(':');
    if (end == std::string::npos)
        return false;
    auto const colon = selector.rfind(':', end - 1);
    auto const last = selector.substr(colon == std::string::npos ? 0 : colon + 1);
    return last.find("format") != std::string::npos || last.find("objects") != std::string::npos;
}

static void *box(object_ref const &v);

/** %@ needs objects, and %ld needs 64 bits. Little endian, so %d works with them too */
static object_ref variadic_arg(object_ref const &v)
{
    switch (v->kind())
    {
    case object_kind::string:
    case object_kind::array:
    case object_kind::map:
        return from_c(box(v), false, false);
    case object_kind::int_:
    case object_kind::boolean:
    {
        long long i = 0;
        obj::to_integer(v, i);
        return obj::long_integer(static_cast<long>(i));
    }
    default:
        return v;
    }
}

static object_ref call_method(interpreter &in,
                              obj::type_object *declared_in,
                              object_ref const &self,
                              std::string const &name,
                              args_t args)
{
    auto &rt = runtime::get();
    bool const super = std::exchange(in.calling_super, false);
    auto *id = id_of(self);
    if (!id)
        panic("{} needs an Objective-C object", name);

    /** super.method() starts from the class where the struct inherits from */
    auto *cls = super ? declared_in->native_class : rt.object_getClass(id);
    auto const selector = selector_name(name, args.size());
    auto *sel = rt.sel_registerName(selector.c_str());
    auto *method = rt.class_getInstanceMethod(cls, sel);
    if (!method)
        panic("{} doesn't respond to {}", rt.class_getName(rt.object_getClass(id)), selector);

    /** the result is retained before the pool is drained, so temporaries never accumulate */
    autorelease_pool pool;
    ffi::cpp_function fn;
    fn.name = selector;
    fn.sig = parse_method_types(rt.method_getTypeEncoding(method));
    if (args.size() > fn.sig->params.size())
    {
        if (!is_variadic(selector) || fn.sig->params.empty())
            panic("{} expects {} arguments, got {}", selector, fn.sig->params.size(), args.size());
        auto sig = std::make_shared<signature>(*fn.sig);
        sig->variadic = true;
        for (auto i = sig->params.size(); i < args.size(); ++i)
            args[i] = variadic_arg(args[i]);
        /** the lists end with nil, and it's ignored by the formats */
        args.push_back(obj::null());
        fn.sig = std::move(sig);
    }

    /** the version of objc_msgSend depends on the returned value, just like in the compiler */
    bool const stret = ffi::returned_by_address(*fn.sig->ret);
    super_receiver receiver{id, cls};
    void *first = id;
    void *address = stret && rt.msgSend_stret ? rt.msgSend_stret : rt.msgSend;
    if (fn.sig->ret->kind == ffi::c_kind::long_double && rt.msgSend_fpret)
        address = rt.msgSend_fpret;
    if (super)
    {
        address = stret && rt.msgSendSuper_stret ? rt.msgSendSuper_stret : rt.msgSendSuper;
        if (address)
            first = &receiver;
        else // GNUstep doesn't have objc_msgSendSuper
            address = stret && rt.class_getMethodImplementation_stret
                          ? rt.class_getMethodImplementation_stret(cls, sel)
                          : rt.class_getMethodImplementation(cls, sel);
    }

    /** The rules of ARC: init consumes a reference of the receiver, and these families return
     *  a reference that is ours. Everything else is retained by from_c */
    if (belongs_to_family(selector, "init") && self->kind() == object_kind::objc)
        rt.retain(id);
    auto result = ffi::call_c(in, fn, address, {first, sel}, args);
    if (obj::as<id_object>(result) && returns_reference(selector))
        rt.release(id_of(result));
    return result;
}

static obj::type_object *type_of_class(void *cls)
{
    auto &rt = runtime::get();
    auto &classes = known_classes();
    if (auto it = classes.find(cls); it != classes.end())
        return it->second;

    auto *super = rt.class_getSuperclass(cls);
    auto *type = obj::make_type(rt.class_getName(cls),
                                super ? type_of_class(super) : obj::types().object);
    type->is_extern = true;
    type->native_class = cls;
    type->dynamic_method = [type](symbol name, bool is_static) -> object_ref
    {
        auto &rt = runtime::get();
        auto *cls = is_static ? rt.object_getClass(type->native_class) : type->native_class;
        auto const &text = name.str();
        /** the exact selector depends on the number of arguments */
        auto const parts =
            static_cast<std::size_t>(std::count(text.begin(), text.end(), '_')) + 1;
        bool exists = false;
        for (std::size_t n = 0; n <= parts && !exists; ++n)
            exists = find_method(cls, text, n) != nullptr;
        if (!exists)
            return nullptr;
        return obj::native_function(
            text,
            [type, text](interpreter &in, object_ref const &self, args_t const &args)
            {
                return call_method(in, type, self, text, args);
            });
    };
    classes[cls] = type;
    return type;
}

bool is_built()
{
    return true;
}

obj::type_object *find_class(std::string const &name)
{
    auto *cls = runtime::get().getClass(name.c_str());
    if (!cls)
        panic("there's no Objective-C class named {}", name);
    return type_of_class(cls);
}

obj::type_object *native_base(obj::type_object *type)
{
    for (auto *t = type; t; t = t->base)
        if (t->native_class)
            return t;
    return nullptr;
}

/** An object returned to Objective-C, already retained by run_callback. Only some families return
 *  a reference, the others are autoreleased */
static void give_back(void *ret, bool owned)
{
    auto &rt = runtime::get();
    void *id;
    std::memcpy(&id, ret, sizeof id);
    if (!id)
        return;
    if (!owned)
        rt.autorelease(id);
}

/** The fields written in the language of the objects that only Objective-C is using.
 *  They come back when the object returns to the language, and die in dealloc */
using slots_t = std::unique_ptr<symbol_map<object_ref>>;
static std::unordered_map<void *, slots_t> &parked_slots()
{
    static auto *slots = new std::unordered_map<void *, slots_t>;
    return *slots;
}

static void add_dealloc(void *cls, void *super, subclass_data &data)
{
    auto &rt = runtime::get();
    auto *sel = rt.sel_registerName("dealloc");
    auto sig = std::make_shared<signature>(
        signature{builtin("void"), {builtin("pointer"), builtin("pointer")}});
    data.closures.push_back(std::make_unique<ffi::closure>(
        sig,
        [super, sel](void *const *args, void *)
        {
            auto *id = *static_cast<void **>(args[0]);
            {
                interpreter::lock locked{nullptr};
                slots_t dead;
                if (auto it = parked_slots().find(id); it != parked_slots().end())
                {
                    dead = std::move(it->second);
                    parked_slots().erase(it);
                }
            }
            auto &rt = runtime::get();
            super_receiver receiver{id, super};
            if (rt.msgSendSuper)
                reinterpret_cast<void (*)(void *, void *)>(rt.msgSendSuper)(&receiver, sel);
            else
                reinterpret_cast<void (*)(void *, void *)>(
                    rt.class_getMethodImplementation(super, sel))(id, sel);
        }));
    rt.class_addMethod(cls, sel, data.closures.back()->code(), "v@:");
}

void register_subclass(interpreter &in, obj::type_object *type)
{
    auto &rt = runtime::get();
    auto *super = native_base(type->base)->native_class;

    /** the names are global, but two modules can have structs with the same name */
    auto name = type->name;
    for (int n = 2; rt.getClass(name.c_str()); ++n)
        name = type->name + "_" + std::to_string(n);
    auto *cls = rt.allocateClassPair(super, name.c_str(), 0);
    if (!cls)
        panic("can't create the Objective-C class {}", name);

    auto data = std::make_shared<subclass_data>();
    for (auto const &[method_name, value] : type->methods)
    {
        auto *fn = obj::as<obj::function_object>(value);
        if (!fn || !fn->fn.expr || fn->fn.expr->params.empty() || method_name == "initialize")
            continue;
        auto const count = fn->fn.expr->params.size() - 1;
        auto const selector = selector_name(method_name.str(), count);
        if (static_cast<std::size_t>(std::count(selector.begin(), selector.end(), ':')) != count)
            continue;

        /** same types as the overridden method, or the annotated ones, or just objects */
        auto *sel = rt.sel_registerName(selector.c_str());
        std::string encoding;
        std::shared_ptr<signature> sig;
        if (auto *overridden = rt.class_getInstanceMethod(super, sel))
        {
            encoding = rt.method_getTypeEncoding(overridden);
            sig = parse_method_types(encoding.c_str());
        }
        else
        {
            sig = std::make_shared<signature>();
            auto const &expr = *fn->fn.expr;
            auto type_of = [&](ast::type_annotation const &t, std::size_t index)
            {
                return t ? ffi::parse_type(in.annotation_text(fn->fn, index)) : builtin("id");
            };
            sig->ret = type_of(expr.ret_type, expr.params.size());
            for (std::size_t i = 1; i < expr.params.size(); ++i)
                sig->params.push_back(type_of(expr.params[i].type, i));
            encoding = encode(*sig->ret) + "@:";
            for (auto const &p : sig->params)
                encoding += encode(*p);
        }

        auto full = std::make_shared<signature>(*sig);
        full->params.insert(full->params.begin(), {builtin("id"), builtin("SEL")});
        data->closures.push_back(std::make_unique<ffi::closure>(
            full,
            [&in, full, value, owned = returns_reference(selector), is_init = belongs_to_family(selector, "init")](
                void *const *args, void *ret)
            {
                interpreter::lock locked{in};
                auto *id = *static_cast<void **>(args[0]);
                auto self = from_c(id, false, false);
                ffi::run_callback(in, value, self, *full, args, 2, ret);
                if (full->ret->kind == ffi::c_kind::objc_id)
                    give_back(ret, owned);
                if (is_init)
                    runtime::get().release(id);
            }));
        rt.class_addMethod(cls, sel, data->closures.back()->code(), encoding.c_str());
    }

    add_dealloc(cls, super, *data);
    rt.registerClassPair(cls);
    type->native_class = cls;
    type->native_data = data;
    known_classes()[cls] = type;
}

/** ---- objects ---- */

id_object::id_object(void *id_, obj::type_object *type)
    : object{object_kind_value, type},
      id{id_}
{
}

id_object::~id_object()
{
    if (slots && type()->native_data)
        parked_slots()[id] = std::move(slots);
    runtime::get().release(id);
}

std::string id_object::to_str() const
{
    auto *cls = runtime::get().object_getClass(id);
    void *text = id;
    if (!responds(cls, "UTF8String"))
    {
        if (!responds(cls, "description"))
            return repr();
        text = send<void *>(id, "description");
        if (!text)
            return repr();
    }
    auto const *s = send<char const *>(text, "UTF8String");
    return s ? s : "";
}

std::string id_object::repr() const
{
    return "<" + type()->name + ">";
}

bool id_object::set_property(symbol name, object_ref value)
{
    if (slots && slots->find(name))
        return object::set_property(name, std::move(value));
    /** object.title = x is [object setTitle:x] */
    auto setter = "set" + name.str();
    setter[3] = static_cast<char>(std::toupper(static_cast<unsigned char>(setter[3])));
    if (!find_method(runtime::get().object_getClass(id), setter, 1))
        return false;
    call_method(interpreter::current(), type(), self_ref(), setter, {value});
    return true;
}

void retain(void *id)
{
    runtime::get().retain(id);
}

void *id_of(object_ref const &o)
{
    if (auto *i = obj::as<id_object>(o))
        return i->id;
    if (auto *t = obj::as<obj::type_object>(o))
        if (auto *native = native_base(t))
            return native->native_class;
    if (auto *p = obj::as<obj::pointer_object>(o))
        return p->address;
    return nullptr;
}

object_ref allocate(obj::type_object *type)
{
    return from_c(send<void *>(native_base(type)->native_class, "alloc"), false, true);
}

object_ref from_c(void *id, bool selector, bool owned)
{
    if (!id)
        return obj::null();
    auto &rt = runtime::get();
    if (selector)
        return obj::string(rt.sel_getName(id));

    auto *cls = rt.object_getClass(id);
    if (rt.class_isMetaClass(cls))
        return type_of_class(id)->self_ref();

    auto &in = interpreter::current();
    if (auto it = in.by_address.find(id); it != in.by_address.end())
        if (auto known = it->second.lock(); known && known->kind() == object_kind::objc)
        {
            if (owned)
                rt.release(id);
            return known;
        }

    if (!owned)
        rt.retain(id);
    auto o = obj::make_object<id_object>(id, type_of_class(cls));
    if (auto it = parked_slots().find(id); it != parked_slots().end())
    {
        o->slots = std::move(it->second);
        parked_slots().erase(it);
    }
    in.by_address[id] = object_ref{o};
    return o;
}

/** foundation objects, for the methods that receive an id */
static void *box(object_ref const &v)
{
    auto &rt = runtime::get();
    auto need = [&](char const *name)
    {
        auto *cls = rt.getClass(name);
        if (!cls)
            panic("can't convert {} to an Objective-C object without {}", v->type()->name, name);
        return cls;
    };

    switch (v->kind())
    {
    case object_kind::string:
        return send<void *>(
            need("NSString"), "stringWithUTF8String:", v->to_str().c_str());
    case object_kind::boolean:
        return send<void *>(
            need("NSNumber"), "numberWithBool:", static_cast<signed char>(obj::is_true(v)));
    case object_kind::int_:
    case object_kind::long_:
    {
        long long i = 0;
        obj::to_integer(v, i);
        return send<void *>(need("NSNumber"), "numberWithLongLong:", i);
    }
    case object_kind::double_:
    {
        double d = 0;
        obj::to_real(v, d);
        return send<void *>(need("NSNumber"), "numberWithDouble:", d);
    }
    case object_kind::array:
    {
        auto *array = send<void *>(need("NSMutableArray"), "array");
        for (auto const &item : static_cast<obj::array_object &>(*v).values)
            send<void>(array, "addObject:", box(item));
        return array;
    }
    case object_kind::map:
    {
        auto *dict = send<void *>(need("NSMutableDictionary"), "dictionary");
        for (auto const &[key, item] : static_cast<obj::map_object &>(*v).entries())
            send<void>(dict, "setObject:forKey:", box(item), box(key));
        return dict;
    }
    case object_kind::function:
    case object_kind::method:
        panic("a function needs a signature to be a block: use objc_block(\"int (int)\", fn)");
    default:
        if (auto *id = id_of(v))
            return id;
        panic("can't convert {} to an Objective-C object", v->type()->name);
    }
}

void *to_c(object_ref const &value, bool selector, ffi::conversion &conv)
{
    if (value->kind() == object_kind::null)
        return nullptr;
    conv.objects.push_back(value);
    if (selector)
    {
        if (value->kind() != object_kind::string)
            panic("a selector must be a string, like \"addObject:\"");
        return runtime::get().sel_registerName(value->to_str().c_str());
    }
    return box(value);
}

/** ---- __weak and @autoreleasepool ---- */

struct weak_reference
{
    explicit weak_reference(void *id)
    {
        runtime::get().initWeak(&slot, id);
    }
    ~weak_reference()
    {
        runtime::get().destroyWeak(&slot);
    }
    weak_reference(weak_reference const &) = delete;
    void *slot = nullptr;
};

object_ref make_weak(object_ref const &o)
{
    if (o->kind() != object_kind::objc)
        panic("objc_weak expects an Objective-C object, got {}", o->type()->name);
    auto weak = std::make_shared<weak_reference>(id_of(o));
    return obj::make_object<obj::reference_object>(
        [weak]
        {
            return from_c(runtime::get().loadWeakRetained(&weak->slot), false, true);
        },
        [](object_ref const &)
        {
            panic("a weak reference can't be changed");
        });
}

object_ref with_pool(interpreter &in, object_ref const &fn)
{
    autorelease_pool pool;
    return in.call(fn, {});
}

/** ---- blocks ---- */

struct block_literal
{
    struct description
    {
        unsigned long reserved = 0;
        unsigned long size = sizeof(block_literal);
    };
    void *isa = nullptr;
    int flags = 1 << 28; // BLOCK_IS_GLOBAL: nobody copies nor frees it
    int reserved = 0;
    void *invoke = nullptr;
    description *descriptor = nullptr;
};

struct block_owner : object
{
    block_owner()
        : object{object_kind::pointer, obj::types().object}
    {
    }
    block_literal literal;
    block_literal::description description;
    std::unique_ptr<ffi::closure> code;
};

object_ref make_block(object_ref const &fn, std::shared_ptr<signature> sig)
{
    auto owner = obj::make_object<block_owner>();
    auto full = std::make_shared<signature>(*sig);
    full->params.insert(full->params.begin(), builtin("pointer")); // the block itself

    auto &in = interpreter::current();
    owner->code = std::make_unique<ffi::closure>(full,
                                                 [&in, fn, full](void *const *args, void *ret)
                                                 {
                                                     ffi::run_callback(
                                                         in, fn, nullptr, *full, args, 1, ret);
                                                     if (full->ret->kind ==
                                                         ffi::c_kind::objc_id)
                                                         give_back(ret, false);
                                                 });
    owner->literal.isa = dlsym(RTLD_DEFAULT, "_NSConcreteGlobalBlock");
    owner->literal.invoke = owner->code->code();
    owner->literal.descriptor = &owner->description;
    return obj::make_object<obj::pointer_object>(&owner->literal, builtin("void"), owner);
}

} // namespace kpp::objc
