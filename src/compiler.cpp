/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
/*
 * AST -> bytecode.
 *
 * The whole program is compiled twice. The first time only finds which variables are used by inner
 * functions, since they need a cell from the beginning, and the second one generates the code.
 */
#include "kpp/bytecode.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <set>
#include <unordered_map>

namespace kpp::bytecode
{

namespace
{

/** how many values an array literal can have before being created in parts */
constexpr std::size_t many_values = 64;

symbol const &super_self()
{
    static symbol const s{"<super self>"};
    return s;
}
symbol const &super_type()
{
    static symbol const s{"<super type>"};
    return s;
}

/** the name in `@extern("puts", ...)`, or null if it's only known while running */
std::string const *extern_name(ast::directive_expr const &expr)
{
    if (expr.name != "extern")
        return nullptr;
    ast::expr const *value = nullptr;
    for (auto const &a : expr.args)
        if (a.label == "name" || (!value && a.label.empty()))
        {
            value = a.value.get();
            if (!a.label.empty())
                break;
        }
    auto *text = dynamic_cast<ast::literal_expr<std::string> const *>(value);
    return text ? &text->val : nullptr;
}

/** the names created in the same scope as `e` */
void find_declarations(ast::expr const *e, std::vector<symbol> &out)
{
    if (!e || dynamic_cast<ast::block_expr const *>(e) || dynamic_cast<ast::try_expr const *>(e))
        return;
    if (auto *fn = dynamic_cast<ast::function_expr const *>(e))
    {
        if (!fn->name.empty())
            out.push_back(fn->name);
        return;
    }
    if (auto *ns = dynamic_cast<ast::namespace_expr const *>(e))
    {
        out.push_back(ns->name);
        return;
    }
    if (auto *loop = dynamic_cast<ast::for_expr const *>(e))
        return find_declarations(loop->iterable.get(), out);
    if (auto *type = dynamic_cast<ast::struct_expr const *>(e))
    {
        find_declarations(type->base.get(), out);
        for (auto const &member : type->block->body)
            if (auto *var = dynamic_cast<ast::var_decl_expr const *>(member.get()))
                find_declarations(var->val.get(), out);
        if (!type->computed_name)
            out.push_back(type->name);
        return;
    }
    if (auto *var = dynamic_cast<ast::var_decl_expr const *>(e))
        out.push_back(var->name);
    else if (auto *directive = dynamic_cast<ast::directive_expr const *>(e))
        if (auto *name = extern_name(*directive))
            out.push_back(*name);
    for (auto const *child : e->nodes())
        find_declarations(child, out);
}

/** true when running `e` can change the variable */
bool changes(ast::expr const *e, symbol name)
{
    if (!e)
        return false;
    if (auto *assign = dynamic_cast<ast::assignment_expr const *>(e))
        if (auto *id = dynamic_cast<ast::identifier_expr const *>(assign->target.get()))
            if (id->name == name)
                return true;
    if (auto *fn = dynamic_cast<ast::function_expr const *>(e))
        return fn->name == name.str();
    if (dynamic_cast<ast::directive_expr const *>(e) || dynamic_cast<ast::struct_expr const *>(e))
        return true;
    if (auto *var = dynamic_cast<ast::var_decl_expr const *>(e); var && var->name == name)
        return true;
    if (auto *ns = dynamic_cast<ast::namespace_expr const *>(e); ns && ns->name == name)
        return true;
    auto const children = e->nodes();
    return std::any_of(children.begin(),
                       children.end(),
                       [&](auto const *child)
                       {
                           return changes(child, name);
                       });
}

/** what the first pass finds. Variables and functions always have the same number in both */
struct analysis
{
    std::set<std::size_t> captured;
    std::set<std::size_t> own_env;
    std::size_t variables = 0;
    std::size_t functions = 0;
};

struct operand
{
    std::uint16_t index = 0;
    bool temporary = false;
    /** when it's directly the register of a variable */
    symbol const *variable = nullptr;
};

enum class variable_state
{
    /** nothing was assigned yet. Inner functions may run after that */
    pending,
    /** it was declared in something that may not run, like the right side of && */
    maybe,
    declared,
};

struct variable
{
    symbol name;
    std::size_t id;
    std::uint16_t index;
    variable_state state = variable_state::pending;
    std::uint32_t start = 0;
};

struct block_scope
{
    /** a file or namespace: the variables are found by name */
    bool by_name = false;
    std::vector<variable> variables{};
    std::uint16_t first = 0;
    int conditional = 0;
};

struct loop_context
{
    std::vector<std::size_t> breaks, continues;
    std::uint16_t first_free;
    std::uint16_t result;
    std::uint16_t env;
};

struct function_context
{
    code *out;
    function_context *parent;
    std::size_t id;
    std::vector<block_scope> scopes{};
    std::vector<loop_context> loops{};
    std::unordered_map<std::size_t, std::uint16_t> captures{};
    std::uint16_t top = 0;
    /** how many things that may not run we're inside of */
    int conditional = 0;
    /** the register of the namespace that is open */
    std::uint16_t env = no_register;
    source_pos const *pos = nullptr;
    /** the last instruction that only writes Ra, when its destination can still be changed */
    std::size_t last_result = SIZE_MAX;
};

/** somewhere where a variable may be. They're tried in order, until one that has a value */
struct place
{
    enum class kind
    {
        reg,
        cell,
        capture,
        inner_names, // in the namespaces that are open, `index` of them
        global,
    };
    kind where;
    std::uint16_t index = 0;
    bool certain = false;
    symbol const *name = nullptr;
};

struct compiler final : private ast::expr_visitor
{
    explicit compiler(analysis &found)
        : m_found{found}
    {
        m_found.variables = m_found.functions = 0;
    }

    std::unique_ptr<code> compile_program(ast::program const &program)
    {
        auto out = std::make_unique<code>();
        function_context context{.out = out.get(), .parent = nullptr, .id = m_found.functions++};
        m_fn = &context;
        static source_pos const nowhere;
        context.pos = program.body.empty() ? &nowhere : &program.body[0]->pos;
        context.scopes.push_back({.by_name = true});
        auto const result = allocate();
        statements(program.body, result);
        emit(op::ret, 0, result, 0, temporary_b);
        finish();
        return out;
    }

private:
    analysis &m_found;
    function_context *m_fn = nullptr;
    operand m_result;
    /** false when nobody will use the value, so there's no need to create it */
    bool m_wanted = true;

    /**** instructions ****/

    code &out()
    {
        return *m_fn->out;
    }

    std::uint32_t here() const
    {
        return static_cast<std::uint32_t>(m_fn->out->body.size());
    }

    instruction &push(instruction i)
    {
        out().body.push_back(i);
        out().positions.push_back(m_fn->pos);
        return out().body.back();
    }

    void emit(op o, std::uint16_t a = 0, std::uint16_t b = 0, std::uint16_t c = 0, int flags = 0)
    {
        instruction i{.code = o, .flags = static_cast<std::uint8_t>(flags), .a = a, .b = b};
        i.c = c;
        push(i);
    }

