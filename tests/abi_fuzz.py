#!/usr/bin/env python3
"""Checks our FFI against the real compiler.

Prints a C++ program with random structs and signatures. Each function is called through
kpp::ffi::call, and called back through kpp::ffi::closure; every byte that matters is compared.

    python3 tests/abi_fuzz.py 400 1 > fuzz.cpp
    c++ -std=gnu++23 -Iinclude fuzz.cpp src/ffi/abi.cpp src/ffi/ctype.cpp -o fuzz && ./fuzz
"""
import random
import sys

COUNT = int(sys.argv[1]) if len(sys.argv) > 1 else 200
random.seed(int(sys.argv[2]) if len(sys.argv) > 2 else 1)

SCALARS = ["char", "signed char", "unsigned char", "short", "unsigned short", "int",
           "unsigned int", "long", "unsigned long", "long long", "float", "double", "pointer",
           "bool", "long double"]
# (field C type, array size)
structs = []


def cname(t):
    return "void *" if t == "pointer" else t


def is_x87(t):
    """a struct with nothing but a long double: callbacks can't return it"""
    for name, fields in structs:
        if name == t:
            return len(fields) == 1 and fields[0][1] == 0 and is_x87(fields[0][0])
    return t == "long double"


def value(t):
    if t == "bool":
        return "true"
    if t == "pointer":
        return f"(void *){random.randint(1, 2**47)}L"
    if t in ("float", "double", "long double"):
        return f"({t}){random.randint(-9999, 9999)}.5"
    return f"({t}){random.randint(-2**31, 2**31 - 1)}L"


def make_struct(i):
    style = random.random()
    n = random.randint(1, 5)
    fields = []
    if style < 0.35:  # homogeneous floats
        t = random.choice(["float", "double", "long double"])
        for _ in range(random.randint(1, 5)):
            fields.append((t, random.choice([0, 0, 0, 2])))
    else:
        for _ in range(n):
            pool = SCALARS if style < 0.9 else ["char", "short", "float"]
            t = random.choice(pool)
            if structs and random.random() < 0.15:
                t = random.choice(structs)[0]
            fields.append((t, random.choice([0, 0, 0, 0, 2, 3])))
    structs.append((f"S{i}", fields))


def emit_fill(t, lvalue, out):
    for name, fields in structs:
        if name == t:
            for i, (ft, n) in enumerate(fields):
                for k in range(max(n, 1)):
                    emit_fill(ft, f"{lvalue}.f{i}" + (f"[{k}]" if n else ""), out)
            return
    out.append(f"{lvalue} = {value(t)};")


print("""#include "kpp/ffi/abi.hpp"
#include <cstdio>
#include <cstring>
#include <cstdarg>
using namespace kpp::ffi;
static int failures = 0;
static int current = 0;
static void check(bool ok, char const *what) { if (!ok) { failures++; std::printf("FAIL %d %s\\n", current, what); } }
static ctype_ref C(char const *n) { return builtin(n); }
static ctype_ref S(std::vector<std::pair<ctype_ref, int>> fs) {
    auto t = std::make_shared<ctype>(); t->kind = c_kind::struct_; int i = 0;
    for (auto &[ty, n] : fs) t->fields.push_back({"f" + std::to_string(i++), n ? array_of(ty, n) : ty});
    compute_layout(*t); return t; }
""")

for i in range(60):
    make_struct(i)
for name, fields in structs:
    body = " ".join(f"{cname(t)} f{i}{f'[{n}]' if n else ''};" for i, (t, n) in enumerate(fields))
    print(f"struct {name} {{ {body} }};")
    eq = " && ".join(
        " && ".join(f"eq(a.f{i}[{k}], b.f{i}[{k}])" for k in range(n)) if n else f"eq(a.f{i}, b.f{i})"
        for i, (t, n) in enumerate(fields))
    if name == "S0":
        print("template <class T> static bool eq(T const &a, T const &b) { return a == b; }")
    print(f"static bool eq({name} const &a, {name} const &b) {{ return {eq}; }}")
print("static ctype_ref T[60];")

