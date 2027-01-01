# Kilate++

**Kilate++** is a small interpreted programming language, the evolution of [Kilate](https://github.com/trindadedev13/kilate).
It has a simple syntax, blocks that end with `end` like in Ruby, inheritance, and direct access to C libraries.

Source files use the `.kpp` extension.

```kpp
struct animal
  let name = ""

  work initialize(self, name)
    self.name = name
  end

  work speak(self)
    self.name + " makes a sound"
  end
end

struct dog : animal
  work speak(self)
    super.speak() + ": woof!"
  end
end

println(dog::new("Rex").speak())
```

## Features

- Structs with constructors, inheritance, `super` and operator overloading
- Functions with default and variable arguments, closures, `for`, `try` / `catch`
- Arrays, maps, strings, modules and namespaces
- C: functions, structs, unions, callbacks, variadic functions, global variables, headers
- C and C++ APIs to embed the language in other programs
- No dependencies: the FFI is its own, there's no libffi

## Build

You need CMake and a C++23 compiler (GCC 13 or Clang 18, or newer).

```sh
make            # build in .build
make tests
make install
```

## Syntax

### Variables

```kpp
let name = "Kilate++"
let age = 1
let big = 10_000_000_000   // long
let pi = 3.14
let nothing = null
age += 1
```

### Blocks

A block goes from the line break to `end`. There's no `do`, and parentheses are optional.

```kpp
if age > 10
  println("old")
elsif age > 5
  println("not so old")
else
  println("new")
end

while age < 3
  age += 1
end

for i in 0..3
  println(i)
end

for key, value in ["a": 1, "b": 2]
  println(key, value)
end
```

In a single line, `then` separates the condition: `if x then y end`. `{ ... }` also works everywhere,
and code with the old `do ... end` still runs.

Since line breaks matter, `(`, `[`, `-` and `&` in the beginning of a line start a new expression,
except inside of parentheses.

`if`, `try` and blocks have a value, the last one of them:

```kpp
let volume = if loud
  10
else
  1
end
```

### Functions

```kpp
work add(a, b = 1)
  a + b // the last value is returned, `return` also works
end

work all(first, ...others)
  others.size()
end

work hello // without parameters, the parentheses are optional
  println("hello")
end

let twice = work(x) x * 2 end
println([1, 2, 3].map(twice))
```

### Structs

The first argument of a method is the instance (`self`). `new` is created automatically: it
creates the struct and calls `initialize`.

```kpp
struct point
  let x = 0
  let y = 0
  let ORIGIN = "0,0" // names in uppercase belong to the struct: point::ORIGIN

  work initialize(self, x, y)
    self.x = x
    self.y = y
  end

  work plus(self, other)
    point::new(self.x + other.x, self.y + other.y)
  end

  work to_str(self)
    "({}, {})".format(self.x, self.y)
  end
end

println(point::new(1, 2) + point::new(3, 4))
```

Operators are methods: `plus` `minus` `times` `div` `mod` `negate` `equals` `less_than` `at` `set_at`
`call` `bit_and` `bit_or` `bit_xor` `bit_not` `shift_left` `shift_right`.

### Inheritance

```kpp
struct point3 : point
  let z = 0

  work initialize(self, x, y, z)
    super(x, y)
    self.z = z
  end

  work to_str(self)
    super.to_str() + " z=" + self.z
  end
end

point3::new(1, 2, 3).is_a(point) // true
```

Structs can also inherit from `array`, `map`, `error` and C structs.
`struct array ... end` adds methods to the built-in type.

### Errors

```kpp
try
  throw "something"
catch e
  println(e)
end
```

Errors of the runtime have `message` and `trace`. Any value can be thrown.

### Modules

```kpp
let util = @import("lib/util") // lib/util.kpp, relative to this file
util::run()

namespace geometry
  let scale = 2
end
println(geometry::scale)

let inner = @import("lib/shapes").geometry // only one namespace of the module
```

They're searched in the folder of the file, the current one, and `-I`.

## C

The easiest way is including the header. It needs a C compiler (`cc`, or `$CC`), to
preprocess it:

```kpp
let c = @cinclude("stdio.h")           // the symbols are in the program itself
let ray = @cinclude("raylib.h", "raylib")
c::printf("%d\n", 42)
```

Or write the declarations, which doesn't need a compiler:

```kpp
let m = @cdef("m", "double cos(double x);")
println(m::cos(0))
```

Or one function, `@extern(name, return, library, parameters...)`:

```kpp
let abs = @extern("abs", "int", "c", "int")
```

### Structs are C structs

Fields with a C type live in memory exactly like in C:

```kpp
struct particle
  let id: int
  let x: float
  let name = "p" // this one is only from the language

  work move(self, dx)
    self.x += dx
  end
end

let p = particle::new()
update(&p) // void update(struct particle *p)
```

The fields of the parent come first, so a pointer to the child is a valid pointer to the parent.
`@extern struct` and `@extern union` are only memory: every field needs a type, and `new` receives all
of them.

Structs from a header are types too:

```kpp
let time = @cinclude("time.h")
let now = time::time(null)

let date: time::tm                  // or time::tm::new()
time::localtime_r(&now, &date)
println(date.tm_year + 1900)
```

### Pointers and callbacks

```kpp
let buffer = pointer::alloc("int", 10)  // freed automatically
buffer[0] = 5
fill(buffer, 10)

let q = 0
divide(7, 2, &q)                        // int *

each(list, work(item) println(item) end) // functions become function pointers
```

- A C function that **keeps** a callback needs the function to be alive: leave it in a variable.
- Arrays are copied to C and back: `sum([1, 2, 3], 3)`.
- `char *` results become strings. Other pointers become `pointer`, with `read` `write` `offset` `cast`
  `str` `to_array`.
- The type `"pointer"` of `@extern` also accepts numbers and arrays, as text. Use `"void *"` or `"int *"`
  for the real memory.
- Callbacks can come from other threads.

## Embedding

From C, with `kpp.h`:

```c
#include <kpp.h>
#include <stdio.h>

static kpp_object *add(kpp_state *k, kpp_object *self, int argc, kpp_object **argv, void *data)
{
    return kpp_int(kpp_to_int(argv[0]) + kpp_to_int(argv[1]));
}

int main(void)
{
    kpp_state *k = kpp_new();
    kpp_object *fn = kpp_function("add", add, NULL);
    kpp_set_global(k, "add", fn);
    kpp_release(fn);

    kpp_object *result = kpp_eval(k, "println(add(1, 2))");
    if (!result)
        puts(kpp_error_trace());
    kpp_release(result);
    kpp_free(k);
}
```

Every object of the language is a `kpp_object *`, and `kpp_data()` gives the memory of the structs with
typed fields. C libraries loaded by a program can use the same functions.

From C++, with `kpp/embed.hpp`:

```cpp
kpp::engine k;
k.set("add", [](int a, int b) { return a + b; });
int n = k.eval<int>("add(1, 2)");
```

Link with `libkpp.a` or `libkpp.so`; the only dependencies are the C++ library, threads and dlopen.
Or add the files of `src` (without `main.cpp` and `cli`) to your project.

## How it works

The source becomes a tree, and the tree becomes the bytecode of a virtual machine with registers.
Each variable of a function is a register, so nothing is searched by name while it runs; only the
variables of a file or namespace are. Numbers, booleans and null are stored in the value itself,
without allocating memory.

Functions call each other without using the stack of C, so recursion can go up to 200,000 calls.

| File | |
|---|---|
| `src/lexer.cpp`, `src/parser.cpp` | source to tree |
| `src/compiler.cpp` | tree to bytecode |
| `src/vm.cpp` | runs the bytecode |
| `src/interpreter.cpp`, `src/object.cpp` | members, operators, structs, modules |
| `src/ffi` | C |

## Platforms

C can be called in x86-64 and ARM64, in Linux, Android and Apple systems. No memory is made
executable at runtime, so callbacks work where that's forbidden. In other processors the language
works, but without calling C.

## Status

Kilate++ is under development.