    void emit_wide(op o, std::uint16_t a, std::size_t wide, int flags = 0)
    {
        instruction i{.code = o, .flags = static_cast<std::uint8_t>(flags), .a = a, .b = 0};
        i.wide = static_cast<std::uint32_t>(wide);
        push(i);
    }

    static int flags(operand const &b, operand const &c = {})
    {
        return (b.temporary ? temporary_b : 0) | (c.temporary ? temporary_c : 0);
    }

    /** an instruction that puts its result in a new temporary register */
    operand emit_result(op o, std::uint16_t b = 0, std::uint16_t c = 0, int flags = 0)
    {
        auto const a = allocate();
        m_fn->last_result = here();
        emit(o, a, b, c, flags);
        return {a, true};
    }

    /** changes the destination of the last instruction, when it was what created `value` */
    bool redirect(operand const &value, std::uint16_t destination)
    {
        auto const last = m_fn->last_result;
        if (!value.temporary || last >= here())
            return false;
        for (auto i = last + 1; i < here(); ++i)
            if (out().body[i].code != op::ext)
                return false;
        if (out().body[last].a != value.index)
            return false;
        out().body[last].a = destination;
        m_fn->last_result = SIZE_MAX;
        return true;
    }

    /** jumps without a destination yet */
    using jumps = std::vector<std::size_t>;

    void jump(jumps &list, op o = op::jump, std::uint16_t a = 0, int flags = 0)
    {
        list.push_back(here());
        emit_wide(o, a, 0, flags);
    }

    void jump_to(std::size_t target)
    {
        emit_wide(op::jump, 0, target);
    }

    /** the next instruction is the destination of these jumps */
    void land(jumps const &list)
    {
        land(list, here());
        m_fn->last_result = SIZE_MAX;
    }
    void land(jumps const &list, std::size_t target)
    {
        for (auto const i : list)
            out().body[i].wide = static_cast<std::uint32_t>(target);
    }

    /**** registers and constants ****/

    [[noreturn]] void too_big()
    {
        throw syntax_error{"this function is too big", *m_fn->pos};
    }

    std::uint16_t allocate(std::size_t count = 1)
    {
        auto const first = m_fn->top;
        if (first + count >= constant_bit)
            too_big();
        m_fn->top = static_cast<std::uint16_t>(first + count);
        out().registers = std::max(out().registers, m_fn->top);
        return first;
    }

    std::uint16_t name(symbol s)
    {
        auto &names = out().names;
        auto it = std::find(names.begin(), names.end(), s);
        if (it == names.end())
            it = names.insert(names.end(), s);
        if (names.size() >= no_register)
            too_big();
        return static_cast<std::uint16_t>(it - names.begin());
    }

    std::uint16_t new_global_cache()
    {
        out().global_caches.emplace_back();
        if (out().global_caches.size() >= no_register)
            too_big();
        return static_cast<std::uint16_t>(out().global_caches.size() - 1);
    }

    operand constant(object_ref value)
    {
        auto &constants = out().constants;
        auto const is_text = value->is(object_kind::string);
        auto const searched = std::min<std::size_t>(constants.size(), 32);
        std::size_t index = constants.size();
        for (std::size_t i = 0; i < searched && !is_text; ++i)
            if (constants[i] == value)
                index = i;
        if (index == constants.size())
            constants.push_back(std::move(value));
        if (index < constant_bit - 1u)
            return {static_cast<std::uint16_t>(index | constant_bit)};

        auto const a = allocate();
        m_fn->last_result = here();
        emit_wide(op::load_const, a, index);
        return {a, true};
    }
    operand null()
    {
        return constant(obj::null());
    }
    operand text(std::string const &s)
    {
        return constant(obj::string(s));
    }

    /**** expressions ****/

    /** Every temporary result goes to the first free register, which is the only one still in use
     *  after this */
    operand value(ast::expr const &e, bool wanted = true)
    {
        auto const old_pos = std::exchange(m_fn->pos, &e.pos);
        auto const old_wanted = std::exchange(m_wanted, wanted);
        auto const mark = m_fn->top;
        m_result = {};
        e.accept(*this);
        m_fn->top = m_result.temporary ? static_cast<std::uint16_t>(mark + 1) : mark;
        m_wanted = old_wanted;
        m_fn->pos = old_pos;
        return m_result;
    }

    /** the instruction that uses it can't change it or keep it, so texts aren't copied */
    operand read_only(ast::expr const &e)
    {
        if (auto *s = dynamic_cast<ast::literal_expr<std::string> const *>(&e))
            return text(s->val);
        return value(e);
    }

    /** `x + (x = 2)`: the first x needs to be copied */
    template <typename... Exprs>
    operand protect(operand o, Exprs const *...next)
    {
        if (o.variable && (changes(next, *o.variable) || ...))
            return to_temporary(o);
        return o;
    }

    operand to_temporary(operand const &o)
    {
        return o.temporary ? o : emit_result(op::move, o.index);
    }

    /** in the first free register */
    std::uint16_t value_in_register(ast::expr const &e)
    {
        return to_temporary(value(e)).index;
    }

    void store(std::uint16_t destination, operand const &o)
    {
        if (!redirect(o, destination))
            emit(op::move, destination, o.index, 0, flags(o));
    }

    void discard(ast::expr const &e)
    {
        auto const mark = m_fn->top;
        auto const o = value(e, false);
        m_fn->top = mark;
        if (!o.temporary)
            return;
        /** calls know how to ignore the result */
        auto const last = m_fn->last_result;
        if (last < here())
        {
            auto const code = out().body[last].code;
            if ((code == op::call || code == op::call_super || code == op::call_member) &&
                redirect(o, no_register))
                return;
        }
        emit(op::clear, o.index, 1);
    }

    /** the last one is the value of all of them */
    void statements(ast::exprs const &body, std::uint16_t destination)
    {
        auto const wanted = destination != no_register;
        for (std::size_t i = 0; i < body.size(); ++i)
        {
            if (!wanted || i + 1 < body.size())
                discard(*body[i]);
            else
            {
                auto const mark = m_fn->top;
                store(destination, value(*body[i]));
                m_fn->top = mark;
            }
        }
        if (wanted && body.empty())
            store(destination, null());
    }

    /**** scopes ****/

    variable &new_variable(symbol name)
    {
        auto &scope = m_fn->scopes.back();
        scope.variables.push_back(
            {.name = name, .id = m_found.variables++, .index = allocate()});
        return scope.variables.back();
    }

    bool is_captured(variable const &v) const
    {
        return m_found.captured.contains(v.id);
    }

    static variable *find_in(block_scope &scope, symbol name)
    {
        for (auto it = scope.variables.rbegin(); it != scope.variables.rend(); ++it)
            if (it->name == name)
                return &*it;
        return nullptr;
    }

