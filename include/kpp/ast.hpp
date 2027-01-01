/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#pragma once

#include <concepts>
#include <cstddef>
#include <format>
#include <initializer_list>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <utility>
#include <vector>

#include "kpp/error.hpp"
#include "kpp/symbol.hpp"

namespace kpp::ast
{

template <typename T>
struct literal_expr;

struct block_expr;
struct function_expr;
struct call_expr;
struct var_decl_expr;
struct return_expr;
struct loop_control_expr;
struct binary_expr;
struct logical_expr;
struct assignment_expr;
struct identifier_expr;
struct member_access_expr;
struct namespace_access_expr;
struct namespace_expr;
struct struct_expr;
struct conditional_expr;
struct for_expr;
struct try_expr;
struct throw_expr;
struct super_expr;
struct unary_expr;
struct range_expr;
struct array_expr;
struct map_expr;
struct index_access_expr;
struct template_expr;
struct directive_expr;

struct expr_visitor
{
    virtual ~expr_visitor() = default;

    /** literals */
    virtual void visit(literal_expr<std::string> const &) = 0;
    virtual void visit(literal_expr<int> const &) = 0;
    virtual void visit(literal_expr<long> const &) = 0;
    virtual void visit(literal_expr<double> const &) = 0;
    virtual void visit(literal_expr<bool> const &) = 0;
    virtual void visit(literal_expr<std::nullptr_t> const &) = 0;

    virtual void visit(block_expr const &) = 0;
    virtual void visit(function_expr const &) = 0;
    virtual void visit(call_expr const &) = 0;
    virtual void visit(var_decl_expr const &) = 0;
    virtual void visit(return_expr const &) = 0;
    virtual void visit(loop_control_expr const &) = 0;
    virtual void visit(binary_expr const &) = 0;
    virtual void visit(logical_expr const &) = 0;
    virtual void visit(assignment_expr const &) = 0;
    virtual void visit(identifier_expr const &) = 0;
    virtual void visit(member_access_expr const &) = 0;
    virtual void visit(namespace_access_expr const &) = 0;
    virtual void visit(namespace_expr const &) = 0;
    virtual void visit(struct_expr const &) = 0;
    virtual void visit(conditional_expr const &) = 0;
    virtual void visit(for_expr const &) = 0;
    virtual void visit(try_expr const &) = 0;
    virtual void visit(throw_expr const &) = 0;
    virtual void visit(super_expr const &) = 0;
    virtual void visit(unary_expr const &) = 0;
    virtual void visit(range_expr const &) = 0;
    virtual void visit(array_expr const &) = 0;
    virtual void visit(map_expr const &) = 0;
    virtual void visit(index_access_expr const &) = 0;
    virtual void visit(template_expr const &) = 0;
    virtual void visit(directive_expr const &) = 0;
};

struct expr
{
    virtual ~expr() = default;
    virtual void accept(expr_visitor &) const = 0;
    virtual void print_tree(std::string &, std::string const &, bool) const = 0;
    /** some of them may be null */
    virtual std::vector<expr const *> nodes() const = 0;

    source_pos pos;
};

template <typename T>
    requires std::derived_from<T, expr>
using expr_ref = std::unique_ptr<T>;

using exprs = std::vector<expr_ref<expr>>;

template <std::derived_from<expr> Type, typename... Args>
expr_ref<Type> make_expr(source_pos pos, Args &&...args)
{
    auto e = std::make_unique<Type>(std::forward<Args>(args)...);
    e->pos = pos;
    return e;
}

/** prints `label` and its children below it; null children are skipped */
void print_node(std::string &out,
                std::string const &prefix,
                bool is_last,
                std::string const &label,
                std::vector<expr const *> const &children = {});

/** Implements accept and print_tree. Nodes only describe themselves with label() and children() */
template <typename Self>
struct node : expr
{
    void accept(expr_visitor &visitor) const override
    {
        visitor.visit(static_cast<Self const &>(*this));
    }

    void print_tree(std::string &out, std::string const &prefix, bool is_last) const override
    {
        auto &self = static_cast<Self const &>(*this);
        print_node(out, prefix, is_last, self.label(), self.children());
    }

