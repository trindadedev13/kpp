/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
/*
 * The FFI of the language: calls any C function and creates C function pointers, following the
 * calling convention of the platform. It doesn't depend on any library, and never generates code
 * at runtime, so it works even where executable memory is forbidden (iOS, hardened Android...).
 *
 * Supported: x86-64 System V (Linux, macOS, BSD) and AArch64 (Linux, Android, macOS, iOS).
 */
#pragma once

#include <functional>
#include <memory>
#include <vector>

#include "kpp/ffi/ctype.hpp"

#if (defined(__x86_64__) && !defined(_WIN32) && !defined(__ILP32__))
#    define KPP_ABI_X86_64 1
#elif (defined(__aarch64__) && !defined(_WIN32) && !defined(__ILP32__))
#    define KPP_ABI_AARCH64 1
#endif

namespace kpp::ffi
{

/** Calls `fn`.
 *  `args` are the types of all the arguments, including the variadic ones.
 *  `fixed` is how many of them aren't variadic.
 *  `values[i]` points to a value of type args[i]; `ret` must have room for the returned value.
 *  C++ exceptions thrown by `fn` go through it normally. */
void call(void *fn,
          ctype const &ret_type,
          std::vector<ctype const *> const &args,
          std::size_t fixed,
          bool variadic,
          void *const *values,
          void *ret);

/** true if the caller gives the address where the value is written. Objective-C needs it, because
 *  Intel macs have another objc_msgSend for these methods */
bool returned_by_address(ctype const &type);

/** A C function pointer that runs a std::function */
struct closure
{
    /** `args[i]` points to the i-th argument; the result must be written in `ret`
     *  (it's zeroed before). It must not throw. */
    using handler = std::function<void(void *const *args, void *ret)>;

    closure(std::shared_ptr<signature> sig, handler fn);
    ~closure();
    closure(closure const &) = delete;
    closure &operator=(closure const &) = delete;

    void *code() const
    {
        return m_code;
    }

private:
    void *m_code;
    std::size_t m_slot;
};

} // namespace kpp::ffi