    void open_scope(ast::exprs const *body, std::initializer_list<symbol> first = {})
    {
        m_fn->scopes.push_back({.first = m_fn->top, .conditional = m_fn->conditional});
        for (auto const &n : first)
            new_variable(n);
        reserve(body);
    }

    /** registers for everything that is declared in the scope */
    void reserve(ast::exprs const *body)
    {
        std::vector<symbol> names;
        if (body)
            for (auto const &e : *body)
                find_declarations(e.get(), names);
        for (auto const &n : names)
            if (!find_in(m_fn->scopes.back(), n))
                new_variable(n);
    }

    void close_scope()
    {
        auto const &scope = m_fn->scopes.back();
        if (!scope.variables.empty())
            emit(op::clear, scope.first, static_cast<std::uint16_t>(scope.variables.size()));
        forget_scope();
    }
    void forget_scope()
    {
        auto const &scope = m_fn->scopes.back();
        for (auto const &v : scope.variables)
            if (v.state != variable_state::pending)
                out().locals.push_back({v.name, v.index, v.start, here()});
        if (!scope.variables.empty())
            m_fn->top = scope.first;
        m_fn->scopes.pop_back();
    }

    void mark_declared(variable &v)
    {
        if (v.state == variable_state::pending)
            v.start = here();
        if (m_fn->conditional == m_fn->scopes.back().conditional)
            v.state = variable_state::declared;
        else if (v.state == variable_state::pending)
            v.state = variable_state::maybe;
    }

    /** `let name = o`. Returns where the value is after that */
    operand define(symbol const &n, operand const &o)
    {
        auto &scope = m_fn->scopes.back();
        if (scope.by_name)
        {
            emit(op::define_global, name(n), o.index); // `o` is still used after this
            return o;
        }
        auto *v = find_in(scope, n);
        if (!v)
            throw syntax_error{"internal error: no register for " + n.str(), *m_fn->pos};
        if (is_captured(*v))
        {
            emit(op::set_cell, v->index, o.index);
            mark_declared(*v);
            return o;
        }
        store(v->index, o);
        mark_declared(*v);
        return {v->index, false, &v->name};
    }

    /** the index in the captures of `fn` of a variable that belongs to an outer function */
    std::uint16_t capture_of(function_context &fn, function_context &owner, variable const &v)
    {
        if (auto it = fn.captures.find(v.id); it != fn.captures.end())
            return it->second;
        bool const direct = fn.parent == &owner;
        auto const index = direct ? v.index : capture_of(*fn.parent, owner, v);
        auto &list = fn.out->captures;
        list.push_back({v.name, direct, index});
        auto const at = static_cast<std::uint16_t>(list.size() - 1);
        fn.captures.emplace(v.id, at);
        return at;
    }

    std::vector<place> find(symbol const &n)
    {
        std::vector<place> places;
        int namespaces = 0, searched = 0;
        for (auto *fn = m_fn; fn; fn = fn->parent)
        {
            for (auto scope = fn->scopes.rbegin(); scope != fn->scopes.rend(); ++scope)
            {
                if (scope->by_name)
                {
                    namespaces++;
                    continue;
                }
                auto *v = find_in(*scope, n);
                if (!v || (fn == m_fn && v->state == variable_state::pending))
                    continue;
                if (namespaces > searched)
                {
                    searched = namespaces;
                    places.push_back({.where = place::kind::inner_names,
                                      .index = static_cast<std::uint16_t>(namespaces)});
                }
                bool const certain = v->state == variable_state::declared;
                place p{.where = place::kind::reg, .index = v->index, .certain = certain};
                p.name = &v->name;
                if (fn != m_fn)
                {
                    m_found.captured.insert(v->id);
                    p.where = place::kind::capture;
                    p.index = capture_of(*m_fn, *fn, *v);
                }
                else if (is_captured(*v))
                    p.where = place::kind::cell;
                places.push_back(p);
                if (certain)
                    return places;
            }
            if (m_found.own_env.contains(fn->id))
                namespaces++;
        }
        places.push_back({.where = place::kind::global, .certain = true});
        return places;
    }

    /** nothing when it doesn't exist there, except for globals, which are an error */
    operand load(place const &p, symbol const &n, bool quiet = false)
    {
        switch (p.where)
        {
        case place::kind::reg:
            return {p.index, false, p.name};
        case place::kind::cell:
            return emit_result(op::get_cell, p.index);
        case place::kind::capture:
            return emit_result(op::get_capture, p.index);
        case place::kind::inner_names:
            return emit_result(op::find_global, name(n), p.index);
        case place::kind::global:
            if (quiet)
                return emit_result(op::find_global, name(n), no_register);
            return emit_result(op::get_global, name(n), new_global_cache());
        }
        return {};
    }

    /** calls `use` with each place where the variable may be, in the order they're tried.
     *  The value, if `loaded`, is in the first free register. */
    template <typename F>
    void each_place(std::vector<place> const &places, symbol const &n, F const &use)
    {
        jumps done;
        for (auto const &p : places)
        {
            auto const mark = m_fn->top;
            if (p.certain)
            {
                use(p);
                m_fn->top = mark;
                break;
            }
            auto const o = to_temporary(load(p, n));
            jumps found, next;
            jump(found, op::jump_if_some, o.index);
            jump(next);
            land(found);
            emit(op::clear, o.index, 1);
            m_fn->top = mark;
            use(p);
            m_fn->top = mark;
            jump(done);
            land(next);
        }
        land(done);
    }

    operand load_variable(symbol const &n, bool quiet = false)
    {
        auto const places = find(n);
        if (places.size() == 1)
            return load(places[0], n, quiet);

        auto const result = allocate();
        jumps done;
        for (auto const &p : places)
        {
            store(result, load(p, n, quiet));
            m_fn->top = result + 1;
            if (!p.certain)
                jump(done, op::jump_if_some, result);
        }
        land(done);
        return {result, true};
    }

    void assign(place const &p, symbol const &n, operand const &o)
    {
        switch (p.where)
        {
        case place::kind::reg:
            emit(op::move, p.index, o.index);
            break;
        case place::kind::cell:
            emit(op::set_cell, p.index, o.index);
            break;
        case place::kind::capture:
            emit(op::set_capture, p.index, o.index);
            break;
        case place::kind::inner_names:
            emit(op::set_inner, name(n), o.index, p.index);
            break;
        case place::kind::global:
            emit(op::set_global, name(n), o.index, new_global_cache());
            break;
        }
    }

    /** Types written as text are only searched while running, so the variables of the outer
     *  functions have to be captured now */
    void use_names(std::string const &source)
    {
        for (std::size_t i = 0; i < source.size();)
        {
            auto end = i;
            while (end < source.size() &&
                   (std::isalnum(static_cast<unsigned char>(source[end])) || source[end] == '_'))
                end++;
            if (end == i)
                end++;
            else
                find(source.substr(i, end - i));
            i = end;
        }
    }

    /**** functions ****/

