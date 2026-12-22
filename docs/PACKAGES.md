# NaN packages — static linking with `nanpkg`

A package is a directory with two files:

```
pkg/math/
  math.nan    the package code (pure numbers, ends in HALT)
  math.np     the manifest
```

## The manifest (`math.np`)

```
name = math
version = 1
export = add:3        # the function name + its instruction index
export = mul:7
```

## The package-level ABI

Arguments in `r0`, `r1`; the result lands in `r5`; `CALL` in, `RET`
out. This is the NaN-level calling convention between packages —
there is no C ABI anywhere near this.

## The call side

The main program writes its calls with placeholder targets and a
callmap file:

```
# calc.nan
18 0        # 0: r0 = read a
18 1        # 1: r1 = read b
21 0        # 2: CALL -> math.add   (placeholder)
16 5        # 3: print the sum
21 0        # 4: CALL -> math.mul   (placeholder)
16 5        # 5: print the product
0           # 6: halt
```

```
# calc.link
2 = math.add
4 = math.mul
```

## Link

```sh
nanpkg build pkg/calc/calc.nan -l pkg/calc/calc.link pkg/math -o calc.nanb
nanvm calc.nanb          # 3 7 -> 10, 21
```

The linker: main first (pc 0), each package appended after; every
jump/call inside a package is relocated by its base; the main's
placeholder operands are patched to the resolved addresses. No
dynamic loading, no PLT, no GOT — words into their final positions.

`nanpkg list pkg/math` prints the exports. Try `pkgdemo` in the
Makefile for the working demo.
