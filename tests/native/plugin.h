/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
/* a C library that uses the objects of the language */
#pragma once
#include "kpp.h"

kpp_object *plugin_reverse(kpp_object *array);
kpp_object *plugin_call_twice(kpp_object *fn, kpp_object *arg);
long long plugin_count(kpp_object *o);