    /** compiles something that runs later, with registers of its own */
    template <typename F>
    std::unique_ptr<code> function(code::kind kind, source_pos const &pos, F const &body)
    {
        auto result = std::make_unique<code>();
        result->type = kind;
        function_context context{
            .out = result.get(), .parent = m_fn, .id = m_found.functions++, .pos = &pos};
        auto const wanted = std::exchange(m_wanted, true);
        m_fn = &context;
        m_fn->scopes.emplace_back();
        body();
        finish();
        m_fn = context.parent;
        m_wanted = wanted;
        return result;
    }

    void finish()
    {
        while (!m_fn->scopes.empty())
            forget_scope();
        /** the inner ones have the smallest range */
        auto smaller = [](auto const &a, auto const &b)
        {
            return a.end - a.start < b.end - b.start;
        };
        std::stable_sort(out().handlers.begin(), out().handlers.end(), smaller);
        std::stable_sort(out().loops.begin(), out().loops.end(), smaller);
    }

    void open_own_env()
    {
        if (m_found.own_env.contains(m_fn->id))
            emit(op::own_env, allocate());
    }

    /** a function without parameters */
    std::unique_ptr<code>
    thunk(ast::expr const &e, std::string const &its_name, bool as_text = false)
    {
        return function(code::kind::function,
                        e.pos,
                        [&]
                        {
                            out().name = its_name;
                            std::vector<symbol> names;
                            find_declarations(&e, names);
                            for (auto const &n : names)
                                if (!find_in(m_fn->scopes.back(), n))
                                    new_variable(n);
                            open_own_env();
                            auto const o = as_text ? written_name(e) : value(e);
                            emit(op::ret, 0, o.index, 0, flags(o));
                        });
    }

    std::unique_ptr<code> compile_function(ast::function_expr const &expr, bool is_method)
    {
        auto result = function(
            code::kind::function,
            expr.pos,
            [&]
            {
                out().function = &expr;
                out().name = expr.name;
                for (auto const &p : expr.params)
                    new_variable(p.name);
                if (is_method && expr.uses_super)
                {
                    for (auto const &n : {super_self(), super_type()})
                    {
                        auto &v = new_variable(n);
                        v.state = variable_state::maybe;
                        /** both are always used together */
                        out().super_in_cells = is_captured(v);
                    }
                    out().super = static_cast<std::uint16_t>(expr.params.size());
                }
                reserve(&expr.block->body);
                open_own_env();

                for (std::size_t i = 0; i < expr.params.size(); ++i)
                {
                    auto const &p = expr.params[i];
                    auto const index = static_cast<std::uint16_t>(i);
                    if (p.default_value)
                    {
                        jumps given;
                        jump(given, op::jump_if_some, index);
                        m_fn->conditional++;
                        auto const mark = m_fn->top;
                        store(index, value(*p.default_value));
                        m_fn->top = mark;
                        m_fn->conditional--;
                        land(given);
                    }
                    auto &v = m_fn->scopes.back().variables[i];
                    if (is_captured(v))
                        emit(op::box, index);
                    mark_declared(v);
                }

                auto const result = allocate();
                statements(expr.block->body, result);
                emit(op::ret, 0, result, 0, temporary_b);
            });

        /** the types are only needed by C, and they're searched while running */
        auto add_type = [&](std::size_t index, ast::type_annotation const &type)
        {
            if (type.computed)
                result->types.emplace_back(index, thunk(*type.computed, expr.name, true));
        };
        for (std::size_t i = 0; i < expr.params.size(); ++i)
            add_type(i, expr.params[i].type);
        add_type(expr.params.size(), expr.ret_type);
        return result;
    }

    operand closure(std::unique_ptr<code> child)
    {
        auto const a = allocate();
        out().children.push_back(std::move(child));
        m_fn->last_result = here();
        emit_wide(op::closure, a, out().children.size() - 1);
        return {a, true};
    }

    /**** literals ****/

    void visit(ast::literal_expr<std::string> const &expr) override
    {
        auto const a = allocate();
        auto &constants = out().constants;
        constants.push_back(obj::string(expr.val));
        m_fn->last_result = here();
        emit_wide(op::load_string, a, constants.size() - 1);
        m_result = {a, true};
    }
    void visit(ast::literal_expr<int> const &expr) override
    {
        m_result = constant(obj::integer(expr.val));
    }
    void visit(ast::literal_expr<long> const &expr) override
    {
        m_result = constant(obj::long_integer(expr.val));
    }
    void visit(ast::literal_expr<double> const &expr) override
    {
        m_result = constant(obj::real(expr.val));
    }
    void visit(ast::literal_expr<bool> const &expr) override
    {
        m_result = constant(obj::boolean(expr.val));
    }
    void visit(ast::literal_expr<std::nullptr_t> const &) override
    {
        m_result = null();
    }

    void visit(ast::block_expr const &expr) override
    {
        m_result = closure(function(code::kind::block,
                                    expr.pos,
                                    [&]
                                    {
                                        reserve(&expr.body);
                                        open_own_env();
                                        auto const result = allocate();
                                        statements(expr.body, result);
                                        emit(op::ret, 0, result, 0, temporary_b);
                                    }));
    }

    void visit(ast::function_expr const &expr) override
    {
        m_result = closure(compile_function(expr, false));
        if (!expr.name.empty())
            m_result = define(expr.name, m_result);
    }

    /**** calls ****/

    std::uint16_t arguments(ast::exprs const &args)
    {
        for (auto const &e : args)
            value_in_register(*e);
        return static_cast<std::uint16_t>(args.size());
    }

    void visit(ast::call_expr const &expr) override
    {
        auto const mark = m_fn->top;
        if (auto *member = dynamic_cast<ast::member_access_expr const *>(expr.callee.get()))
        {
            value_in_register(*member->obj);
            auto const count = arguments(expr.args);
            m_fn->top = mark;
            m_fn->pos = &member->pos;
            m_result = emit_result(op::call_member, mark, count);
            out().method_caches.emplace_back();
            if (out().method_caches.size() >= no_register)
                too_big();
            emit(op::ext,
                 name(member->name),
                 static_cast<std::uint16_t>(out().method_caches.size() - 1));
            return;
        }

        /** "name"() calls the function with that name */
        if (auto *s = dynamic_cast<ast::literal_expr<std::string> const *>(expr.callee.get()))
            use_names(s->val);
        value_in_register(*expr.callee);
        auto const count = arguments(expr.args);
        m_fn->top = mark;
        bool const is_super = dynamic_cast<ast::super_expr const *>(expr.callee.get());
        m_result = emit_result(is_super ? op::call_super : op::call, mark, count);
    }

    void visit(ast::super_expr const &expr) override
    {
        auto const mark = m_fn->top;
        auto const self = to_temporary(load_variable(super_self(), true));
        auto const type = to_temporary(load_variable(super_type(), true));
        m_fn->top = mark;
        m_result = emit_result(op::super, self.index, type.index, flags(self, type));
        emit(op::ext, name(expr.name));
    }

    /**** variables ****/