    std::vector<expr const *> nodes() const override
    {
        return static_cast<Self const &>(*this).children();
    }
};

/** Represents a literal value
 *  For example:
 *    "Hello, World!" as std::string,
 *    10 as int, 10000000000 (or 10L) as long, 1.5 as double
 *    true (or false) as bool
 */
template <typename T>
struct literal_expr : node<literal_expr<T>>
{
    T val;

    literal_expr(T value_)
        : val{std::move(value_)}
    {
    }

    std::string label() const
    {
        if constexpr (std::same_as<T, std::nullptr_t>)
            return "null";
        else if constexpr (std::same_as<T, std::string>)
            return "string " + val;
        else if constexpr (std::same_as<T, bool>)
            return std::format("bool {}", val);
        else if constexpr (std::same_as<T, int>)
            return std::format("int {}", val);
        else if constexpr (std::same_as<T, long>)
            return std::format("long {}", val);
        else
            return std::format("double {}", val);
    }
    std::vector<expr const *> children() const
    {
        return {};
    }
};

/** Represents a Block in the code, `{ ... }` or `do ... end` */
struct block_expr : node<block_expr>
{
    exprs body;
    /** false when nothing is declared inside, so no scope has to be created to run it */
    bool needs_scope;

    block_expr(exprs body_, bool needs_scope_)
        : body{std::move(body_)},
          needs_scope{needs_scope_}
    {
    }

    std::string label() const
    {
        return "block";
    }
    std::vector<expr const *> children() const;
};

/** A type written in the source, `let x: uchar`, `work f(a: int*) -> Vec2`.
 *  In the language itself types are only informative, but C needs them.
 *  It can also be a block that returns the type's name. */
struct type_annotation
{
    std::string text;
    expr_ref<expr> computed;

    explicit operator bool() const
    {
        return !text.empty() || computed;
    }
};

struct param
{
    symbol name;
    type_annotation type;
    expr_ref<expr> default_value;
    /** `...rest`, takes all the remaining arguments as an array */
    bool rest = false;
};

/** Represents a function in the code
 *    work main(param1, param2 = 10, ...rest)
 *      // body here
 *    end
 *  Without a name it's an anonymous function: work(a, b) { a + b }
 */
struct function_expr : node<function_expr>
{
    std::string name;
    std::vector<param> params;
    type_annotation ret_type;
    expr_ref<block_expr> block;
    bool uses_super;
    /** same as params.size(), minus the ones that can be omitted */
    std::size_t required = 0;
    bool simple = true; // no defaults and no rest

    function_expr(std::string name_,
                  std::vector<param> params_,
                  type_annotation ret_type_,
                  expr_ref<block_expr> block_,
                  bool uses_super_);

    std::string label() const;
    std::vector<expr const *> children() const
    {
        return {block.get()};
    }
};

/** Represents a function call in the code
 *    print("Hello, World")
 */
struct call_expr : node<call_expr>
{
    expr_ref<expr> callee;
    exprs args;

    call_expr(expr_ref<expr> callee_, exprs args_)
        : callee{std::move(callee_)},
          args{std::move(args_)}
    {
    }

    std::string label() const
    {
        return "call";
    }
    std::vector<expr const *> children() const;
};

/** Represents a Variable Declaration
 *    let name = "Aquiles"
 *    let x: int = 0
 */
struct var_decl_expr : node<var_decl_expr>
{
    symbol name;
    /** `let do "x" end: int`, only for extern structs */
    expr_ref<expr> computed_name;
    type_annotation type;
    expr_ref<expr> val; // may be null when there's a type

    var_decl_expr(symbol name_, type_annotation type_, expr_ref<expr> value_)
        : name{name_},
          type{std::move(type_)},
          val{std::move(value_)}
    {
    }

    std::string label() const
    {
        return "var decl " + name.str() + (type.text.empty() ? "" : ": " + type.text);
    }
    std::vector<expr const *> children() const
    {
        return {computed_name.get(), type.computed.get(), val.get()};
    }
};

/** `return "Hi"` or just `return` */
struct return_expr : node<return_expr>
{
    expr_ref<expr> val;

    return_expr(expr_ref<expr> value_)
        : val{std::move(value_)}
    {
    }

    std::string label() const
    {
        return "return";
    }
    std::vector<expr const *> children() const
    {
        return {val.get()};
    }
};

/** break and continue */
struct loop_control_expr : node<loop_control_expr>
{
    bool is_break;