names = [s[0] for s in structs]
calls = []
for f in range(COUNT):
    ret = random.choice(["void"] + SCALARS + names * 1)
    params = [random.choice(names if random.random() < 0.45 else SCALARS)
              for _ in range(random.randint(0, 14))]
    args = "".join(f", {cname(p)} a{i}" for i, p in enumerate(params))[2:]
    for i, p in enumerate(params):
        print(f"static {cname(p)} g{f}_{i};")
    if ret != "void":
        print(f"static {cname(ret)} r{f};")
    checks = " ".join(f'check(eq(a{i}, g{f}_{i}), "arg {i}");' for i in range(len(params)))
    print(f"__attribute__((noinline)) static {cname(ret)} f{f}({args}) {{ {checks} "
          + (f"return r{f};" if ret != "void" else "") + " }")

    def ct(t):
        return f"T[{t[1:]}]" if t in names else f'C("{t}")'
    fills = []
    for i, p in enumerate(params):
        emit_fill(p, f"g{f}_{i}", fills)
    if ret != "void":
        emit_fill(ret, f"r{f}", fills)
    cb = ""
    if not is_x87(ret):
        get = f"auto r = fp({', '.join(f'g{f}_{i}' for i in range(len(params)))}); check(eq(r, r{f}), \"callback ret\");" \
            if ret != "void" else f"fp({', '.join(f'g{f}_{i}' for i in range(len(params)))});"
        inner = " ".join(f'check(eq(*({cname(p)} *)args[{i}], g{f}_{i}), "callback arg {i}");'
                         for i, p in enumerate(params))
        copy = f"std::memcpy(ret, &r{f}, sizeof r{f});" if ret != "void" else ""
        cb = f"""
    closure cl(sig, [](void *const *args, void *ret) {{ (void)args; (void)ret; {inner} {copy} }});
    auto fp = ({cname(ret)} (*)({args}))cl.code(); {get}"""
    rs = f"alignas(16) char ret[{f'sizeof(r{f})' if ret != 'void' else '1'} + 16];"
    print(f"""static void t{f}() {{ current = {f}; {' '.join(fills)}
    auto sig = std::make_shared<signature>(signature{{{ct(ret)}, {{{', '.join(ct(p) for p in params)}}}}});
    std::vector<ctype const *> types; for (auto &p : sig->params) types.push_back(p.get());
    void *vals[] = {{{''.join(f'&g{f}_{i}, ' for i in range(len(params)))}nullptr}}; {rs}
    call((void *)f{f}, *sig->ret, types, types.size(), false, vals, ret);
    {f'check(eq(*({cname(ret)} *)ret, r{f}), "ret");' if ret != 'void' else ''}{cb}
}}""")
    calls.append(f"t{f}();")

print("int main() {")
for i, (name, fields) in enumerate(structs):
    fs = ", ".join("{%s, %d}" % (f"T[{t[1:]}]" if t in names else f'C("{t}")', n) for t, n in fields)
    print(f"  T[{i}] = S({{{fs}}}); check(T[{i}]->size == sizeof({name}), \"size of {name}\");")
print("  " + "\n  ".join(calls))
print("""
  { char out[64]; char const *fmt = "%d %.2f %s %ld %.1f"; int a = -7; double b = 2.5; char const *s = "ok"; long l = 1L << 40; double c = 9.5;
    void *o = out; std::size_t n = sizeof out; int r = 0;
    void *vals[] = {&o, &n, &fmt, &a, &b, &s, &l, &c};
    auto p = C("pointer"), i = C("int"), d = C("double"), z = C("size_t"), lo = C("long");
    call((void *)std::snprintf, *i, {p.get(), z.get(), p.get(), i.get(), d.get(), p.get(), lo.get(), d.get()}, 3, true, vals, &r);
    check(!std::strcmp(out, "-7 2.50 ok 1099511627776 9.5"), "variadic"); }
  { static int depth = 0; auto sig = std::make_shared<signature>(signature{C("void"), {}});
    closure cl(sig, [](void *const *, void *) { depth++; }); ((void (*)())cl.code())(); check(depth == 1, "closure"); }
  { auto thrower = +[](int x) { throw x; }; int v = 42; void *vals[] = {&v}; bool caught = false;
    try { call((void *)thrower, *C("void"), {C("int").get()}, 1, false, vals, nullptr); } catch (int x) { caught = x == 42; }
    check(caught, "exception through call"); }
  std::printf("%s\\n", failures ? "FAILED" : "abi ok"); return failures != 0; }""")
