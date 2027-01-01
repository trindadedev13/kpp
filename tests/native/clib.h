/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#pragma once
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define CLIB_VERSION 42
#define CLIB_NAME "clib"
#define CLIB_FLAG (1u << 4)
#define CLIB_PI 3.25

typedef struct point
{
    double x, y;
} point;

typedef enum color
{
    COLOR_RED,
    COLOR_GREEN = 5,
    COLOR_BLUE,
} color;

typedef struct packet
{
    uint8_t kind;
    unsigned version : 4;
    unsigned flags : 12;
    color tint;
    point at;
    int values[4];
    char name[16];
    struct packet *next;
    int (*on_send)(struct packet *self, int n);
    union
    {
        int as_int;
        float as_float;
    };
} packet;

typedef struct big
{
    long a, b, c, d;
} big;

typedef int (*compare_fn)(const void *a, const void *b);
typedef struct opaque opaque;

extern int clib_counter;
extern const char *clib_label;
extern point clib_origin;

point point_add(point a, point b);
double point_dot(const point *a, const point *b);
void point_scale(point *p, double k);
big make_big(long start);
long sum_big(big b);
float mix(char a, short b, int c, long d, float e, double f, unsigned char g, _Bool h);

packet *packet_new(const char *name);
void packet_free(packet *p);
int packet_send(packet *p, int n);

int sum_ints(const int *values, size_t count);
void fill(int *out, int count, int value);
int apply(int (*fn)(int, void *), int value, void *data);
point map_point(point (*fn)(point), point p);
void on_thread(void (*fn)(int), int times);
int sum_args(int count, ...);
void divide(int a, int b, int *quotient, int *rest);
const char *greet(const char *name);
int set_errno(int value);

opaque *opaque_new(int v);
int opaque_get(opaque *o);
void opaque_free(opaque *o);

void store_callback(int (*fn)(int));
int run_callback(int v);

/* only in the header */
static inline int clib_square(int v)
{
    return v * v;
}
static inline _Bool clib_is_far(point const *restrict p)
{
    return sqrt((double)(p->x * p->x + p->y * p->y)) > 10;
}

#ifdef __cplusplus
}
#endif