    loop_control_expr(bool is_break_)
        : is_break{is_break_}
    {
    }

    std::string label() const
    {
        return is_break ? "break" : "continue";
    }
    std::vector<expr const *> children() const
    {
        return {};
    }
};

/** Represents any Binary Expression
 *    5 + 5
 *    10 - 5
 */
struct binary_expr : node<binary_expr>
{
    enum class op_kind
    {
        add,
        sub,
        mul,
        div,
        mod,
        bit_and,
        bit_or,
        bit_xor,
        shift_left,
        shift_right,
        equals,
        not_equals,
        greater_than,
        less_than,
        greater_than_or_equal,
        less_than_or_equal
    };

    expr_ref<expr> left;
    expr_ref<expr> right;
    op_kind kind;

    binary_expr(expr_ref<expr> left_, expr_ref<expr> right_, op_kind kind_)
        : left{std::move(left_)},
          right{std::move(right_)},
          kind{kind_}
    {
    }

    /** the operator, "+", and the method that overloads it, "plus" */
    static char const *op_text(op_kind);
    static symbol op_method(op_kind);

    std::string label() const
    {
        return std::string{"binary "} + op_text(kind);
    }
    std::vector<expr const *> children() const
    {
        return {left.get(), right.get()};
    }
};

/** `a && b`, `a || b`. The right side only runs when needed */
struct logical_expr : node<logical_expr>
{
    expr_ref<expr> left;
    expr_ref<expr> right;
    bool is_and;

    logical_expr(expr_ref<expr> left_, expr_ref<expr> right_, bool is_and_)
        : left{std::move(left_)},
          right{std::move(right_)},
          is_and{is_and_}
    {
    }

    std::string label() const
    {
        return is_and ? "logical &&" : "logical ||";
    }
    std::vector<expr const *> children() const
    {
        return {left.get(), right.get()};
    }
};

/** Represents a Assignment Expression, <l-value> = <expr>
 *    name = "Aquiles"
 *    age += 1
 */
struct assignment_expr : node<assignment_expr>
{
    expr_ref<expr> target;
    expr_ref<expr> val;
    std::optional<binary_expr::op_kind> op; // for +=, -=, ...

    assignment_expr(expr_ref<expr> target_,
                    expr_ref<expr> value_,
                    std::optional<binary_expr::op_kind> op_)
        : target{std::move(target_)},
          val{std::move(value_)},
          op{op_}
    {
    }

    std::string label() const
    {
        return std::string{"assignment "} + (op ? binary_expr::op_text(*op) : "") + "=";
    }
    std::vector<expr const *> children() const
    {
        return {target.get(), val.get()};
    }
};

/** Represents a simple identifier */
struct identifier_expr : node<identifier_expr>
{
    symbol name;

    identifier_expr(symbol name_)
        : name{name_}
    {
    }

    std::string label() const
    {
        return "identifier " + name.str();
    }
    std::vector<expr const *> children() const
    {
        return {};
    }
};

/** Represents a object member access, `foo.bar` */
struct member_access_expr : node<member_access_expr>
{
    expr_ref<expr> obj;
    symbol name;

    member_access_expr(expr_ref<expr> obj_, symbol name_)
        : obj{std::move(obj_)},
          name{name_}
    {
    }

    std::string label() const
    {
        return "member access " + name.str();
    }
    std::vector<expr const *> children() const
    {
        return {obj.get()};
    }
};

/** Represents a namespace member access, `Foo::bar` */
struct namespace_access_expr : node<namespace_access_expr>
{
    expr_ref<expr> obj;
    symbol name;

    namespace_access_expr(expr_ref<expr> obj_, symbol name_)
        : obj{std::move(obj_)},
          name{name_}
    {
    }

    std::string label() const
    {
        return "namespace access " + name.str();
    }
    std::vector<expr const *> children() const
    {
        return {obj.get()};
    }
};

/** Represents a namespace
 *    namespace android do
 *      work people(name, age) ... end
 *    end
 */
struct namespace_expr : node<namespace_expr>
{
    symbol name;
    expr_ref<block_expr> block;

    namespace_expr(symbol name_, expr_ref<block_expr> block_)
        : name{name_},
          block{std::move(block_)}
    {
    }

