/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
/*
 * C API: run Kilate++ inside of a C program, and use the objects of the language from C.
 *
 * References: every function that returns a kpp_object * gives a new reference, to be released with
 * kpp_release. Arguments are only borrowed. Nothing is ever NULL, except after an error.
 *
 * Errors: functions that can fail return NULL (or 0), and kpp_error() has the message.
 *
 * All the functions can be called from any thread.
 */
#pragma once

#include <stddef.h>

#if defined(__GNUC__)
#    define KPP_API __attribute__((visibility("default")))
#else
#    define KPP_API
#endif

#ifdef __cplusplus
extern "C"
{
#endif

#define KPP_VERSION "0.2.0"

typedef struct kpp_state kpp_state;
typedef struct kpp_object kpp_object;

typedef enum kpp_kind
{
    KPP_NULL,
    KPP_BOOL,
    KPP_INT, /* int and long */
    KPP_DOUBLE,
    KPP_STRING,
    KPP_ARRAY,
    KPP_MAP,
    KPP_FUNCTION, /* anything that exists to be called */
    KPP_TYPE,
    KPP_STRUCT,
    KPP_POINTER,
    KPP_OTHER
} kpp_kind;

/* ---- the interpreter ---- */

KPP_API kpp_state *kpp_new(void);
KPP_API void kpp_free(kpp_state *k);
/* the one that is running, inside of a C function called by the language; NULL outside */
KPP_API kpp_state *kpp_current(void);
/* folders where modules and libraries are searched */
KPP_API void kpp_add_path(kpp_state *k, const char *path);

/* the value of the last expression; variables are kept between calls */
KPP_API kpp_object *kpp_eval(kpp_state *k, const char *source);
KPP_API kpp_object *kpp_eval_file(kpp_state *k, const char *path);

/* the last error of this thread, valid until the next one; NULL if nothing failed */
KPP_API const char *kpp_error(void);
/* the same, with the lines where it happened */
KPP_API const char *kpp_error_trace(void);
/* the object that was thrown, or NULL when the error came from the runtime */
KPP_API kpp_object *kpp_error_value(void);
KPP_API void kpp_clear_error(void);

/* ---- references ---- */

KPP_API kpp_object *kpp_retain(kpp_object *o); /* returns o; NULL is allowed */
KPP_API void kpp_release(kpp_object *o);       /* NULL is allowed */

/* ---- C to Kilate++ ---- */

KPP_API kpp_object *kpp_null(void);
KPP_API kpp_object *kpp_bool(int v);
KPP_API kpp_object *kpp_int(long long v);
KPP_API kpp_object *kpp_double(double v);
KPP_API kpp_object *kpp_string(const char *s);
KPP_API kpp_object *kpp_string_len(const char *s, size_t len);
KPP_API kpp_object *kpp_array(void);
KPP_API kpp_object *kpp_map(void);
/* type is the C type, "int" or "struct stat"; the memory isn't copied */
KPP_API kpp_object *kpp_pointer(kpp_state *k, void *address, const char *type);

/* `self` is NULL when it isn't called as a method. Return a new reference (NULL is null), or
 * the result of kpp_throw */
typedef kpp_object *(*kpp_native_fn)(
    kpp_state *k, kpp_object *self, int argc, kpp_object **argv, void *data);
KPP_API kpp_object *kpp_function(const char *name, kpp_native_fn fn, void *data);
KPP_API kpp_object *kpp_throw(kpp_state *k, const char *message);

/* ---- Kilate++ to C ---- */

KPP_API kpp_kind kpp_kind_of(const kpp_object *o);
KPP_API int kpp_is_null(const kpp_object *o);
KPP_API int kpp_to_bool(const kpp_object *o);
/* 0 when it isn't a number */
KPP_API long long kpp_to_int(const kpp_object *o);
KPP_API double kpp_to_double(const kpp_object *o);
/* the bytes of a string, valid while it isn't changed; NULL if it isn't a string */
KPP_API const char *kpp_to_string(const kpp_object *o, size_t *len);
/* any object as text, the same that println shows. It's a new string object */
KPP_API kpp_object *kpp_describe(kpp_state *k, kpp_object *o);
/* the memory of a struct with typed fields, or the address of a pointer: cast it to the C struct.
 * NULL for everything else */
KPP_API void *kpp_data(const kpp_object *o);

/* ---- objects ---- */

KPP_API kpp_object *kpp_get_global(kpp_state *k, const char *name);
KPP_API void kpp_set_global(kpp_state *k, const char *name, kpp_object *value);

KPP_API kpp_object *kpp_call(kpp_state *k, kpp_object *fn, int argc, kpp_object **argv);
KPP_API kpp_object *kpp_call_method(
    kpp_state *k, kpp_object *o, const char *name, int argc, kpp_object **argv);
/* Type::new(args) */
KPP_API kpp_object *kpp_instantiate(kpp_state *k, kpp_object *type, int argc, kpp_object **argv);
KPP_API int kpp_is_a(kpp_object *o, kpp_object *type);

KPP_API kpp_object *kpp_get(kpp_state *k, kpp_object *o, const char *field);
KPP_API int kpp_set(kpp_state *k, kpp_object *o, const char *field, kpp_object *value);
/* o[index] */
KPP_API kpp_object *kpp_get_index(kpp_state *k, kpp_object *o, kpp_object *index);
KPP_API int kpp_set_index(kpp_state *k, kpp_object *o, kpp_object *index, kpp_object *value);

/* strings, arrays and maps; 0 for everything else */
KPP_API size_t kpp_len(const kpp_object *o);
KPP_API int kpp_push(kpp_object *array, kpp_object *value);

#ifdef __cplusplus
}
#endif
