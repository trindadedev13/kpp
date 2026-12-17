# Kilate++

**Kilate++** is a small interpreted programming language, the evolution of [Kilate](https://github.com/trindadedev13/kilate).
It has a simple syntax, `do ... end` blocks, and direct access to C libraries.

Source files use the `.kpp` extension.

## Features

- Variables
- `if` / `else` (also works as an expression)
- `while` loops
- Structs with constructors and methods
- Operator overloading
- Calling C functions
- Using C structs
- Strings are automatically converted to pointers
- Blocks with `do ... end` or `{ ... }`

## Variables

```kpp
let name = "Kilate++"
let age = 1
let nothing = null
```

## Blocks

Instead of `do ... end`, you can also use `{ ... }`. Both styles do the same thing.

```kpp
let i = 0

while (i < 3)
{
  i = i + 1
}
```

```kpp
struct point
{
  let x = 0

  work initialize(self, x)
  {
    self.x = x
  }
}

let p = point::new(1)
```

## If / else

`if` can be used as an expression.

```kpp
let loud = true

let volume = if (loud) {
  10
} else {
  1
}
```

> Use `{ ... }` for `if`/`else` expressions for now. The `do ... end` form still needs some fixes.

## While

```kpp
let i = 0

while (i < 3)
do
  i = i + 1
end
```

## Structs

Structs are declared with `struct`, and methods with `work`.
The first argument of a method is always the instance (`self`).

```kpp
struct point
do
  let x = 0
  let y = 0

  work initialize(self, x, y)
  do
    self.x = x
    self.y = y
  end

  work move(self, dx, dy)
  do
    self.x = self.x + dx
    self.y = self.y + dy
  end
end

let p = point::new(1, 2)
p.move(3, 4)
```

`new` is created automatically: it allocates the struct and calls `initialize`.

## Operator overloading

Define methods like `plus` and `minus` to customize `+` and `-`.

```kpp
struct money
do
  let value = 0

  work initialize(self, value)
  do
    self.value = value
  end

  work plus(self, other)
  do
    self.value = self.value + other
  end
end

let wallet = money::new(10)
wallet + 5
```

## Calling C functions

Use `@extern` with the function name, return type, library, and parameter types.

```kpp
let puts = @extern(
  name = "puts",
  ret = "int",
  lib = "c",
  "pointer"
)

puts("Hello from C!")
```

A shorter form without labels also works:

```kpp
let abs = @extern("abs", "int", "c", "int")

abs(42)
```

## C structs

Declare a C struct with `@extern struct` and create it with `new`.

```kpp
@extern
struct Color
do
  let r: uchar
  let g: uchar
  let b: uchar
  let a: uchar
end

let red = Color::new(255, 0, 0, 255)
```

## Extern types

`int`, `uchar`, `bool`, `void`, `pointer`, and any struct declared with `@extern struct`.

## Comments

```kpp
// this is a comment
```

## Status

Kilate++ is under development. There are no arrays yet, and the way `@extern` describes parameter types will change once they are added.