    std::string label() const
    {
        return "namespace " + name.str();
    }
    std::vector<expr const *> children() const
    {
        return {block.get()};
    }
};

/** Represents an Struct
 *    struct dog : animal do
 *      let name = "Rex"
 *      let age: int = 0      // typed fields are stored exactly like in C
 *
 *      work bark(self) ... end
 *    end
 *
 *  `@extern struct` is the same thing, but every field needs a type.
 */
struct struct_expr : node<struct_expr>
{
    std::string name;
    expr_ref<expr> computed_name;
    expr_ref<expr> base; // null when it doesn't inherit
    expr_ref<block_expr> block;
    bool is_extern;
    bool is_union;

    struct_expr(std::string name_,
                expr_ref<expr> computed_name_,
                expr_ref<expr> base_,
                expr_ref<block_expr> block_,
                bool is_extern_,
                bool is_union_)
        : name{std::move(name_)},
          computed_name{std::move(computed_name_)},
          base{std::move(base_)},
          block{std::move(block_)},
          is_extern{is_extern_},
          is_union{is_union_}
    {
    }

    std::string label() const
    {
        return std::string{is_extern ? "extern " : ""} + (is_union ? "union " : "struct ") + name;
    }
    std::vector<expr const *> children() const
    {
        return {computed_name.get(), base.get(), block.get()};
    }
};

/** Represents if and while
 *   if (hi) {}
 *   else {}
 */
struct conditional_expr : node<conditional_expr>
{
    enum class kind
    {
        cond_if,
        cond_while
    };

    kind cond_kind;
    expr_ref<expr> cond;
    expr_ref<block_expr> then_block;
    expr_ref<expr> else_branch;

    conditional_expr(kind cond_kind_,
                     expr_ref<expr> cond_,
                     expr_ref<block_expr> then_block_,
                     expr_ref<expr> else_branch_)
        : cond_kind{cond_kind_},
          cond{std::move(cond_)},
          then_block{std::move(then_block_)},
          else_branch{std::move(else_branch_)}
    {
    }

    std::string label() const
    {
        return cond_kind == kind::cond_if ? "if" : "while";
    }
    std::vector<expr const *> children() const
    {
        return {cond.get(), then_block.get(), else_branch.get()};
    }
};

/** `for (x in values) { }`, `for (i in 0..10) { }`, `for (key, value in map) { }` */
struct for_expr : node<for_expr>
{
    symbol var;
    std::optional<symbol> second;
    expr_ref<expr> iterable;
    expr_ref<block_expr> block;

    for_expr(symbol var_,
             std::optional<symbol> second_,
             expr_ref<expr> iterable_,
             expr_ref<block_expr> block_)
        : var{var_},
          second{second_},
          iterable{std::move(iterable_)},
          block{std::move(block_)}
    {
    }

    std::string label() const
    {
        return "for " + var.str() + (second ? ", " + second->str() : "");
    }
    std::vector<expr const *> children() const
    {
        return {iterable.get(), block.get()};
    }
};

/** try { } catch (e) { } */
struct try_expr : node<try_expr>
{
    expr_ref<block_expr> block;
    std::optional<symbol> var;
    expr_ref<block_expr> handler;

    try_expr(expr_ref<block_expr> block_, std::optional<symbol> var_, expr_ref<block_expr> handler_)
        : block{std::move(block_)},
          var{var_},
          handler{std::move(handler_)}
    {
    }

    std::string label() const
    {
        return "try" + (var ? ", catch " + var->str() : "");
    }
    std::vector<expr const *> children() const
    {
        return {block.get(), handler.get()};
    }
};

struct throw_expr : node<throw_expr>
{
    expr_ref<expr> val;

    throw_expr(expr_ref<expr> value_)
        : val{std::move(value_)}
    {
    }

    std::string label() const
    {
        return "throw";
    }
    std::vector<expr const *> children() const
    {
        return {val.get()};
    }
};

/** `super.name`, looks for name starting at the parent of the struct where the method is */
struct super_expr : node<super_expr>
{
    symbol name;

    super_expr(symbol name_)
        : name{name_}
    {
    }

