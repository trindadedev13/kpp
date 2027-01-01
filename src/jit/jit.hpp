/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
/*
 * Turns the bytecode of functions and loops that run many times into machine code.
 *
 * It uses the same registers and frames of the virtual machine, and it's created for the types that
 * were there in that moment. When something is different, or isn't supported, it goes back to the
 * virtual machine in that exact instruction. So it never fails, and doesn't change what a program
 * does.
 *
 * KPP_JIT=0 in the environment turns it off, and KPP_JIT=1 compiles everything in the first time.
 */
#pragma once

#include <cstdint>

#include "kpp/bytecode.hpp"

namespace kpp::jit
{

/** why machine code has stopped */
enum class status : int
{
    /** a function called by C++ has ended, the value is in interpreter::state */
    returned,
    /** the virtual machine has to run one instruction. Then it continues in frame::resume */
    step,
    /** from here it's with the virtual machine */
    leave,
    /** the same, because an operator received other types. `learn` has to be called */
    unexpected,
    /** it couldn't start, with these types. `forget` has to be called */
    other_types,
};

/** "x86-64", "ARM64", or null when it can't be used in this computer */
char const *name();

/** has to be called with a new program, before running it */
void prepare(bytecode::code const &c);

/** the machine code of something that is running often, or null. It may be compiled now */
void *find_function(bytecode::code const &c, object_ref const *registers);
void *find_loop(bytecode::code const &c, std::uint32_t start, object_ref const *registers);

/** `state` is an interpreter::state */
status run(void *native, void *state, object_ref *registers);

/** remembers the types of this instruction for the next time that it's compiled */
void learn(bytecode::code const &c, bytecode::instruction const *at, object_ref const *registers);
void forget(bytecode::code const &c, bytecode::instruction const *at);

} // namespace kpp::jit
