# Kilate++

**Kilate++** is a small interpreted programming language, the evolution of [Kilate](https://github.com/trindadedev13/kilate).
It has a simple syntax, blocks that end with `end` like in Ruby, inheritance, and direct access to C, C++ and Objective-C libraries.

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
- C++: classes, overloads, virtual methods (also overridden by your structs), `std::string`, exceptions
- Objective-C: `objc_msgSend`, ARC, blocks, subclasses and delegates
- C and C++ APIs to embed the language in other programs
- No dependencies: the FFI is its own, there's no libffi

## Build

You need CMake and a C++23 compiler (GCC 13 or Clang 18, or newer).

```sh
make            # build in .build
make tests
make install
```

Without C++, Objective-C and the JIT it's smaller, and everything else keeps working:

```sh
cmake -S . -B .build -DKPP_CPP=OFF -DKPP_OBJC=OFF -DKPP_JIT=OFF
```

## Command line

```sh
kpp file.kpp a b            # run, `args` is ["a", "b"]
kpp -e 'println(1 + 1)'
kpp                         # interactive mode
kpp check src               # syntax errors
kpp test                    # *_test.kpp files, and their functions test_*
kpp fmt src                 # indentation. It also removes the old `do`
kpp new my_project
kpp build main.kpp -o app   # an executable with the program and its modules
kpp bindgen raylib.h --lib raylib -o raylib.kpp
```

`kpp help` shows everything.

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
and code with the old `do ... end` still runs (`kpp fmt` converts it).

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

Structs can also inherit from `array`, `map`, `error`, C structs, C++ classes and Objective-C classes.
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

They're searched in the folder of the file, the current one, `-I`, `KPP_PATH`, and where `kpp` was installed.

## C

The easiest way is including the header. It needs a C compiler (`cc`, or `$CC`), to
preprocess it:

```kpp
let c = @cinclude("stdio.h")           // the symbols are in the program itself
let ray = @cinclude("raylib.h", "raylib")
c::printf("%d\n", 42)
```

Functions that only exist in the header (`static inline`) work too, with a C++ compiler. See
[below](#templates-inline-functions-and-the-standard-library).

Or write the declarations, which doesn't need a compiler. `kpp bindgen` generates this from a header:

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

## C++

```kpp
let lib = @cinclude("shapes.hpp", "shapes") // or @cppdef("shapes", "...")
let c = lib::geo::circle(2.0)
println(c.area())

struct square : lib::geo::shape
  let side = 0

  work initialize(self, side)
    super("square")       // the constructor of C++
    self.side = side
  end

  work area(self)         // C++ calls this one, if it's virtual
    self.side * self.side
  end
end
```

### Templates, inline functions and the standard library

They don't exist in the library, so `kpp` compiles what you use, the first time that you use it, with
your C++ compiler (`c++`, or `$CXX`). The result stays in a cache (`~/.cache/kpp`, or `$KPP_CACHE`),
so the next runs are fast and only need the compiler again when something changes.

```kpp
let lib = @cinclude("shapes.hpp")

lib::biggest(3, 9)                      // the types come from the arguments
lib::biggest<double>(1, 2.5)            // or are chosen
let box = lib::box<int>(5)
let pair = lib::pair<int, std::string>(1, "one")

let std = @cinclude("vector").std
let v = std::vector<int>([3, 1, 2])
v.push_back(10)
v[0] = 7
for x in v
  println(x)
end
println(v.size(), v.to_array())
```

Structs can inherit from any class, including templates, abstract ones, and the ones with virtual
inheritance. C++ calls the virtual methods written in the language:

```kpp
struct stack : std::vector<int>
  work top(self)
    self[self.size() - 1]
  end
end

struct numbers : lib::list_view<int>
  work size(self) 3 end
  work at(self, i) i * 10 end
end
println(numbers().total())              // a method of C++, which uses size() and at()
```

C++ can be written in the same file:

```kpp
let code = @cppdef("
  #include <algorithm>
  template <class C, class F>
  void sort_by(C &c, F f) { std::sort(c.begin(), c.end(), f); }
")
code::sort_by(v, work(a: int, b: int) -> bool { a > b })
```

- The first call of each function, with each combination of types, takes some tenths of a second.
- Functions given to templates need the types of their parameters, as above.
- Each header has its own view of C++: to use `std::vector<lib::token>`, take `std` from the header
  that has `token` (`lib::std::vector<lib::token>`).
- An overloaded virtual method of a template can't be written in the language.
- Where programs can't run compiled code that they've created, like iOS, only what's in the libraries
  can be used. It's the same for programs made by `kpp build` in a computer without a compiler.

The library must be compiled for the Itanium ABI (GCC and Clang), and the compiler in `$CXX` must use
the same C++ library as `kpp`.

## Objective-C

It uses Apple's runtime: messages go through `objc_msgSend`, and the references follow the rules of ARC.

```kpp
let NSMutableArray = @objc("NSMutableArray", "Foundation")
let list = NSMutableArray.array()
list.insertObject_atIndex_("text", 0)  // insertObject:atIndex:

struct delegate : @objc("NSObject")
  work windowShouldClose_(self, window) -> bool
    true
  end
end
```

- Strings, numbers, arrays and maps become Foundation objects when a method expects an object.
- `objc_block("int (int)", fn)` makes a block.
- `objc_weak(object).get()` is a `__weak` reference, `autoreleasepool(fn)` is `@autoreleasepool`.
- Before using methods with structs, declare them so the fields have names:
  `@cdef("struct CGPoint { double x, y; };")`.
- Methods with variable arguments work when the last part of the name has "format" or "objects", like
  `stringWithFormat:` and `arrayWithObjects:`. The final `nil` is added automatically. The runtime
  doesn't know which ones are variadic, so it's decided by the name.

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
without allocating memory. `kpp bytecode file.kpp` shows the instructions.

What runs many times becomes machine code, in x86-64 and ARM64. The JIT is our own, without
dependencies. It compiles a function or a loop for the types that it's receiving, such as a sum of
two ints, and keeps the variables of loops in the registers of the processor. If another type comes
later, or an int doesn't fit anymore, the virtual machine continues from that exact instruction, so
a program never does something different. What the JIT doesn't know is done by the virtual machine,
one instruction at a time. `KPP_JIT=0` turns it off and `KPP_JIT=1` compiles everything in the first
time, to look for errors.

Functions call each other without using the stack of C, so recursion can go up to 200,000 calls.

| File | |
|---|---|
| `src/lexer.cpp`, `src/parser.cpp` | source to tree |
| `src/compiler.cpp` | tree to bytecode |
| `src/vm.cpp` | runs the bytecode |
| `src/jit` | bytecode to machine code |
| `src/interpreter.cpp`, `src/object.cpp` | members, operators, structs, modules |
| `src/ffi` | C, C++ and Objective-C |
| `src/cli` | the `kpp` command |

## Speed

Compared with Lua, in milliseconds (less is better). It's the best of 5 runs in the same Linux
x86-64 computer, including the start of the program:

| | VM only | With JIT | Lua 5.4 | JIT against Lua 5.4 | LuaJIT |
|---|---|---|---|---|---|
| loop with sums | 434 | **35** | 332 | 9.5x faster | 43 |
| mandelbrot | 145 | **14** | 111 | 7.9x faster | 11 |
| bodies (structs and methods) | 168 | **33** | 73 | 2.2x faster | 8 |
| quicksort | 239 | **56** | 124 | 2.2x faster | 52 |
| fib (recursion) | 211 | **54** | 108 | 2x faster | 14 |
| sieve | 392 | **106** | 162 | 1.5x faster | 25 |
| closures | 167 | **44** | 61 | 1.4x faster | 4 |
| creating objects | 380 | **265** | 343 | 1.3x faster | 4 |
| arrays (`push`, `map`, `filter`) | 841 | **407** | 278 | 1.5x slower | 66 |
| strings and maps | 414 | **452** | 126 | 3.6x slower | 26 |

With the JIT, Kilate++ is faster than Lua 5.4 in 8 of these 10 programs. Without it, Lua is faster in
all of them. LuaJIT is still the fastest in 9. Strings and maps are the slowest part: the time is in
allocations and lookups, where the JIT doesn't help. These are small programs, so the difference can
be another one in yours.

## Platforms

C can be called in x86-64 and ARM64, in Linux, Android and Apple systems. Calls and
callbacks don't create code at runtime, so they work where that's forbidden. Only the JIT does, and
it turns itself off in these systems: everything runs in the virtual machine. In other processors the language
works, but without calling C.

Programs made by `kpp build` don't include the C libraries they use.

## Status

Kilate++ is under development.