    std::string label() const
    {
        return "super " + name.str();
    }
    std::vector<expr const *> children() const
    {
        return {};
    }
};

/** Represents an Unary operator, `!null`, `-x`, `~x`, `&x` */
struct unary_expr : node<unary_expr>
{
    enum class op_kind
    {
        logical_not,
        negate,
        bit_not,
        address_accessor
    };

    op_kind kind;
    expr_ref<expr> operand;

    unary_expr(op_kind kind_, expr_ref<expr> operand_)
        : kind{kind_},
          operand{std::move(operand_)}
    {
    }

    std::string label() const
    {
        static constexpr char const *names[]{"!", "-", "~", "&"};
        return std::string{"unary "} + names[static_cast<int>(kind)];
    }
    std::vector<expr const *> children() const
    {
        return {operand.get()};
    }
};

/** `0..10`, from 0 to 9 */
struct range_expr : node<range_expr>
{
    expr_ref<expr> from;
    expr_ref<expr> to;

    range_expr(expr_ref<expr> from_, expr_ref<expr> to_)
        : from{std::move(from_)},
          to{std::move(to_)}
    {
    }

    std::string label() const
    {
        return "range";
    }
    std::vector<expr const *> children() const
    {
        return {from.get(), to.get()};
    }
};

/** Represents an array
 * let a = [0, 1, 2]
 */
struct array_expr : node<array_expr>
{
    exprs values;

    array_expr(exprs values_)
        : values{std::move(values_)}
    {
    }

    std::string label() const
    {
        return "array";
    }
    std::vector<expr const *> children() const;
};

/** Represents a map
 * let m = ["one": 1, "two": 2]
 * let empty = [:]
 */
struct map_expr : node<map_expr>
{
    std::vector<std::pair<expr_ref<expr>, expr_ref<expr>>> entries;

    map_expr(std::vector<std::pair<expr_ref<expr>, expr_ref<expr>>> entries_)
        : entries{std::move(entries_)}
    {
    }

    std::string label() const
    {
        return "map";
    }
    std::vector<expr const *> children() const;
};

/** The C++ types given to a template, `box<int>` */
struct template_expr : node<template_expr>
{
    expr_ref<expr> left;
    std::string args; // without < and >

    template_expr(expr_ref<expr> left_, std::string args_)
        : left{std::move(left_)},
          args{std::move(args_)}
    {
    }

    std::string label() const
    {
        return "template <" + args + ">";
    }

    std::vector<expr const *> children() const
    {
        return {left.get()};
    }
};

/** Represents an index access, `a[0]` */
struct index_access_expr : node<index_access_expr>
{
    expr_ref<expr> left;
    expr_ref<expr> index;

    index_access_expr(expr_ref<expr> left_, expr_ref<expr> index_)
        : left{std::move(left_)},
          index{std::move(index_)}
    {
    }

    std::string label() const
    {
        return "index access";
    }
    std::vector<expr const *> children() const
    {
        return {left.get(), index.get()};
    }
};

/** Represents any directive
 *    @import("module")
 *    @extern("puts", "int", "c", "string")
 *    @extern(name = "puts", ret = "int", lib = "c", params = ["string"])
 *    @cdef("c", "int puts(const char *);")
 *    @cinclude("stdio.h", "c")
 *    @cppdef("shapes", "class Circle { public: Circle(double r); double area(); };")
 *    @objc("NSString")
 */
struct directive_expr : node<directive_expr>
{
    struct arg
    {
        std::string label; // may be empty
        expr_ref<expr> value;
    };

    std::string name;
    std::vector<arg> args;

    directive_expr(std::string name_, std::vector<arg> args_)
        : name{std::move(name_)},
          args{std::move(args_)}
    {
    }

    std::string label() const
    {
        return "directive @" + name;
    }
    std::vector<expr const *> children() const;
};

struct program
{
    exprs body;
};

inline std::ostream &operator<<(std::ostream &os, expr const &expr)
{
    std::string out;
    expr.print_tree(out, "", true);
    return os << out;
}

} // namespace kpp::ast

template <>
struct std::formatter<kpp::ast::expr> : std::formatter<std::string>
{
    auto format(kpp::ast::expr const &expr, format_context &ctx) const
    {
        std::string out;
        expr.print_tree(out, "", true);
        return std::formatter<std::string>::format(out, ctx);
    }
};