    /** the type, as a text */
    operand annotation(ast::type_annotation const &type)
    {
        if (type.computed)
            return written_name(*type.computed);
        use_names(type.text);
        auto const o = text(type.text);
        return type.text.find('>') == std::string::npos
                   ? o
                   : emit_result(op::annotation, o.index, 0, flags(o));
    }

    void visit(ast::var_decl_expr const &expr) override
    {
        operand o;
        if (expr.val)
            o = value(*expr.val);
        else
        {
            auto const mark = m_fn->top;
            auto const type = annotation(expr.type);
            m_fn->top = mark;
            o = emit_result(op::zero_value, type.index, 0, flags(type));
        }
        m_result = define(expr.name, o);
    }

    void visit(ast::identifier_expr const &expr) override
    {
        m_result = load_variable(expr.name);
    }

    void visit(ast::assignment_expr const &expr) override
    {
        if (auto *id = dynamic_cast<ast::identifier_expr const *>(expr.target.get()))
            return assign_variable(expr, *id);

        auto const *member = dynamic_cast<ast::member_access_expr const *>(expr.target.get());
        auto const *scoped = dynamic_cast<ast::namespace_access_expr const *>(expr.target.get());
        auto const *access = dynamic_cast<ast::index_access_expr const *>(expr.target.get());
        auto const mark = m_fn->top;
        auto const *val = expr.val.get();

        /** the result goes to the first register. Without using it, that isn't needed */
        auto const result = m_wanted ? allocate() : no_register;
        auto const &target = member ? *member->obj : scoped ? *scoped->obj : *access->left;
        auto const o = protect(value(target), access ? access->index.get() : nullptr, val);
        operand index;
        if (access)
            index = protect(value(*access->index), val);
        auto v = value(*val);

        if (expr.op)
        {
            auto const before = m_fn->top;
            operand old;
            if (access)
                old = emit_result(op::get_index, o.index, index.index);
            else
                old = emit_result(
                    member ? op::get_member : op::get_static, o.index, name(member_name(expr)));
            m_fn->top = v.temporary ? v.index : before;
            auto const kind = static_cast<int>(*expr.op);
            v = emit_result(
                static_cast<op>(static_cast<int>(op::add) + kind), old.index, v.index, flags(old, v));
        }
        if (m_wanted)
            emit(op::move, result, v.index);

        auto const own = (o.temporary ? temporary_a : 0);
        if (access)
            emit(op::set_index, o.index, index.index, v.index, own | flags(index, v));
        else
            emit(member ? op::set_member : op::set_static,
                 o.index,
                 v.index,
                 name(member_name(expr)),
                 own | flags(v));
        m_fn->top = mark;
        m_result = m_wanted ? operand{result, true} : null();
    }

    static symbol member_name(ast::assignment_expr const &expr)
    {
        if (auto *member = dynamic_cast<ast::member_access_expr const *>(expr.target.get()))
            return member->name;
        return static_cast<ast::namespace_access_expr const &>(*expr.target).name;
    }

    void assign_variable(ast::assignment_expr const &expr, ast::identifier_expr const &id)
    {
        auto v = value(*expr.val);
        auto const places = find(id.name);
        bool const simple = places.size() == 1;
        if (expr.op)
        {
            auto const mark = m_fn->top;
            /** types aren't variables, so they can't be assigned */
            operand old;
            if (simple && places[0].where == place::kind::global)
                old = emit_result(op::get_global, name(id.name), new_global_cache(), special);
            else
                old = load_variable(id.name);
            m_fn->top = v.temporary ? v.index : mark;
            auto const kind = static_cast<int>(*expr.op);
            v = emit_result(static_cast<op>(static_cast<int>(op::add) + kind),
                            old.index,
                            v.index,
                            flags(old, v));
        }
        if (simple && places[0].where == place::kind::reg)
        {
            store(places[0].index, v);
            m_result = {places[0].index, false, places[0].name};
            return;
        }
        each_place(places,
                   id.name,
                   [&](place const &p)
                   {
                       assign(p, id.name, v);
                   });
        m_result = v;
    }

    /**** members ****/

    void visit(ast::member_access_expr const &expr) override
    {
        auto const mark = m_fn->top;
        auto const o = value(*expr.obj);
        m_fn->top = mark;
        m_result = emit_result(op::get_member, o.index, name(expr.name), flags(o));
    }

    void visit(ast::namespace_access_expr const &expr) override
    {
        auto const mark = m_fn->top;
        auto const o = value(*expr.obj);
        m_fn->top = mark;
        m_result = emit_result(op::get_static, o.index, name(expr.name), flags(o));
    }

    void visit(ast::index_access_expr const &expr) override
    {
        auto const mark = m_fn->top;
        auto const o = protect(value(*expr.left), expr.index.get());
        auto const index = read_only(*expr.index);
        m_fn->top = mark;
        m_result = emit_result(op::get_index, o.index, index.index, flags(o, index));
    }

    void visit(ast::template_expr const &expr) override
    {
        auto const mark = m_fn->top;
        use_names(expr.args);
        auto const args = [&]
        {
            auto &constants = out().constants;
            constants.push_back(obj::string(expr.args));
            emit_wide(op::ext, 0, constants.size() - 1);
        };
        auto const *member = dynamic_cast<ast::member_access_expr const *>(expr.left.get());
        auto const *scoped = dynamic_cast<ast::namespace_access_expr const *>(expr.left.get());
        if (member || scoped)
        {
            /** the templates inside of classes: b.as<int>(), box<int>::make<char>() */
            auto const o = value(*(member ? member->obj : scoped->obj));
            m_fn->top = mark;
            m_result = emit_result(op::template_member,
                                   o.index,
                                   name(member ? member->name : scoped->name),
                                   flags(o) | (member ? special : 0));
            return args();
        }
        auto const o = value(*expr.left);
        m_fn->top = mark;
        m_result = emit_result(op::template_, o.index, 0, flags(o));
        args();
    }

    /**** operators ****/

    void visit(ast::binary_expr const &expr) override
    {
        auto const mark = m_fn->top;
        auto const left = protect(value(*expr.left), expr.right.get());
        auto const right = read_only(*expr.right);
        m_fn->top = mark;
        auto const code = static_cast<op>(static_cast<int>(op::add) + static_cast<int>(expr.kind));
        m_result = emit_result(code, left.index, right.index, flags(left, right));
    }

    void visit(ast::logical_expr const &expr) override
    {
        /** like || in other dynamic languages, the result is one of the values */
        auto const result = allocate();
        store(result, value(*expr.left));
        m_fn->top = result + 1;
        jumps done;
        jump(done, expr.is_and ? op::jump_unless : op::jump_if, result);
        m_fn->conditional++;
        store(result, value(*expr.right));
        m_fn->conditional--;
        land(done);
        m_result = {result, true};
    }

