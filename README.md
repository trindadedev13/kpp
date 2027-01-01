# Kilate++

**Kilate++** is a small interpreted programming language, the evolution of [Kilate](https://github.com/trindadedev13/kilate).
It has a simple syntax, blocks that end with `end` like in Ruby and inheritance.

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
- No dependencies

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

Structs can also inherit from `array`, `map`, `error`.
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

## Status

Kilate++ is under development.
