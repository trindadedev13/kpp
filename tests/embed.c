/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
/* The C API, from a program in pure C */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "kpp.h"

struct point
{
    double x, y;
};

static kpp_object *add(kpp_state *k, kpp_object *self, int argc, kpp_object **argv, void *data)
{
    (void)self;
    if (argc != 2)
        return kpp_throw(k, "add needs 2 numbers");
    ++*(int *)data;
    return kpp_int(kpp_to_int(argv[0]) + kpp_to_int(argv[1]));
}

static long long eval_int(kpp_state *k, const char *code)
{
    kpp_object *o = kpp_eval(k, code);
    if (!o)
        fprintf(stderr, "%s\n", kpp_error_trace());
    assert(o);
    long long v = kpp_to_int(o);
    kpp_release(o);
    return v;
}

int main(void)
{
    kpp_state *k = kpp_new();
    assert(eval_int(k, "let x = 20\nx * 2") == 40);
    assert(eval_int(k, "x + 1") == 21);

    int calls = 0;
    kpp_object *fn = kpp_function("add", add, &calls);
    kpp_set_global(k, "add", fn);
    kpp_release(fn);
    assert(eval_int(k, "add(1, add(2, 3))") == 6 && calls == 2);
    assert(eval_int(k, "try { add(1) } catch (e) { if (string(e) == \"add needs 2 numbers\") { 1 } }") == 1);

    /* errors */
    assert(!kpp_eval(k, "throw [1, 2]"));
    kpp_object *value = kpp_error_value();
    assert(kpp_kind_of(value) == KPP_ARRAY && kpp_len(value) == 2);
    kpp_release(value);
    assert(!kpp_eval(k, "let = 1") && strstr(kpp_error(), "variable name"));
    kpp_clear_error();
    assert(!kpp_error());

    /* the memory of a struct is a C struct */
    kpp_object *p = kpp_eval(k,
                             "struct point\n let x: double\n let y: double\n"
                             " work sum(self) { self.x + self.y }\nend\n"
                             "let p = point::new()\np.x = 1.5\np");
    assert(p && kpp_kind_of(p) == KPP_STRUCT);
    struct point *c = kpp_data(p);
    assert(c->x == 1.5);
    c->y = 2;
    kpp_object *sum = kpp_call_method(k, p, "sum", 0, NULL);
    assert(kpp_to_double(sum) == 3.5);
    kpp_release(sum);
    kpp_object *half = kpp_double(0.5);
    assert(kpp_set(k, p, "x", half) && c->x == 0.5);
    assert(!kpp_set(k, half, "nope", p)); /* numbers have no fields */
    kpp_release(half);
    kpp_object *type = kpp_get_global(k, "point");
    assert(kpp_is_a(p, type));
    kpp_object *other = kpp_instantiate(k, type, 0, NULL);
    assert(other && kpp_data(other) != kpp_data(p));
    kpp_release(other);
    kpp_release(type);

    kpp_object *text = kpp_describe(k, p);
    assert(!strcmp(kpp_to_string(text, NULL), "point { x = 0.5, y = 2.0 }"));
    kpp_release(text);

    /* C memory used by the language */
    struct point mine = {7, 8};
    kpp_object *ptr = kpp_pointer(k, &mine, "point");
    kpp_set_global(k, "mine", ptr);
    kpp_release(ptr);
    assert(eval_int(k, "mine.x = 70\nmine.sum()") == 78 && mine.x == 70);

    /* objects outlive the interpreter */
    kpp_free(k);
    assert(c->y == 2);
    kpp_release(p);
    puts("embed ok");
    return 0;
}
