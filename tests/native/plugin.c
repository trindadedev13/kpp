/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include "plugin.h"

kpp_object *plugin_reverse(kpp_object *array)
{
    kpp_state *k = kpp_current();
    kpp_object *out = kpp_array();
    for (size_t i = kpp_len(array); i > 0; i--)
    {
        kpp_object *index = kpp_int((long long)i - 1);
        kpp_object *v = kpp_get_index(k, array, index);
        kpp_push(out, v);
        kpp_release(v);
        kpp_release(index);
    }
    return out;
}

kpp_object *plugin_call_twice(kpp_object *fn, kpp_object *arg)
{
    kpp_state *k = kpp_current();
    kpp_object *once = kpp_call(k, fn, 1, &arg);
    if (!once)
        return kpp_string(kpp_error());
    kpp_object *twice = kpp_call(k, fn, 1, &once);
    kpp_release(once);
    return twice;
}

long long plugin_count(kpp_object *o)
{
    return (long long)kpp_len(o);
}
