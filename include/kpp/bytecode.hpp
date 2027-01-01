/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
/*
 * What the virtual machine runs. compiler.cpp creates it from the AST, and vm.cpp runs it.
 *
 * Each function has its own registers. The first ones are the parameters, then the variables, and
 * the temporary values come after. Variables used by an inner function live in a `cell`, so both
 * functions see the same one. The variables of a file or namespace are found by name, because they
 * can be added from anywhere.
 */
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "kpp/ast.hpp"
#include "kpp/object.hpp"

namespace kpp::bytecode
{

/** R is a register, K is a register or a constant, N is a name */
#define KPP_OPCODES(X)                                                                             \
    X(ext)              /* more operands for the previous one */                                   \
    X(move)             /* Ra = Kb */                                                              \
    X(load_const)       /* Ra = constants[wide] */                                                 \
    X(load_string)      /* Ra = a copy of constants[wide] */                                       \
    X(clear)            /* frees b registers, starting from Ra */                                  \
    X(get_cell)         /* Ra = the cell in Rb, or nothing */                                      \
    X(set_cell)         /* the cell in Ra = Kb, creating it */                                     \
    X(box)              /* Ra becomes a cell with its value */                                     \
    X(get_capture)      /* Ra = captures[b], or nothing */                                         \
    X(set_capture)      /* captures[a] = Kb */                                                     \
    X(get_global)       /* Ra = Nb, a variable or type. c: cache */                                \
    X(find_global)      /* Ra = Nb, or nothing. Only in the c inner scopes */                      \
    X(set_global)       /* Na = Kb. c: cache */                                                    \
    X(set_inner)        /* Na = Kb, in the c inner scopes */                                       \
    X(define_global)    /* let Na = Kb */                                                          \
    X(define_named)     /* defines the type or function Rb with its own name */                    \
    X(jump)             /* to wide */                                                              \
    X(jump_if)          /* when Ra is true */                                                      \
    X(jump_unless)      /* when Ra is false */                                                     \
    X(jump_if_some)     /* when Ra has a value */                                                  \
    X(jump_equals)      /* when (Kb == Kc) is a, to ext.wide */                                    \
    X(jump_not_equals)                                                                             \
    X(jump_greater)                                                                                \
    X(jump_less)                                                                                   \
    X(jump_greater_equal)                                                                          \
    X(jump_less_equal)                                                                             \
    X(add) /* Ra = Kb + Kc, in the same order as binary_expr::op_kind */                           \
    X(sub)                                                                                         \
    X(mul)                                                                                         \
    X(div)                                                                                         \
    X(mod)                                                                                         \
    X(bit_and)                                                                                     \
    X(bit_or)                                                                                      \
    X(bit_xor)                                                                                     \
    X(shift_left)                                                                                  \
    X(shift_right)                                                                                 \
    X(equals)                                                                                      \
    X(not_equals)                                                                                  \
    X(greater)                                                                                     \
    X(less)                                                                                        \
    X(greater_equal)                                                                               \
    X(less_equal)                                                                                  \
    X(logical_not)      /* Ra = !Kb */                                                             \
    X(negate)                                                                                      \
    X(bit_not)                                                                                     \
    X(to_text)          /* Ra = string(Kb) */                                                      \
    X(array)            /* Ra = [Rb, ...], c values */                                             \
    X(array_push)       /* Ra.push(Kb) */                                                          \
    X(map)              /* Ra = [:] */                                                             \
    X(map_set)          /* Ra[Kb] = Kc */                                                          \
    X(range)            /* Ra = Kb..Kc */                                                          \
    X(get_member)       /* Ra = Kb.Nc */                                                           \
    X(set_member)       /* Ra.Nc = Kb */                                                           \
    X(get_static)       /* Ra = Kb::Nc */                                                          \
    X(set_static)       /* Ra::Nc = Kb */                                                          \
    X(get_index)        /* Ra = Kb[Kc] */                                                          \
    X(set_index)        /* Ra[Kb] = Kc */                                                          \
    X(call)             /* Ra = Rb(Rb+1, ...), c arguments */                                      \
    X(call_super)       /* the same, without virtual calls in C++ */                               \
    X(call_member)      /* Ra = Rb.N(Rb+1, ...), c arguments. ext: a name, b cache */              \
    X(super)            /* Ra = super.N. b: instance, c: type, ext: name */                        \
    X(ret)              /* returns Kb */                                                           \
    X(block_ret)        /* a `return` inside of a block: returns from who called it */             \
    X(leave)            /* break (a = 0) or continue outside of a loop */                          \
    X(throw_)           /* throws Kb */                                                            \
    X(closure)          /* Ra = children[wide] */                                                  \
    X(enter_env)        /* names now belong to the module in Ra */                                 \
    X(leave_env)        /* back to the module in Ra, or to the function's scope */                 \
    X(own_env)          /* this call has its own names. Ra keeps them alive */                     \
    X(make_namespace)   /* Ra = Kb if it's a namespace, or a new Nc. flag: defines it */           \
    X(range_begin)      /* Ra, Ra+1, Ra+2 = the state of a loop from Kb to Kc */                   \
    X(range_next)       /* ext: the variables. Jumps to wide in the end */                         \
    X(iter_begin)       /* Ra = an iterator of Kb. c: has two variables */                         \
    X(iter_next)        /* same as range_next */                                                   \
    X(template_)        /* Ra = Kb<text>. ext: constant with the text */                           \
    X(template_member)  /* Ra = Kb.Nc<text>, or Kb::Nc<text> */                                    \
    X(annotation)       /* Ra = the type written in Kb */                                          \
    X(zero_value)       /* Ra = the initial value of the type Kb */                                \
    X(name_or_text)     /* Ra = Kb if it's a string, otherwise the name Nc */                      \
    X(directive)        /* Ra = @directive(Rb, ...), c arguments. ext.wide: which one */           \
    X(struct_begin)     /* Ra = struct Kb : Kc. ext.wide: which one */                             \
    X(struct_method)    /* adds the function Rb to Ra */                                           \
    X(struct_static)    /* adds Kb = Kc to Ra */                                                   \
    X(struct_field)     /* adds the field Kb to Ra, with the type Kc */                            \
    X(struct_default)   /* value of the last field, Kb. flag: a function that returns it */        \
    X(struct_end)       /* Ra = the finished type */                                               \
    X(ref_cell)         /* Ra = &variable in the cell Rb, with the value Kc */                     \
    X(ref_capture)      /* the same, in captures[b] */                                             \
    X(ref_global)       /* Ra = &Nb, with the value Kc */                                          \
    X(ref_member)       /* Ra = &Kb.N, with the value Kc. ext: name */                             \
    X(ref_index)        /* Ra = &Kb[Kc]. ext: a value */                                           \
    X(ref_value)        /* Ra = &Kb, only structs of C have an address */

enum class op : std::uint8_t
{
#define KPP_OPCODE(name) name,
    KPP_OPCODES(KPP_OPCODE)
#undef KPP_OPCODE
};

constexpr std::uint16_t no_register = 0xffff;
/** operands with this bit are constants */
constexpr std::uint16_t constant_bit = 0x8000;

/** operands that are temporary, so they're freed after being used */
enum : std::uint8_t
{
    temporary_a = 1,
    temporary_b = 2,
    temporary_c = 4,
    /** depends on the instruction */
    special = 8,
};

struct instruction
{
    op code;
    std::uint8_t flags = 0;
    std::uint16_t a = 0;
    union
    {
        struct
        {
            std::uint16_t b, c;
        };
        std::uint32_t wide;
    };
};
static_assert(sizeof(instruction) == 8);

/** a variable of an outer function */
struct capture
{
    symbol name;
    /** in a register of the function that creates this one, or in its own captures */
    bool from_register;
    std::uint16_t index;
};

/** try: when something between `start` and `end` throws, goes to `target` */
struct handler
{
    std::uint32_t start, end, target;
    /** this one receives the error, and the next ones are freed */
    std::uint16_t error;
    /** the namespace that was open, or no_register */
    std::uint16_t env;
};

/** only used when a block called inside of the loop has a `break` */
struct loop
{
    std::uint32_t start, end;
    std::uint32_t break_target, continue_target;
    std::uint16_t first_free;
    std::uint16_t result;
    std::uint16_t env;
};

/** where a variable is, to find it by name while running */
struct local
{
    symbol name;
    std::uint16_t index;
    std::uint32_t start, end;
};

/** Remembers where a name was found. It's valid until any scope or type changes */
struct global_cache
{
    scope *env = nullptr;
    std::uint64_t version = 0;
    object_ref *value = nullptr;
};
struct method_cache
{
    obj::type_object *type = nullptr;
    std::uint64_t version = 0;
    obj::function_object *function = nullptr;
};

} // namespace kpp::bytecode

