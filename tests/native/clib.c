/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include "clib.h"

#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int clib_counter = 7;
const char *clib_label = "label";
point clib_origin = {1, 2};

point point_add(point a, point b)
{
    return (point){a.x + b.x, a.y + b.y};
}
double point_dot(const point *a, const point *b)
{
    return a->x * b->x + a->y * b->y;
}
void point_scale(point *p, double k)
{
    p->x *= k;
    p->y *= k;
}
big make_big(long s)
{
    return (big){s, s + 1, s + 2, s + 3};
}
long sum_big(big b)
{
    return b.a + b.b + b.c + b.d;
}
float mix(char a, short b, int c, long d, float e, double f, unsigned char g, _Bool h)
{
    return a + b + c + d + e + (float)f + g + h;
}

packet *packet_new(const char *name)
{
    packet *p = calloc(1, sizeof *p);
    strncpy(p->name, name, sizeof p->name - 1);
    p->kind = 3;
    p->version = 9;
    p->flags = 0xabc;
    p->tint = COLOR_BLUE;
    p->at = (point){1.5, 2.5};
    for (int i = 0; i < 4; i++)
        p->values[i] = i * 10;
    return p;
}
void packet_free(packet *p)
{
    free(p);
}
int packet_send(packet *p, int n)
{
    return p->on_send ? p->on_send(p, n) : -1;
}

int sum_ints(const int *v, size_t count)
{
    int total = 0;
    for (size_t i = 0; i < count; i++)
        total += v[i];
    return total;
}
void fill(int *out, int count, int value)
{
    for (int i = 0; i < count; i++)
        out[i] = value;
}
int apply(int (*fn)(int, void *), int value, void *data)
{
    return fn(value, data);
}
point map_point(point (*fn)(point), point p)
{
    return fn(p);
}

struct job
{
    void (*fn)(int);
    int times;
};
static void *run(void *data)
{
    struct job *j = data;
    for (int i = 0; i < j->times; i++)
        j->fn(i);
    return NULL;
}
void on_thread(void (*fn)(int), int times)
{
    struct job j = {fn, times};
    pthread_t a, b;
    pthread_create(&a, NULL, run, &j);
    pthread_create(&b, NULL, run, &j);
    pthread_join(a, NULL);
    pthread_join(b, NULL);
}
int sum_args(int count, ...)
{
    va_list list;
    va_start(list, count);
    int total = 0;
    for (int i = 0; i < count; i++)
        total += va_arg(list, int);
    va_end(list);
    return total;
}
void divide(int a, int b, int *q, int *r)
{
    *q = a / b;
    *r = a % b;
}
const char *greet(const char *name)
{
    static char buf[64];
    snprintf(buf, sizeof buf, "hi %s", name);
    return buf;
}
int set_errno(int v)
{
    errno = v;
    return -1;
}

struct opaque
{
    int v;
};
opaque *opaque_new(int v)
{
    opaque *o = malloc(sizeof *o);
    o->v = v;
    return o;
}
int opaque_get(opaque *o)
{
    return o->v;
}
void opaque_free(opaque *o)
{
    free(o);
}

static int (*stored)(int);
void store_callback(int (*fn)(int))
{
    stored = fn;
}
int run_callback(int v)
{
    return stored(v);
}