    /** jumps when the condition is `when` */
    void condition(ast::expr const &e, bool when, jumps &target)
    {
        auto const mark = m_fn->top;
        auto const old_pos = std::exchange(m_fn->pos, &e.pos);
        auto *unary = dynamic_cast<ast::unary_expr const *>(&e);
        if (unary && unary->kind == ast::unary_expr::op_kind::logical_not)
            condition(*unary->operand, !when, target);
        else if (auto *logical = dynamic_cast<ast::logical_expr const *>(&e))
        {
            jumps skip;
            /** `a && b` is false when a is false, and `a || b` is true when a is true */
            bool const decides = !logical->is_and;
            condition(*logical->left, decides, decides == when ? target : skip);
            m_fn->conditional++;
            condition(*logical->right, when, target);
            m_fn->conditional--;
            land(skip);
        }
        else if (auto *b = dynamic_cast<ast::binary_expr const *>(&e);
                 b && b->kind >= ast::binary_expr::op_kind::equals)
        {
            auto const left = protect(value(*b->left), b->right.get());
            auto const right = read_only(*b->right);
            auto const first = static_cast<int>(ast::binary_expr::op_kind::equals);
            auto const kind = static_cast<int>(b->kind) - first;
            emit(static_cast<op>(static_cast<int>(op::jump_equals) + kind),
                 when,
                 left.index,
                 right.index,
                 flags(left, right));
            jump(target, op::ext);
        }
        else
        {
            auto const o = value(e);
            jump(target, when ? op::jump_if : op::jump_unless, o.index, o.temporary ? temporary_a : 0);
        }
        m_fn->top = mark;
        m_fn->pos = old_pos;
    }

    void visit(ast::unary_expr const &expr) override
    {
        using kind = ast::unary_expr::op_kind;
        if (expr.kind == kind::address_accessor)
            return reference(*expr.operand);
        auto const mark = m_fn->top;
        auto const o = value(*expr.operand);
        m_fn->top = mark;
        m_result = emit_result(expr.kind == kind::logical_not ? op::logical_not
                               : expr.kind == kind::negate    ? op::negate
                                                              : op::bit_not,
                               o.index,
                               0,
                               flags(o));
    }

    void reference(ast::expr const &target)
    {
        auto const result = allocate();
        if (auto *id = dynamic_cast<ast::identifier_expr const *>(&target))
        {
            auto const places = find(id->name);
            each_place(places,
                       id->name,
                       [&](place const &p)
                       {
                           if (p.where == place::kind::reg)
                               capture_here(id->name); // the next pass will use a cell
                           auto const v = to_temporary(load(p, id->name));
                           switch (p.where)
                           {
                           case place::kind::reg:
                           case place::kind::cell:
                               emit(op::ref_cell, result, p.index, v.index, temporary_c);
                               break;
                           case place::kind::capture:
                               emit(op::ref_capture, result, p.index, v.index, temporary_c);
                               break;
                           default:
                               emit(op::ref_global, result, name(id->name), v.index, temporary_c);
                           }
                       });
        }
        else if (auto *member = dynamic_cast<ast::member_access_expr const *>(&target))
        {
            auto const o = value(*member->obj);
            auto const v = emit_result(op::get_member, o.index, name(member->name));
            emit(op::ref_member, result, o.index, v.index, flags(o, v));
            emit(op::ext, name(member->name));
        }
        else if (auto *access = dynamic_cast<ast::index_access_expr const *>(&target))
        {
            auto const o = protect(value(*access->left), access->index.get());
            auto const index = value(*access->index);
            auto const v = emit_result(op::get_index, o.index, index.index);
            emit(op::ref_index, result, o.index, index.index, flags(o, index));
            emit(op::ext, v.index);
        }
        else
        {
            auto const v = value(target);
            emit(op::ref_value, result, v.index, 0, flags(v));
        }
        m_result = {result, true};
    }

    void capture_here(symbol const &n)
    {
        for (auto scope = m_fn->scopes.rbegin(); scope != m_fn->scopes.rend(); ++scope)
            if (auto *v = scope->by_name ? nullptr : find_in(*scope, n);
                v && v->state != variable_state::pending)
                m_found.captured.insert(v->id);
    }

    /**** control flow ****/

    void visit(ast::return_expr const &expr) override
    {
        auto const o = expr.val ? value(*expr.val) : null();
        emit(out().type == code::kind::block ? op::block_ret : op::ret, 0, o.index, 0, flags(o));
        m_result = null();
    }

    void visit(ast::loop_control_expr const &expr) override
    {
        m_result = null();
        if (m_fn->loops.empty())
            return emit(op::leave, !expr.is_break);
        auto &loop = m_fn->loops.back();
        if (loop.result != no_register)
            emit(op::move, loop.result, null().index);
        if (m_fn->top > loop.first_free)
            emit(op::clear, loop.first_free, m_fn->top - loop.first_free);
        if (m_fn->env != loop.env)
            emit(op::leave_env, loop.env);
        jump(expr.is_break ? loop.breaks : loop.continues);
    }

    /** the block of an if or while */
    void run_block(ast::block_expr const &block, std::uint16_t destination)
    {
        if (block.needs_scope)
            open_scope(&block.body);
        statements(block.body, destination);
        if (block.needs_scope)
            close_scope();
    }

    /** `first` is where the loop goes back to */
    void finish_loop(std::uint32_t first, std::uint32_t next)
    {
        auto const loop = std::move(m_fn->loops.back());
        m_fn->loops.pop_back();
        land(loop.continues, next);
        land(loop.breaks);
        out().loops.push_back(
            {first, here(), here(), next, loop.first_free, loop.result, loop.env});
    }

    void visit(ast::conditional_expr const &expr) override
    {
        bool const wanted = m_wanted;
        auto const result = wanted ? allocate() : no_register;
        m_result = wanted ? operand{result, true} : null();
        auto const answer = m_result;

        if (expr.cond_kind == ast::conditional_expr::kind::cond_while)
        {
            if (wanted)
                store(result, null());
            auto const first = here();
            jumps end;
            condition(*expr.cond, false, end);
            m_fn->loops.push_back({{}, {}, m_fn->top, result, m_fn->env});
            run_block(*expr.then_block, result);
            auto const next = here();
            m_fn->pos = &expr.pos;
            /** testing it again here is faster than jumping to the beginning */
            if (is_small(*expr.cond))
            {
                jumps again;
                condition(*expr.cond, true, again);
                for (auto const i : again)
                    out().body[i].wide = next_body(first);
            }
            else
                jump_to(first);
            finish_loop(first, next);
            land(end);
            m_result = answer;
            return;
        }

        jumps otherwise, done;
        condition(*expr.cond, false, otherwise);
        run_block(*expr.then_block, result);
        if (!expr.else_branch && !wanted)
        {
            land(otherwise);
            m_result = answer;
            return;
        }
        jump(done);
        land(otherwise);
        m_fn->conditional++;
        auto const mark = m_fn->top;
        if (!expr.else_branch)
            store(result, null());
        else if (auto *block = dynamic_cast<ast::block_expr const *>(expr.else_branch.get()))
            run_block(*block, result);
        else if (wanted)
            store(result, value(*expr.else_branch));
        else
            discard(*expr.else_branch);
        m_fn->top = mark;
        m_fn->conditional--;
        land(done);
        m_result = answer;
    }

