/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Copyright (C) 2026 Aquiles Trindade
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <https://www.gnu.org/licenses/>.
 */

#include "kpp/interpreter.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include "kpp/ast.hpp"
#include "kpp/error.hpp"
#include "kpp/ffi/fn.hpp"
#include "kpp/ffi/struct.hpp"
#include "kpp/ffi/type.hpp"
#include "kpp/function.hpp"
#include "kpp/lexer.hpp"
#include "kpp/method.hpp"
#include "kpp/object/o_array.hpp"
#include "kpp/object/o_block.hpp"
#include "kpp/object/o_bool.hpp"
#include "kpp/object/o_function.hpp"
#include "kpp/object/o_int.hpp"
#include "kpp/object/o_long.hpp"
#include "kpp/object/o_method.hpp"
#include "kpp/object/o_null.hpp"
#include "kpp/object/o_string.hpp"
#include "kpp/object/o_struct.hpp"
#include "kpp/object/object.hpp"
#include "kpp/parser.hpp"

namespace kpp
{

inline std::string upper_case(std::string s)
{
    std::transform(s.begin(),
                   s.end(),
                   s.begin(),
                   [](unsigned char c) -> char
                   {
                       return std::toupper(c);
                   });
    return s;
}

static std::string get_lib_full(std::string const &name)
{
#define prefix "lib"
#define sufix ".so"

    return prefix + name + sufix;
}

auto interpreter::eval(ast::program _program) -> obj::object_ref<object>
{
    m_program = std::move(_program);
    m_scopes.emplace_back();

    auto &body = m_program.body;
    if (body.empty())
        return obj::make_object<obj::null_object>();

    obj::object_ref<object> last;
    for (auto &expr : body)
        last = eval(*expr);

    return last;
}

auto interpreter::eval(ast::expr const &expr) -> obj::object_ref<object>
{
    expr.accept(*this);
    return std::move(m_result);
}

std::expected<obj::object_ref<object>, std::string> interpreter::lookup(std::string const &name)
{
    for (auto it = m_scopes.rbegin(); it != m_scopes.rend(); it++)
        if (it->contains(name))
            return it->get(name);
    return std::unexpected{std::format("undefined object: {}", name)};
}

std::expected<obj::object_ref<object>, std::string> interpreter::assign(std::string const &name,
                                                                        obj::object_ref<object> obj)
{
    for (auto it = m_scopes.rbegin(); it != m_scopes.rend(); it++)
        if (it->contains(name))
            if (it->set(name, obj))
                return obj;

    return std::unexpected{std::format("undefined object: {}", name)};
}

void interpreter::visit(ast::literal_expr<std::string> const &expr)
{
    m_result = obj::make_object<obj::string_object>(expr.val);
}

void interpreter::visit(ast::literal_expr<int> const &expr)
{
    m_result = obj::make_object<obj::int_object>(expr.val);
}

void interpreter::visit(ast::literal_expr<bool> const &expr)
{
    m_result = obj::make_object<obj::bool_object>(expr.val);
}

void interpreter::visit(ast::literal_expr<std::nullptr_t> const &expr)
{
    m_result = obj::make_object<obj::null_object>();
}

void interpreter::visit(ast::block_expr const &expr)
{
    m_result = obj::make_object<obj::block_object>(&expr);
}

void interpreter::visit(ast::function_expr const &expr)
{
    auto obj = obj::make_object<obj::function_object>(function{&expr});
    current_scope().define(expr.name, obj);
    remember_home(&expr);
    m_result = obj;
}

auto interpreter::to_objects(std::vector<ast::expr_ref<ast::expr>> const &args)
    -> std::vector<obj::object_ref<object>>
{
    std::vector<obj::object_ref<object>> vs;
    for (auto &expr : args)
    {
        auto v = eval(*expr);
        vs.push_back(v);
    }
    return vs;
}

auto interpreter::run_block(ast::block_expr const &block) -> obj::object_ref<object>
{
    m_scopes.emplace_back();

    obj::object_ref<object> last;
    for (auto &e : block.body)
        /** the last expr is the return value of block */
        last = eval(*e);

    m_scopes.pop_back();

    return last;
}

auto interpreter::call_function(function const &fn,
                                obj::object_ref<object> self,
                                std::vector<obj::object_ref<object>> args)
    -> obj::object_ref<object>
{
    if (fn.is_native())
    {
        auto nfn = fn.as_native();

        if (auto ffi_fn = nfn->get_ffi_fn())
            return (ffi_fn.value())->call(args);

        if (auto cb = nfn->get_callback())
            return (cb.value())(self, args);

        return nfn->m_fn(self, args, *this);
    }

    if (fn.is_common())
    {
        auto *common = fn.as_common();

        /** a module function must see the globals of its own module */
        auto home = m_homes.find(common);
        bool const has_home = home != m_homes.end();
        if (has_home)
        {
            scope globals = home->second; // shares the variables
            m_scopes.push_back(std::move(globals));
        }

        m_scopes.emplace_back();
        if (self)
        {
            if (!common->params.empty())
                current_scope().define(common->params[0], self);
            for (std::size_t i{1}; i < common->params.size() && (i - 1) < args.size(); ++i)
                current_scope().define(common->params[i], args[i - 1]);
        }
        else
        {
            for (std::size_t i = 0; i < common->params.size(); i++)
                current_scope().define(common->params[i], args[i]);
        }

        auto result = run_block(*common->block);
        m_scopes.pop_back();
        if (has_home)
            m_scopes.pop_back();
        return result;
    }

    panic("invalid function");
}

auto interpreter::invoke_function(function const &fn,
                                  obj::object_ref<object> self,
                                  std::vector<obj::object_ref<object>> args)
    -> obj::object_ref<object>
{
    return call_function(fn, self, args);
}

auto interpreter::exec(obj::object_ref<object> callee, std::vector<obj::object_ref<object>> args)
    -> obj::object_ref<object>
{
    /** call function */
    if (callee->get_type() == obj::get_function_type())
        return call_function(obj::obj_cast<function &>(*callee), nullptr, std::move(args));

    /** call method */
    if (callee->get_type() == obj::get_method_type())
    {
        auto const &mtd = obj::obj_cast<method &>(*callee);
        return call_function(mtd.fn, mtd.self, std::move(args));
    }

    todo();
}

void interpreter::visit(ast::call_expr const &expr)
{
    auto callee = eval(*expr.callee);

    if (callee->get_type() == obj::get_function_type() ||
        callee->get_type() == obj::get_method_type())
    {
        m_result = exec(callee, to_objects(expr.args));
        return;
    }

    /** run block */
    if (callee->get_type() == obj::get_block_type())
    {
        auto const *block = obj::obj_cast<ast::block_expr const *>(*callee);
        m_result = run_block(*block);
        return;
    }

    /** run from string */
    if (callee->get_type() == obj::get_string_type())
    {
        auto const &string = obj::obj_cast<std::string>(*callee);
        if (auto r = lookup(string))
        {
            m_result = exec(r.value(), to_objects(expr.args));
            return;
        }
    }

    todo();
}

void interpreter::visit(ast::var_decl_expr const &expr)
{
    auto val = eval(*expr.val);
    current_scope().define(expr.name, val);
    m_result = val;
}

void interpreter::visit(ast::return_expr const &expr)
{
    m_result = eval(*expr.val);
}

void interpreter::visit(ast::binary_expr const &expr)
{
    auto call_mtd = [this](auto &left, auto &right, auto const &name)
    {
        auto mtd_o = left->get_method(name);
        if (!mtd_o)
            panic("Method '{}(other)' not found for {}", name, left->get_name());
        auto const &mtd = obj::obj_cast<method &>(*mtd_o.value());
        auto args = std::vector{right};
        return call_function(mtd.fn, left, args);
    };

    auto make_bool = [](bool v)
    {
        return obj::make_object<obj::bool_object>(v);
    };

    auto left = eval(*expr.left);
    auto right = eval(*expr.right);
    switch (expr.kind)
    {
    case ast::binary_expr::op_kind::add:
        m_result = call_mtd(left, right, "plus");
        return;
    case ast::binary_expr::op_kind::sub:
        m_result = call_mtd(left, right, "minus");
        return;
    case ast::binary_expr::op_kind::mul:
        m_result = call_mtd(left, right, "times");
        return;
    case ast::binary_expr::op_kind::div:
        m_result = call_mtd(left, right, "div");
        return;
    case ast::binary_expr::op_kind::mod:
        m_result = call_mtd(left, right, "mod");
        return;
    case ast::binary_expr::op_kind::equals:
    {
        /** if left doesn't override the equals, we just compare refs */
        if (!left->get_method("equals"))
        {
            m_result = make_bool(left == right);
            return;
        }
        m_result = call_mtd(left, right, "equals");
        return;
    }
    case ast::binary_expr::op_kind::not_equals:
    {
        /** same as equals, see it's case. */
        if (!left->get_method("equals"))
        {
            m_result = make_bool(left != right);
            return;
        }
        m_result = make_bool(!obj::is_true(call_mtd(left, right, "equals")));
        return;
    }
    case ast::binary_expr::op_kind::less_than:
        m_result = call_mtd(left, right, "less_than");
        return;
    case ast::binary_expr::op_kind::greater_than:
        m_result = call_mtd(right, left, "less_than");
        return;
    case ast::binary_expr::op_kind::less_than_or_equal:
        m_result = make_bool(!obj::is_true(call_mtd(right, left, "less_than")));
        return;
    case ast::binary_expr::op_kind::greater_than_or_equal:
        m_result = make_bool(!obj::is_true(call_mtd(left, right, "less_than")));
        return;

    default:
        todo();
    }
}

void interpreter::visit(ast::assignment_expr const &expr)
{
    auto value = eval(*expr.val);

    if (ctx == context::directive)
    {
        m_result = value;
        return;
    }

    if (auto *id = dynamic_cast<ast::identifier_expr *>(expr.target.get()))
    {
        if (auto res = assign(id->name, value))
        {
            m_result = value;
            return;
        }
        else
            panic("{}", res.error());
    }

    if (auto *member = dynamic_cast<ast::member_access_expr *>(expr.target.get()))
    {
        auto obj = eval(*member->obj);

        if (!obj)
            panic("null assignment target: {}", member->name);

        if (auto res = obj->set_property(member->name, value))
        {
            m_result = value;
            return;
        }
        else
            panic("{}", res.error());
    }

    todo();
}
void interpreter::visit(ast::identifier_expr const &expr)
{
    /** lookuo in the current scope */
    if (auto s = lookup(expr.name))
    {
        m_result = s.value();
        return;
    }

    /** look in type table */
    if (auto t = obj::get_type(expr.name))
    {
        m_result = t.value();
        return;
    }

    panic("undefined object or type {}", expr.name);
}

void interpreter::visit(ast::member_access_expr const &expr)
{
    auto obj = eval(*expr.obj);

    if (!obj)
        panic("null object in member access: {}", expr.name);

    auto type = obj->get_type();

    if (auto mtd = obj->get_method(expr.name); mtd)
    {
        auto const &mt = obj::obj_cast<method &>(*mtd.value());
        m_result = obj::make_object<obj::method_object>(method{obj, mt.fn});
        return;
    }

    if (type != obj::get_type_type())
    {
        if (auto mtd = type->get_method(expr.name); mtd)
        {
            auto const &mt = obj::obj_cast<method &>(*mtd.value());
            m_result = obj::make_object<obj::method_object>(method{obj, mt.fn});
            return;
        }
    }

    if (auto prop = obj->get_property(expr.name); prop)
    {
        m_result = prop.value();
        return;
    }

    panic("neither property nor method found for name {} in {}", expr.name, obj->get_name());
}

void interpreter::visit(ast::namespace_access_expr const &expr)
{
    auto obj = eval(*expr.obj);

    /** module::name */
    if (auto mod = std::dynamic_pointer_cast<obj::module_object>(obj))
    {
        if (!mod->globals.contains(expr.name))
            panic("module {} has no member {}", mod->path, expr.name);
        m_result = mod->globals.get(expr.name);
        return;
    }

    auto type = std::dynamic_pointer_cast<obj::type_object>(obj);
    if (!type)
        panic("'::' can only be used on types");

    /** static method */
    if (auto mtd_o = type->get_method(expr.name); mtd_o)
    {
        auto mtd = obj::obj_cast<method &>(*mtd_o.value());

        // we return a wrapper that checks
        // if the first argument is the same type as the obj type
        // like:: car::get_engine(carInstance)
        // carInstance is an instance of car, so we "send" the instance
        // as self instead of the type.
        m_result = obj::make_method(
            expr.name,
            [this, type, mtd](obj::object_ref<object>,
                              std::vector<obj::object_ref<object>> const &args,
                              invoker &)
            {
                if (!args.empty() && args[0]->get_type() == type)
                    return call_function(mtd.fn, args[0], {args.begin() + 1, args.end()});
                return call_function(mtd.fn, type, args);
            });
        return;
    }

    /** static property */
    if (auto prop = type->get_static_property(expr.name); prop)
    {
        m_result = prop.value();
        return;
    }

    panic("neither static property nor static method found for name {}", expr.name);
}

void interpreter::visit(ast::aggregate_expr const &expr)
{
    todo();
}

void interpreter::visit(ast::struct_aggregate_expr const &expr)
{
    auto builtin = obj::get_builtin_type(expr.name);
    auto struct_type = (builtin) ? *builtin
                                 : obj::make_object<obj::type_object>(
                                       expr.name, obj::get_type_type(), obj::get_type_type());

    for (auto &e : expr.block->body)
    {
        if (auto *fn = dynamic_cast<ast::function_expr *>(e.get()))
        {
            auto obj_fn = obj::make_object<obj::method_object>(method{nullptr, function{fn}});
            struct_type->define_method(fn->name, obj_fn);
            remember_home(fn);
        }
        else if (auto *var = dynamic_cast<ast::var_decl_expr *>(e.get()))
        {
            if (var->name != upper_case(var->name))
                struct_type->define_property(var->name, eval(*var->val));
            else
                struct_type->define_static_property(var->name, eval(*var->val));
        }
    }

    if (!builtin)
    {
        struct_type->define_method(
            "new",
            obj::make_method("new",
                             [struct_type](obj::object_ref<object>,
                                           std::vector<obj::object_ref<object>> const &args,
                                           invoker &inv) -> obj::object_ref<object>
                             {
                                 auto ins = obj::make_object<obj::struct_object>(struct_type);
                                 if (auto it = struct_type->find_method("initialize");
                                     it != struct_type->methods_end())
                                 {
                                     auto &mtd = obj::obj_cast<method &>(*it->second);
                                     (void)inv.invoke_function(mtd.fn, ins, args);
                                 }
                                 return ins;
                             }));

        obj::deftypes.user_types[expr.name] = struct_type;
    }

    m_result = struct_type;
}

void interpreter::visit(ast::extern_function_directive_expr const &expr)
{
    ctx = context::directive;
    auto name = eval(*expr.name)->to_str();
    auto ret = eval(*expr.ret_type)->to_str();
    auto lib = eval(*expr.lib)->to_str();

    auto so = soman.load(get_lib_full(lib));
    auto sym = so->sym(name);
    if (!sym)
        panic("no sym found for {} from {} due to {}", name, lib, so->get_error());

    auto resolve = [](std::string const &s)
    {
        auto t = ffi::resolve_type(s);
        if (!t)
            panic("expected a valid CType or extern struct, not {}", s);
        return *t;
    };

    auto ret_t = resolve(ret);
    if (ret_t.kind == ffi::c_type::pointer && ret_t.layout)
        panic("returning {} is not supported yet", ret);
    std::vector<ffi::type_ref> pts;
    for (auto &p : expr.params_types)
        pts.push_back(resolve(eval(*p)->to_str()));

    auto f = std::make_shared<ffi::fn>(std::move(pts), ret_t, sym);
    auto n = std::make_shared<native_function>(name, f, ret_t.kind);
    auto o = obj::make_object<obj::function_object>(n);
    current_scope().define(name, o);
    ctx = context::default_;
    m_result = o;
}

static ast::program parse_file(std::string const &path)
{
    std::ifstream ifs{path};
    if (!ifs.is_open())
        panic("cannot open file {}", path);
    std::string content{std::istreambuf_iterator<char>{ifs}, {}};
    content += '\n';

    file_data fd{path, content};
    lexer l{};
    l.tokenize(&fd);

    parser p{};
    return p.parse(fd);
}

void interpreter::remember_home(ast::function_expr const *fn)
{
    if (m_loading)
        m_homes.insert_or_assign(fn, m_loading->globals);
}

auto interpreter::import_module(std::string const &name) -> std::shared_ptr<obj::module_object>
{
    namespace fs = std::filesystem;

    /** relative to the module doing the import, or to the cwd in the main file */
    fs::path base = m_loading ? fs::path{m_loading->path}.parent_path() : fs::current_path();
    fs::path file = base / (name + ".kpp");

    if (!fs::exists(file))
        panic("cannot import {}: {} not found", name, file.string());

    auto key = fs::canonical(file).string();
    if (auto it = m_modules.find(key); it != m_modules.end())
    {
        if (it->second->loading)
            panic("circular import of {}", name);
        return it->second;
    }

    auto mod = std::make_shared<obj::module_object>(key);
    mod->program = parse_file(key);
    m_modules.emplace(key, mod);

    /** the module runs on its own scope stack, it can't see the importer */
    std::vector<scope> saved_scopes;
    saved_scopes.swap(m_scopes);
    auto *previous = m_loading;

    m_scopes.push_back(mod->globals);
    m_loading = mod.get();

    for (auto &e : mod->program.body)
        (void)eval(*e);

    m_loading = previous;
    m_scopes.swap(saved_scopes);
    mod->loading = false;

    return mod;
}

void interpreter::visit(ast::import_directive_expr const &expr)
{
    auto name = eval(*expr.name)->to_str();
    m_result = import_module(name);
}

static std::string ident_name(ast::expr const &e, char const *what)
{
    if (auto *id = dynamic_cast<ast::identifier_expr const *>(&e))
        return id->name;
    panic("expected an identifier as {}", what);
}

auto interpreter::directive_text(ast::expr const &e) -> std::string
{
    if (auto *id = dynamic_cast<ast::identifier_expr const *>(&e))
        return id->name;

    if (auto *block = dynamic_cast<ast::block_expr const *>(&e))
        return run_block(*block)->to_str();

    return eval(e)->to_str();
}

void interpreter::visit(ast::extern_struct_directive_expr const &expr)
{
    ctx = context::directive;

    auto name = directive_text(*expr.name);

    std::vector<std::pair<std::string, ffi::c_type>> decls;
    for (auto const &f : expr.fields)
    {
        auto field_name = directive_text(*f.name);
        auto type_name = directive_text(*f.type);

        auto ct = ffi::to_c_type(type_name);
        if (!ct || *ct == ffi::c_type::void_)
            panic("invalid type {} for field {}.{}", type_name, name, field_name);

        decls.emplace_back(std::move(field_name), *ct);
    }

    ctx = context::default_;

    auto layout = std::make_shared<ffi::struct_layout>(name, std::move(decls));
    ffi::struct_registry()[name] = layout;

    auto struct_type =
        obj::make_object<obj::type_object>(name, obj::get_type_type(), obj::get_type_type());

    for (auto const &f : layout->fields)
        struct_type->define_property(f.name, obj::make_object<obj::null_object>());

    struct_type->define_method(
        "new",
        obj::make_method("new",
                         [struct_type, layout](obj::object_ref<object>,
                                               std::vector<obj::object_ref<object>> const &args,
                                               invoker &) -> obj::object_ref<object>
                         {
                             if (args.size() != layout->fields.size())
                                 panic("{} expects {} fields, got {}",
                                       layout->name,
                                       layout->fields.size(),
                                       args.size());

                             auto ins = obj::make_object<obj::struct_object>(struct_type);
                             ins->bind_layout(layout);
                             for (std::size_t i = 0; i < args.size(); ++i)
                                 ins->define_property(layout->fields[i].name, args[i]);
                             return ins;
                         }));

    obj::deftypes.user_types[name] = struct_type;
    m_result = struct_type;
}

void interpreter::visit(ast::conditional_expr const &expr)
{
    using ck = ast::conditional_expr::kind;

    /** while */
    if (expr.cond_kind == ck::cond_while)
    {
        obj::object_ref<object> last = obj::make_object<obj::null_object>();
        while (obj::is_true(eval(*expr.cond)))
            last = run_block(*expr.then_block);
        m_result = last;
        return;
    }

    /** if */

    if (obj::is_true(eval(*expr.cond)))
    {
        m_result = run_block(*expr.then_block);
        return;
    }

    if (expr.else_branch)
    {
        /** else block */
        if (auto *b = dynamic_cast<ast::block_expr const *>(expr.else_branch.get()))
            m_result = run_block(*b);
        else
            m_result = eval(*expr.else_branch);
        return;
    }

    m_result = obj::make_object<obj::null_object>();
}

void interpreter::visit(ast::unary_expr const &expr)
{
    auto v = eval(*expr.operand);
    switch (expr.kind)
    {
    case ast::unary_expr::op_kind::logical_not:
        m_result = obj::make_object<obj::bool_object>(!obj::is_true(v));
        return;
    case ast::unary_expr::op_kind::address_accessor:
    {
        auto target = std::dynamic_pointer_cast<obj::struct_object>(v);
        if (!target || !target->layout())
            panic("& only works on extern structs");

        auto pointer_ty = obj::get_type("pointer");
        if (!pointer_ty)
            panic("no struct pointer defined: {}", pointer_ty.error());

        auto addr = static_cast<long>(reinterpret_cast<std::intptr_t>(target->data()));
        auto res = pointer_ty.value()->call_method(
            "new", {obj::make_object<obj::long_object>(addr), v}, *this);
        if (!res)
            panic("failed to create pointer: {}", res.error());

        m_result = res.value();
        return;
    }
    }
    todo();
}

void interpreter::visit(ast::array_expr const &expr)
{
    auto values = to_objects(expr.values);
    m_result = obj::make_object<obj::array_object>(values);
}

void interpreter::visit(ast::index_access_expr const &expr)
{
    auto left = eval(*expr.left);
    auto index = eval(*expr.index);
    if (!left->get_method("at"))
        panic("Method 'at(idx)' not found for {}", left->get_name());

    auto ret = left->call_method("at", {index}, *this);
    if (!ret.has_value())
        panic("Can't call method 'at(idx)' for {}: {}", left->get_name(), ret.error());

    m_result = ret.value();
    return;
}

} // namespace kpp
