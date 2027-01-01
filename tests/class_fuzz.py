#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Aquiles Trindade
"""Writes a program with random C++ classes, compiled by the compiler and read by our parser.
Sizes, places of bases and fields, and virtual table slots must be the same.

usage: class_fuzz.py <groups> <seed>"""
import random
import sys

groups, seed = int(sys.argv[1]), int(sys.argv[2])
rnd = random.Random(seed)
types = ["char", "short", "int", "double", "float", "char *", "bool", "long"]
source, checks = [], []

for g in range(groups):
    classes = []  # name, bases [(index, virtual)], fields, methods
    lines = [f"namespace g{g} {{"]
    for n in range(rnd.randrange(2, 8)):
        def ancestors(i):
            out = {i}
            for b, _ in classes[i][1]:
                out |= ancestors(b)
            return out

        def nonvirtual(i):
            """how many copies of each class that isn't a virtual base"""
            out = {i: 1}
            for b, v in classes[i][1]:
                if not v:
                    for k, c in nonvirtual(b).items():
                        out[k] = out.get(k, 0) + c
            return out

        def copies(bases):
            """everything inside of an object, each virtual base only once"""
            count, seen = {}, set()

            def walk(i, virtual):
                if virtual:
                    if i in seen:
                        return
                    seen.add(i)
                count[i] = count.get(i, 0) + 1
                for b, v in classes[i][1]:
                    walk(b, v)
            for b, v in bases:
                walk(b, v)
            return count

        bases = []
        for b in rnd.sample(range(n), min(n, rnd.choice([0, 1, 1, 2, 2, 3]))):
            bases.append((b, rnd.random() < 0.55))
            # ambiguous bases can't be converted, so there's nothing to compare
            if any(c > 1 for c in copies(bases).values()):
                bases.pop()
        fields = [(rnd.choice(types), f"m{n}_{i}") for i in range(rnd.choice([0, 0, 1, 2, 3]))]
        methods = []
        if rnd.random() < 0.75:
            for m in rnd.sample(range(5), rnd.randrange(1, 4)):
                methods.append(m)
        classes.append((f"c{n}", bases, fields, methods))

        # with many bases, each method needs a single final version
        finals = {}

        def providers(i, seen):
            for b, _ in classes[i][1]:
                for m in classes[b][3]:
                    seen.setdefault(m, set()).add(b)
                providers(b, seen)
        seen = {}
        providers(n, seen)
        for m, who in seen.items():
            if len(who) > 1 and m not in methods:
                methods.append(m)

        text = f"struct c{n}"
        if bases:
            text += " : " + ", ".join(("virtual " if v else "") + f"c{b}" for b, v in bases)
        text += " { "
        dtor = rnd.random() < 0.3
        if dtor:
            text += f"virtual ~c{n}() {{}} "
        for m in methods:
            text += f"virtual int f{m}() {{ return {g * 1000 + n * 10 + m}; }} "
        for t, f in fields:
            text += f"{t} {f}; "
        text += "};"
        lines.append(text)
    lines.append("}")
    source.append("\n".join(lines))

    for n, (name, bases, fields, methods) in enumerate(classes):
        full = f"g{g}::{name}"
        checks.append(f"    {{ {full} o{{}}; begin<{full}>(\"{full}\");")
        for a in sorted(ancestors(n)):
            base = f"g{g}::c{a}"
            checks.append(f"      base(&o, static_cast<{base} *>(&o), \"{full}\", \"{base}\");")
            for _, f in classes[a][2]:
                checks.append(f"      field(&o, &o.{f}, \"{full}\", \"{f}\");")
            for m in classes[a][3]:
                checks.append(
                    f"      method(static_cast<{base} *>(&o), static_cast<{base} *>(&o)->f{m}(), "
                    f"\"{base}\", \"f{m}\");")
        checks.append("    }")

text = "\n".join(source)
print('#include <cstdio>\n#include <cstring>\n#include "kpp/ffi/decls.hpp"')
print("#pragma GCC diagnostic ignored \"-Winvalid-offsetof\"")
print(text)
print('static char const *const source = R"KPP(' + ")KPP\" R\"KPP(".join(
    text[i:i + 8000] for i in range(0, len(text), 8000)) + ')KPP";')
print("""
using namespace kpp::ffi;
static int failures = 0, total = 0;
static void same(std::size_t ours, std::size_t real, char const *what, char const *a, char const *b)
{
    total++;
    if (ours != real && ++failures < 20)
        std::printf("FAIL %s of %s %s: %zu, should be %zu\\n", what, a, b, ours, real);
}
template <typename T> static void begin(char const *name)
{
    auto t = parse_type(name);
    same(t->size, sizeof(T), "size", name, "");
    same(t->align, alignof(T), "align", name, "");
}
static std::size_t distance(void const *from, void const *to)
{
    return static_cast<std::size_t>(static_cast<char const *>(to) - static_cast<char const *>(from));
}
static void base(void const *o, void const *at, char const *name, char const *base_name)
{
    auto t = parse_type(name), b = parse_type(base_name);
    if (b->fields.empty() && b->cls->vbases.empty())
        return; // empty bases can be anywhere
    same(base_offset(*t, *b).value_or(9999), distance(o, at), "base", name, base_name);
    same(base_offset(*t, *b, o).value_or(9999), distance(o, at), "dynamic base", name, base_name);
}
static void field(void const *o, void const *at, char const *name, char const *field_name)
{
    auto f = parse_type(name)->find_field(field_name);
    same(f ? f->offset : 9999, distance(o, at), "field", name, field_name);
    f = parse_type(name)->find_field(field_name, o);
    same(f ? f->offset : 9999, distance(o, at), "dynamic field", name, field_name);
}
static void method(void *o, int result, char const *name, char const *method_name)
{
    for (auto const &m : parse_type(name)->cls->methods)
        if (m.name == method_name)
        {
            void **table;
            std::memcpy(&table, o, sizeof table);
            auto fn = reinterpret_cast<int (*)(void *)>(table[m.slot]);
            if (!fn)
            {
                same(0, 1, "missing method", name, method_name);
                return;
            }
            same(static_cast<std::size_t>(fn(o)), static_cast<std::size_t>(result), "slot", name, method_name);
        }
}
int main()
{
    parse_declarations(source, {.cpp = true});
""")
print("\n".join(checks))
print("""    std::printf(failures ? "FAILED %d of %d\\n" : "ok, %d failures in %d checks\\n", failures, total);
    return failures != 0;
}""")