    /** `i < 10`, which is only one instruction and can be repeated */
    static bool is_small(ast::expr const &e)
    {
        auto *b = dynamic_cast<ast::binary_expr const *>(&e);
        auto simple = [](ast::expr const &side)
        {
            return dynamic_cast<ast::identifier_expr const *>(&side) ||
                   dynamic_cast<ast::literal_expr<int> const *>(&side);
        };
        return b && b->kind >= ast::binary_expr::op_kind::equals && simple(*b->left) &&
               simple(*b->right);
    }
    /** where the body starts, after the condition that is in `first` */
    std::uint32_t next_body(std::uint32_t first)
    {
        auto i = first;
        while (out().body[i].code < op::jump_equals || out().body[i].code > op::jump_less_equal)
            i++;
        return i + 2;
    }

    void visit(ast::for_expr const &expr) override
    {
        auto const result = m_wanted ? allocate() : no_register;
        auto const answer = m_wanted ? operand{result, true} : null();
        if (m_wanted)
            store(result, null());
        bool const two = expr.second.has_value();

        std::uint16_t state = 0;
        bool const range = dynamic_cast<ast::range_expr const *>(expr.iterable.get());
        if (range)
        {
            auto const &r = static_cast<ast::range_expr const &>(*expr.iterable);
            m_fn->pos = &r.pos;
            auto const mark = m_fn->top;
            auto const from = protect(value(*r.from), r.to.get());
            auto const to = value(*r.to);
            m_fn->top = mark;
            state = allocate(3);
            emit(op::range_begin, state, from.index, to.index, flags(from, to));
        }
        else
        {
            auto const mark = m_fn->top;
            auto const o = value(*expr.iterable);
            m_fn->top = mark;
            state = allocate();
            emit(op::iter_begin, state, o.index, two, flags(o));
        }
        m_fn->pos = &expr.pos;

        auto const first = here();
        m_fn->loops.push_back({{}, {}, m_fn->top, result, m_fn->env});
        if (two)
            open_scope(&expr.block->body, {expr.var, *expr.second});
        else
            open_scope(&expr.block->body, {expr.var});
        auto &variables = m_fn->scopes.back().variables;
        jumps end;
        jump(end, range ? op::range_next : op::iter_next, state);
        emit(op::ext, variables[0].index, two ? variables[1].index : no_register);
        for (std::size_t i = 0; i < (two ? 2 : 1); ++i)
        {
            if (is_captured(variables[i]))
                emit(op::box, variables[i].index);
            mark_declared(variables[i]);
        }
        statements(expr.block->body, result);
        close_scope();
        jump_to(first);
        finish_loop(first, first);
        land(end);
        emit(op::clear, state, 1);
        m_result = answer;
    }

    void visit(ast::try_expr const &expr) override
    {
        auto const result = m_wanted ? allocate() : no_register;
        auto const answer = m_wanted ? operand{result, true} : null();
        auto const error = m_fn->top;

        auto const start = here();
        open_scope(&expr.block->body);
        statements(expr.block->body, result);
        auto const end = here();
        close_scope();
        jumps done;
        jump(done);
        m_fn->last_result = SIZE_MAX;
        if (end > start)
            out().handlers.push_back({start, end, here(), error, m_fn->env});

        if (expr.var)
            open_scope(&expr.handler->body, {*expr.var});
        else
        {
            emit(op::clear, error, 1);
            open_scope(&expr.handler->body);
        }
        out().registers = std::max<std::uint16_t>(out().registers, error + 1);
        if (expr.var)
        {
            auto &v = m_fn->scopes.back().variables[0];
            if (is_captured(v))
                emit(op::box, v.index);
            mark_declared(v);
        }
        statements(expr.handler->body, result);
        close_scope();
        land(done);
        m_result = answer;
    }

    void visit(ast::throw_expr const &expr) override
    {
        auto const o = value(*expr.val);
        emit(op::throw_, 0, o.index, 0, flags(o));
        m_result = null();
    }

    /**** collections ****/

    void visit(ast::range_expr const &expr) override
    {
        auto const mark = m_fn->top;
        auto const from = protect(value(*expr.from), expr.to.get());
        auto const to = value(*expr.to);
        m_fn->top = mark;
        m_result = emit_result(op::range, from.index, to.index, flags(from, to));
    }

    /** `each` puts a value in the first free register */
    template <typename T, typename F>
    void array_of(std::vector<T> const &values, F const &each)
    {
        auto const mark = m_fn->top;
        if (values.size() <= many_values)
        {
            for (auto const &v : values)
                each(v);
            m_fn->top = mark;
            m_result = emit_result(op::array, mark, static_cast<std::uint16_t>(values.size()));
            return;
        }
        auto const result = emit_result(op::array, mark, 0);
        for (auto const &v : values)
        {
            each(v);
            m_fn->top = mark + 1;
            emit(op::array_push, mark, m_fn->top, 0, temporary_b);
        }
        m_result = result;
    }

    void visit(ast::array_expr const &expr) override
    {
        array_of(expr.values,
                 [&](auto const &e)
                 {
                     value_in_register(*e);
                 });
    }

    void visit(ast::map_expr const &expr) override
    {
        auto const result = emit_result(op::map);
        for (auto const &[k, v] : expr.entries)
        {
            auto const key = protect(value(*k), v.get());
            auto const val = value(*v);
            emit(op::map_set, result.index, key.index, val.index, flags(key, val));
            m_fn->top = result.index + 1;
        }
        m_result = result;
    }

    /**** structs and namespaces ****/

    void visit(ast::struct_expr const &expr) override
    {
        auto const type = allocate();
        auto const its_name = expr.computed_name ? written_name(*expr.computed_name) : text(expr.name);
        operand base{no_register};
        if (expr.base)
            base = value(*expr.base);
        emit(op::struct_begin, type, its_name.index, base.index, flags(its_name, base));
        out().structs.push_back(&expr);
        emit_wide(op::ext, 0, out().structs.size() - 1);
        m_fn->top = type + 1;

        for (auto const &e : expr.block->body)
        {
            m_fn->pos = &e->pos;
            if (auto *fn = dynamic_cast<ast::function_expr const *>(e.get()))
            {
                auto const o = closure(compile_function(*fn, true));
                emit(op::struct_method, type, o.index, 0, temporary_b);
            }
            else
                struct_variable(expr, static_cast<ast::var_decl_expr const &>(*e), type);
            m_fn->top = type + 1;
        }
        m_fn->pos = &expr.pos;
        emit(op::struct_end, type);
        m_result = {type, true};

        /** `struct array ... end` only adds methods to the built-in type */
        auto const &builtin = obj::types().by_name;
        if (expr.computed_name)
        {
            m_found.own_env.insert(m_fn->id);
            emit(op::define_named, 0, type);
        }
        else if (!builtin.contains(expr.name) || expr.base || expr.is_extern)
            m_result = define(expr.name, m_result);
    }

