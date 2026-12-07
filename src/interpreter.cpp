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

#include "interpreter.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <expected>
#include <memory>
#include <print>
#include <string>
#include <vector>

#include "ast.hpp"
#include "error.hpp"
#include "ffi/fn.hpp"
#include "ffi/struct.hpp"
#include "ffi/type.hpp"
#include "function.hpp"
#include "method.hpp"
#include "object/o_block.hpp"
#include "object/o_bool.hpp"
#include "object/o_function.hpp"
#include "object/o_int.hpp"
#include "object/o_method.hpp"
#include "object/o_null.hpp"
#include "object/o_string.hpp"
#include "object/o_struct.hpp"
#include "object/object.hpp"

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

interpreter::interpreter(ast::program program_)
    : m_program{std::move(program_)}
{
    m_scopes.emplace_back();
}

auto interpreter::run(void) -> obj::object_ref<object>
{
    auto &body = m_program.body;
    if (body.empty())
        return obj::make_object<obj::null_object>();

    obj::object_ref<object> last;
    for (auto &expr : body)
        last = expr->accept(*this);

    return last;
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

auto interpreter::visit(ast::literal_expr<std::string> const &expr) -> obj::object_ref<object>
{
    return obj::make_object<obj::string_object>(expr.val);
}

auto interpreter::visit(ast::literal_expr<int> const &expr) -> obj::object_ref<object>
{
    return obj::make_object<obj::int_object>(expr.val);
}

auto interpreter::visit(ast::literal_expr<bool> const &expr) -> obj::object_ref<object>
{
    return obj::make_object<obj::bool_object>(expr.val);
}

auto interpreter::visit(ast::literal_expr<std::nullptr_t> const &expr) -> obj::object_ref<object>
{
    return obj::make_object<obj::null_object>();
}

auto interpreter::visit(ast::block_expr const &expr) -> obj::object_ref<object>
{
    return obj::make_object<obj::block_object>(&expr);
}

auto interpreter::visit(ast::function_expr const &expr) -> obj::object_ref<object>
{
    auto obj = obj::make_object<obj::function_object>(function{&expr});
    current_scope().define(expr.name, obj);
    return obj;
}

inline std::vector<obj::object_ref<object>>
to_objects(ast::expr_visitor &visitor, std::vector<ast::expr_ref<ast::expr>> const &args)
{
    std::vector<obj::object_ref<object>> vs;
    for (auto &expr : args)
    {
        auto v = expr->accept(visitor);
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
        last = e->accept(*this);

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

auto interpreter::visit(ast::call_expr const &expr) -> obj::object_ref<object>
{
    auto callee = expr.callee->accept(*this);

    if (callee->get_type() == obj::get_function_type() ||
        callee->get_type() == obj::get_method_type())
        return exec(callee, to_objects(*this, expr.args));

    /** run block */
    if (callee->get_type() == obj::get_block_type())
    {
        auto const *block = obj::obj_cast<ast::block_expr const *>(*callee);
        return run_block(*block);
    }

    /** run from string */
    if (callee->get_type() == obj::get_string_type())
    {
        auto const &string = obj::obj_cast<std::string>(*callee);
        if (auto r = lookup(string))
            return exec(r.value(), to_objects(*this, expr.args));
    }

    todo();
}

auto interpreter::visit(ast::var_decl_expr const &expr) -> obj::object_ref<object>
{
    auto val = expr.val->accept(*this);
    current_scope().define(expr.name, val);
    return val;
}

auto interpreter::visit(ast::return_expr const &expr) -> obj::object_ref<object>
{
    return expr.val->accept(*this);
}

auto interpreter::visit(ast::binary_expr const &expr) -> obj::object_ref<object>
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

    auto left = expr.left->accept(*this);
    auto right = expr.right->accept(*this);
    switch (expr.kind)
    {
    case ast::binary_expr::op_kind::add:
        return call_mtd(left, right, "plus");
    case ast::binary_expr::op_kind::sub:
        return call_mtd(left, right, "minus");
    case ast::binary_expr::op_kind::mul:
        return call_mtd(left, right, "times");
    case ast::binary_expr::op_kind::div:
        return call_mtd(left, right, "div");
    case ast::binary_expr::op_kind::mod:
        return call_mtd(left, right, "mod");
    case ast::binary_expr::op_kind::equals:
    {
        /** if left doesn't override the equals, we just compare refs */
        if (!left->get_method("equals"))
            return make_bool(left == right);
        return call_mtd(left, right, "equals");
    }
    case ast::binary_expr::op_kind::not_equals:
    {
        /** same as equals, see it's case. */
        if (!left->get_method("equals"))
            return make_bool(left != right);
        return make_bool(!obj::is_true(call_mtd(left, right, "equals")));
    }
    case ast::binary_expr::op_kind::less_than:
        return call_mtd(left, right, "less_than");
    case ast::binary_expr::op_kind::greater_than:
        return call_mtd(right, left, "less_than");
    case ast::binary_expr::op_kind::less_than_or_equal:
        return make_bool(!obj::is_true(call_mtd(right, left, "less_than")));
    case ast::binary_expr::op_kind::greater_than_or_equal:
        return make_bool(!obj::is_true(call_mtd(left, right, "less_than")));

    default:
        todo();
    }
}

auto interpreter::visit(ast::assignment_expr const &expr) -> obj::object_ref<object>
{
    auto value = expr.val->accept(*this);

    if (ctx == context::directive)
        return value;

    if (auto *id = dynamic_cast<ast::identifier_expr *>(expr.target.get()))
    {
        if (auto res = assign(id->name, value))
            return value;
        else
            panic("{}", res.error());
    }

    if (auto *member = dynamic_cast<ast::member_access_expr *>(expr.target.get()))
    {
        auto obj = member->obj->accept(*this);

        if (!obj)
            panic("null assignment target: {}", member->name);

        if (auto res = obj->set_property(member->name, value))
            return value;
        else
            panic("{}", res.error());
    }

    todo();
}
auto interpreter::visit(ast::identifier_expr const &expr) -> obj::object_ref<object>
{
    /** lookuo in the current scope */
    if (auto s = lookup(expr.name))
        return s.value();

    /** look in type table */
    if (auto t = obj::get_type(expr.name))
        return t.value();

    panic("undefined object or type {}", expr.name);
}

auto interpreter::visit(ast::member_access_expr const &expr) -> obj::object_ref<object>
{
    auto obj = expr.obj->accept(*this);

    if (!obj)
        panic("null object in member access: {}", expr.name);

    auto type = obj->get_type();

    if (auto mtd = obj->get_method(expr.name); mtd)
    {
        auto const &mt = obj::obj_cast<method &>(*mtd.value());
        return obj::make_object<obj::method_object>(method{obj, mt.fn});
    }

    if (type != obj::get_type_type())
    {
        if (auto mtd = type->get_method(expr.name); mtd)
        {
            auto const &mt = obj::obj_cast<method &>(*mtd.value());
            return obj::make_object<obj::method_object>(method{obj, mt.fn});
        }
    }

    if (auto prop = obj->get_property(expr.name); prop)
        return prop.value();

    panic("neither property nor method found for name {} in {}", expr.name, obj->get_name());
}

auto interpreter::visit(ast::namespace_access_expr const &expr) -> obj::object_ref<object>
{
    auto obj = expr.obj->accept(*this);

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
        return obj::make_method(expr.name,
                                [this, type, mtd](obj::object_ref<object>,
                                                  std::vector<obj::object_ref<object>> const &args,
                                                  ast::expr_visitor &)
                                {
                                    if (!args.empty() && args[0]->get_type() == type)
                                        return call_function(
                                            mtd.fn, args[0], {args.begin() + 1, args.end()});
                                    return call_function(mtd.fn, type, args);
                                });
    }

    /** static property */
    if (auto prop = type->get_static_property(expr.name); prop)
        return prop.value();

    panic("neither static property nor static method found for name {}", expr.name);
}

auto interpreter::visit(ast::aggregate_expr const &expr) -> obj::object_ref<object>
{
    todo();
}

auto interpreter::visit(ast::struct_aggregate_expr const &expr) -> obj::object_ref<object>
{
    auto struct_type =
        obj::make_object<obj::type_object>(expr.name, obj::get_type_type(), obj::get_type_type());

    for (auto &e : expr.block->body)
    {
        if (auto *fn = dynamic_cast<ast::function_expr *>(e.get()))
        {
            auto obj_fn = obj::make_object<obj::method_object>(method{nullptr, function{fn}});
            struct_type->define_method(fn->name, obj_fn);
        }
        else if (auto *var = dynamic_cast<ast::var_decl_expr *>(e.get()))
        {
            if (var->name != upper_case(var->name))
                struct_type->define_property(var->name, var->val->accept(*this));
            else
                struct_type->define_static_property(var->name, var->val->accept(*this));
        }
    }

    struct_type->define_method(
        "new",
        obj::make_method("new",
                         [struct_type](obj::object_ref<object>,
                                       std::vector<obj::object_ref<object>> const &args,
                                       ast::expr_visitor &visitor) -> obj::object_ref<object>
                         {
                             auto ins = obj::make_object<obj::struct_object>(struct_type);
                             if (auto it = struct_type->find_method("initialize");
                                 it != struct_type->methods_end())
                             {
                                 auto &mtd = obj::obj_cast<method &>(*it->second);
                                 (void)visitor.invoke_function(mtd.fn, ins, args);
                             }
                             return ins;
                         }));

    obj::deftypes.user_types[expr.name] = struct_type;

    return struct_type;
}

auto interpreter::visit(ast::namespace_aggregate_expr const &expr) -> obj::object_ref<object>
{
    todo();
}

auto interpreter::visit(ast::extern_function_directive_expr const &expr) -> obj::object_ref<object>
{
    ctx = context::directive;
    auto name = expr.name->accept(*this)->to_str();
    auto ret = expr.ret_type->accept(*this)->to_str();
    auto lib = expr.lib->accept(*this)->to_str();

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
    std::vector<ffi::type_ref> pts;
    for (auto &p : expr.params_types)
        pts.push_back(resolve(p->accept(*this)->to_str()));

    auto f = std::make_shared<ffi::fn>(std::move(pts), ret_t, sym);
    auto n = std::make_shared<native_function>(name, f, ret_t.kind);
    auto o = obj::make_object<obj::function_object>(n);
    current_scope().define(name, o);
    ctx = context::default_;
    return o;
}

auto interpreter::visit(ast::import_directive_expr const &expr) -> obj::object_ref<object>
{
    todo();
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

    return e.accept(*this)->to_str();
}

auto interpreter::visit(ast::extern_struct_directive_expr const &expr) -> obj::object_ref<object>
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
                                               ast::expr_visitor &) -> obj::object_ref<object>
                         {
                             if (args.size() != layout->fields.size())
                                 panic("{} expects {} fields, got {}",
                                       layout->name,
                                       layout->fields.size(),
                                       args.size());

                             auto ins = obj::make_object<obj::struct_object>(struct_type);
                             for (std::size_t i = 0; i < args.size(); ++i)
                                 ins->define_property(layout->fields[i].name, args[i]);
                             return ins;
                         }));

    obj::deftypes.user_types[name] = struct_type;
    return struct_type;
}

auto interpreter::visit(ast::conditional_expr const &expr) -> obj::object_ref<object>
{
    using ck = ast::conditional_expr::kind;

    /** while */
    if (expr.cond_kind == ck::cond_while)
    {
        obj::object_ref<object> last = obj::make_object<obj::null_object>();
        while (obj::is_true(expr.cond->accept(*this)))
            last = run_block(*expr.then_block);
        return last;
    }

    /** if */

    if (obj::is_true(expr.cond->accept(*this)))
        return run_block(*expr.then_block);

    if (expr.else_branch)
    {
        /** else block */
        if (auto *b = dynamic_cast<ast::block_expr const *>(expr.else_branch.get()))
            return run_block(*b);
        /** else if */
        return expr.else_branch->accept(*this);
    }

    return obj::make_object<obj::null_object>();
}

auto interpreter::visit(ast::unary_expr const &expr) -> obj::object_ref<object>
{
    auto v = expr.operand->accept(*this);
    switch (expr.kind)
    {
    case ast::unary_expr::op_kind::logical_not:
        return obj::make_object<obj::bool_object>(!obj::is_true(v));
    }
    todo();
}

} // namespace kpp
