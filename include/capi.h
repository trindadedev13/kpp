#pragma once

#include <cstddef>
#include <cstdint>
#include <stdbool.h>

#ifdef _WIN32
#    ifdef KPP_STATIC
#        define KPP_EXPORT
#        define KPP_IMPORT
#    else
#        define KPP_EXPORT __declspec(dllexport)
#        define KPP_IMPORT __declspec(dllimport)
#    endif
#else
#    define KPP_EXPORT __attribute__((visibility("default")))
#    define KPP_IMPORT __attribute__((visibility("default")))
#endif

#define KPP_API KPP_EXPORT extern "C"
#define KPP_INLINE inline

#ifndef _Nonnull
#    define _Nonnull
#endif

#ifndef _Nullable
#    define _Nullable
#endif

/**
 * Kilate++ C API
 *
 * Here we have some notes about this.
 * 1: As the design of the language, it was not intended to this
 *    so it means that there's some limitations, like error handling:
      for now, the errors literally just panics, so finishes the interpreter
      and with that, we can't just check if an action did runned or not, if it did not
      it'll crash the program, not that hard to change it actually, so if you want, pls contribute
 *
 * 2: As Kilate is written in C++, here you may have a lot of opaque types
 *    like to operate with Tokens and some shit like that, idk if
 *    i'll make Expr's bridge between C++ and C(at the moment i'm writting this i dont even have
 Token bridge)
 *    cause that's too much code for Expr's, see ast.hpp.
 */

typedef struct Kilate Kilate;

typedef uintptr_t KHandle;
typedef KHandle KToken;
typedef KHandle KTokenVector;

enum KTokenKind
{
    KTOKEN_KIND_EOF,
    KTOKEN_KIND_KEYWORD,
    KTOKEN_KIND_IDENTIFIER,
    KTOKEN_KIND_DIRECTIVE,
    KTOKEN_KIND_EQUALS,
    KTOKEN_KIND_OPEN_PAREN,
    KTOKEN_KIND_CLOSE_PAREN,
    KTOKEN_KIND_STAR,
    KTOKEN_KIND_ARROW,
    KTOKEN_KIND_COMMA,
    KTOKEN_KIND_COLON,
    KTOKEN_KIND_OPEN_BRACE,
    KTOKEN_KIND_CLOSE_BRACE,
    KTOKEN_KIND_DOT,
    KTOKEN_KIND_PLUS,
    KTOKEN_KIND_MINUS,
    KTOKEN_KIND_SLASH,
    KTOKEN_KIND_BACK_SLASH,
    KTOKEN_KIND_LESS_THAN,
    KTOKEN_KIND_GREATER_THAN,
    KTOKEN_KIND_EQUALS_EQUALS,
    KTOKEN_KIND_BANG_EQUALS,
    KTOKEN_KIND_LESS_EQUAL,
    KTOKEN_KIND_GREATER_EQUAL,
    KTOKEN_KIND_BANG,
    KTOKEN_KIND_PERCENT,
    KTOKEN_KIND_STRING_LIT,
    KTOKEN_KIND_NUMBER_LIT,
    KTOKEN_KIND_BOOL_LIT,
};

/**
 * Allocates and initializes the Kilate state.
 * This function doesn't run anything, only initializes the state.
 *
 * @filename: The filename used for error reportings
 * @sourceCode: kilate code to be runned
 */
KPP_API KPP_INLINE Kilate *kppInit(const char *_Nonnull filename, const char *_Nonnull sourceCode);

/**
 * Allocates and initializes the Kilate state.
 * But also read's the file, so you don't need to provide the sourceCode.
 * This function doesn't run anything, only initializes the state.
 *
 * @filename: The file to be used
 */
KPP_API Kilate *kppInitWithFilename(const char *_Nonnull filename);

/**
 * Lex the code
 * Does the lexical phase of kilate.
 * You can get the tokens handle with @kppGetTokens()
 */
KPP_API void kppLex(Kilate *);

/**
 * Get tokens
 * Returns a handle of the tokens vector.
 */
KTokenVector kppGetTokens(Kilate *);

/**
 * Get token at an index of tokens handle
 */
KToken kppGetToken(KTokenVector tokens, size_t idx);

/**
 * Get token's value
 */
const char *kppGetTokenValue(KToken token);

/**
 * Get token's kind
 */
KTokenKind kppGetTokenKind(KToken token);