    static bool is_constant_name(std::string const &s)
    {
        bool letters = false;
        for (char const c : s)
        {
            if (std::islower(static_cast<unsigned char>(c)))
                return false;
            letters |= std::isupper(static_cast<unsigned char>(c)) != 0;
        }
        return letters;
    }

    void struct_variable(ast::struct_expr const &expr, ast::var_decl_expr const &var, std::uint16_t type)
    {
        auto const field = var.computed_name ? written_name(*var.computed_name) : text(var.name.str());
        if (!expr.is_extern && is_constant_name(var.name.str()))
        {
            auto const o = var.val ? value(*var.val) : null();
            emit(op::struct_static, type, field.index, o.index, flags(field, o));
            return;
        }
        operand its_type{no_register};
        if (var.type)
            its_type = annotation(var.type);
        emit(op::struct_field, type, field.index, its_type.index, flags(field, its_type));
        if (!var.val)
            return;
        m_fn->top = type + 1;
        bool const is_literal = dynamic_cast<ast::literal_expr<int> const *>(var.val.get()) ||
                                dynamic_cast<ast::literal_expr<long> const *>(var.val.get()) ||
                                dynamic_cast<ast::literal_expr<double> const *>(var.val.get()) ||
                                dynamic_cast<ast::literal_expr<bool> const *>(var.val.get()) ||
                                dynamic_cast<ast::literal_expr<std::nullptr_t> const *>(var.val.get());
        auto const o = is_literal ? value(*var.val) : closure(thunk(*var.val, expr.name));
        emit(op::struct_default, type, o.index, 0, flags(o) | (is_literal ? 0 : special));
    }

    void visit(ast::namespace_expr const &expr) override
    {
        /** opening it again adds more things */
        auto const module = allocate();
        auto &scope = m_fn->scopes.back();
        if (scope.by_name)
            emit(op::make_namespace, module, no_register, name(expr.name), special);
        else
        {
            auto *v = find_in(scope, expr.name);
            operand old{no_register};
            if (v && v->state != variable_state::pending)
                old = is_captured(*v) ? emit_result(op::get_cell, v->index) : operand{v->index};
            emit(op::make_namespace, module, old.index, name(expr.name), flags(old));
            define(expr.name, {module});
        }
        m_fn->top = module + 1;
        auto const old_env = std::exchange(m_fn->env, module);
        emit(op::enter_env, module);
        m_fn->scopes.push_back({.by_name = true, .conditional = m_fn->conditional});
        statements(expr.block->body, no_register);
        m_fn->scopes.pop_back();
        m_fn->env = old_env;
        emit(op::leave_env, old_env);
        m_result = {module, true};
    }

    /**** directives ****/

    /** names can be written without quotes, uchar, or computed by a block */
    operand written_name(ast::expr const &e, bool allow_array = false)
    {
        if (auto *s = dynamic_cast<ast::literal_expr<std::string> const *>(&e))
            return text(s->val);
        auto const mark = m_fn->top;
        operand o;
        if (auto *id = dynamic_cast<ast::identifier_expr const *>(&e))
        {
            o = load_variable(id->name, true);
            m_fn->top = mark;
            return emit_result(op::name_or_text,
                               o.index,
                               name(id->name),
                               flags(o) | (allow_array ? special : 0));
        }
        if (auto *block = dynamic_cast<ast::block_expr const *>(&e))
        {
            auto const result = allocate();
            open_scope(&block->body);
            statements(block->body, result);
            close_scope();
            o = {result, true};
        }
        else
            o = value(e);
        m_fn->top = mark;
        return emit_result(op::to_text, o.index, 0, flags(o));
    }

    void visit(ast::directive_expr const &expr) override
    {
        auto const mark = m_fn->top;
        bool const is_extern = expr.name == "extern";
        std::size_t position = 0;
        for (auto const &a : expr.args)
        {
            auto const index = a.label.empty() ? position++ : SIZE_MAX;
            auto const start = m_fn->top;
            auto const *list = dynamic_cast<ast::array_expr const *>(a.value.get());
            if (expr.name == "cinclude" && (a.label == "flags" || index == 2))
                value_in_register(*a.value);
            else if (is_extern && list)
            {
                array_of(list->values,
                         [&](auto const &e)
                         {
                             to_temporary(written_name(*e));
                         });
                m_fn->top = start + 1;
            }
            else
                to_temporary(written_name(*a.value, is_extern && (a.label == "params" || (a.label.empty() && index > 2))));
        }
        m_fn->top = mark;
        m_result =
            emit_result(op::directive, mark, static_cast<std::uint16_t>(expr.args.size()));
        out().directives.push_back(&expr);
        emit_wide(op::ext, 0, out().directives.size() - 1);
        if (!is_extern)
            return;
        if (auto *its_name = extern_name(expr))
            m_result = define(*its_name, m_result);
        else
        {
            m_found.own_env.insert(m_fn->id);
            emit(op::define_named, 0, m_result.index);
        }
    }
};

} // namespace

std::unique_ptr<code> compile(ast::program const &program)
{
    analysis found;
    compiler{found}.compile_program(program);
    return compiler{found}.compile_program(program);
}

std::string disassemble(code const &c)
{
    static constexpr char const *names[]{
#define KPP_OPCODE(name) #name,
        KPP_OPCODES(KPP_OPCODE)
#undef KPP_OPCODE
    };
    std::string out = std::format("{} ({} registers)\n",
                                  c.type == code::kind::program ? "program"
                                  : c.type == code::kind::block ? "block"
                                  : c.name.empty()              ? "work"
                                                                : "work " + c.name,
                                  c.registers);
    auto operand = [&](std::uint16_t i)
    {
        if (i == no_register)
            return std::string{"-"};
        if (i & constant_bit && (i & ~constant_bit) < static_cast<int>(c.constants.size()))
            return c.constants[i & ~constant_bit]->repr();
        return std::to_string(i);
    };
    for (std::size_t i = 0; i < c.body.size(); ++i)
    {
        auto const &in = c.body[i];
        bool const wide = in.code == op::load_const || in.code == op::load_string ||
                          in.code == op::closure || in.code == op::jump || in.code == op::jump_if ||
                          in.code == op::jump_unless || in.code == op::jump_if_some ||
                          in.code == op::range_next || in.code == op::iter_next;
        out += std::format("{:5} {:5}  {:16}", i, c.positions[i]->line, names[static_cast<int>(in.code)]);
        if (wide)
            out += std::format("{} -> {}\n", operand(in.a), in.wide);
        else
            out += std::format("{} {} {}\n", operand(in.a), operand(in.b), operand(in.c));
    }
    for (auto const &child : c.children)
        out += "\n" + disassemble(*child);
    return out;
}

} // namespace kpp::bytecode