namespace kpp::jit
{
/** what the JIT knows about some code, see src/jit */
struct unit;
struct delete_unit
{
    void operator()(unit *u) const;
};
} // namespace kpp::jit

namespace kpp::bytecode
{

struct code
{
    enum class kind
    {
        program,
        function,
        block,
    };
    kind type = kind::program;
    /** null when it isn't a function written by the user */
    ast::function_expr const *function = nullptr;
    std::string name;

    std::vector<instruction> body;
    /** one for each instruction */
    std::vector<source_pos const *> positions;
    std::vector<object_ref> constants;
    std::vector<symbol> names;
    std::vector<std::unique_ptr<code>> children;
    std::vector<capture> captures;
    /** the inner ones come first */
    std::vector<handler> handlers;
    std::vector<loop> loops;
    std::vector<local> locals;
    std::vector<ast::struct_expr const *> structs;
    std::vector<ast::directive_expr const *> directives;
    /** types computed by a block. The index is the parameter, and the last one is the return */
    std::vector<std::pair<std::size_t, std::unique_ptr<code>>> types;

    mutable std::vector<global_cache> global_caches;
    mutable std::vector<method_cache> method_caches;

    /** ---- machine code ---- */

    mutable std::unique_ptr<jit::unit, jit::delete_unit> unit;
    /** how many times it ran, and when it's worth compiling */
    mutable std::uint32_t calls = 0, calls_limit = 100;
    mutable std::uint32_t loop_count = 0, loop_limit = 200;
    /** where the function starts, null without machine code */
    mutable void *native = nullptr;
    /** the same, for who is also machine code. It works with exactly this number of arguments, and
     *  the other one includes the instance */
    mutable void *native_call = nullptr;
    mutable std::int32_t call_params = -1, method_params = -1;

    std::uint16_t registers = 0;
    /** `super` needs the instance and the type. They're in this register and in the next one */
    std::uint16_t super = no_register;
    bool super_in_cells = false;
};

/** a variable shared between functions */
struct cell : object
{
    static constexpr auto object_kind_value = object_kind::cell;
    explicit cell(object_ref v)
        : object{object_kind_value, obj::types().object},
          value{std::move(v)}
    {
    }
    object_ref value;
};

std::unique_ptr<code> compile(ast::program const &program);

/** shows the instructions, for `kpp bytecode` */
std::string disassemble(code const &c);

} // namespace kpp::bytecode
