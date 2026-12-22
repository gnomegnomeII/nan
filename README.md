# NaN

**NaN** (*Not A Name*) is a general purpose language with **numbers
only**. no keywords, no identifiers, no punctuation — an operation is a
number, its operands are numbers, an address is a number. the toolchain
is a bunch of **multi-file C programs** that compile through **NaNAsm**,
our own custom assembly. the assembler has no real-cpu asm, no inline
asm, no assembly functions — it treats our own assembly as plain data.

## Pipeline

```
program.nan ──nanac──▶ program.nasm ──nanasm──▶ program.nanb ──nanvm──▶ output
  NaN source        NaNAsm (custom        NaN bytecode        virtual
  (pure numbers)     assembly, pure        (binary)           machine
                      numbers)
```

## Layout (multi-file C, a shitload of subdirectories)

```
src/
  common/         shared types, the numeric ISA, alloc + file io
  frontend/       the number tokenizer + parser (shared by both tools)
  compiler/       nanac: NaN -> NaNAsm back end (optimizer included)
  assembler/      nanasm: NaNAsm -> encrypted .nanb machine images
  vm/             the virtual machine + the native hot-loop JIT
  tools/          nma, the macro assembler (dev tool)
compiler/assembler/vm each get their own CLI main
examples/
  basic/          hello, fib, countdown, sum, func, gcd, jumpopt
  memory/         array (LD/ST + two loops)
  io/             io (argv), filedemo (file round-trip)
  hardware/       selfmod (self-modifying code), mmio (device access)
  perf/           bench (10M-iteration JIT benchmark)
pascal/           a Pascal compiler WRITTEN IN NaN (see below)
docs/LANGUAGE.md  full language + ISA + MMIO reference
```

## Build

```sh
make            # -> bin/nanac, bin/nanasm, bin/nanvm
make test       # builds and runs every example end-to-end
```

Requires any C99 compiler (clang/gcc). No dependencies.

## Try it

```sh
make
./bin/nanac  examples/fib.nan -o fib.nasm    # compile  -> NaNAsm
./bin/nanasm fib.nasm -o fib.nanb            # assemble -> bytecode
./bin/nanvm  fib.nanb                        # run      -> 1 1 2 3 5 8 13 21 34 55

./bin/nanvm examples/hello.nanb              # Hello, NaN!
echo "252 105" | ./bin/nanvm gcd.nanb        # 21
```

A NaN program (`examples/countdown.nan`) looks like this:

```
1 0 10     # r0 = 10
16 0       # print r0
30 0       # r0 = r0 - 1
12 0 1     # if r0 != 0 goto instruction 1
0          # HALT
```

## The custom assembly (NaNAsm)

`nanac` does not emit C or native code — it emits **NaNAsm**, the
project's own assembly language: one instruction per line, numbers only
(`#` comments allowed for humans):

```
# NaNAsm — emitted by nanac
1 4 10  # [0] LI
1 0 0   # [1] LI
1 1 1   # [2] LI
3 3 0 1 # [3] ADD
2 0 1   # [4] MOV
2 1 3   # [5] MOV
16 0    # [6] PRINT
30 4    # [7] DEC
12 4 3  # [8] JNZ
0       # [9] HALT
```

`nanasm` assembles that into the binary `.nanb` format (little-endian:
magic `NANB`, version, instruction count, then 4×u64 words per
instruction) and `nanvm` interprets it. The full 32-operation ISA is
documented in `docs/LANGUAGE.md`.

## RAM images and cycle-level assembly

`nanasm --raw` writes the flat **RAM image** — the exact 64-bit words
the CPU fetches from word 0, unencrypted, with a sentinel `HALT` — and
`nanvm --raw` boots it directly. The `-l` listing is machine-cycle
level: word address, per-op estimated cycles, and a total.

```sh
./bin/nanasm --raw examples/countdown.nasm -o cd.raw
xxd cd.raw                       # this IS the machine's memory at word 0
./bin/nanvm --raw cd.raw         # boots the raw image
./bin/nanasm -l examples/countdown.nasm | tail -1   # total est cycles
```

## io_uring (the kernel's async I/O, no liburing)

The MMIO block includes an async-I/O device backed by **real kernel
io_uring** — raw syscalls and hand-mapped rings, our own minimal
liburing (`src/vm/uring.c`). Programs latch handle/addr/len into the
device registers and poke the cmd register to submit async writes and
wait for completions. On kernels or seccomp profiles that block
io_uring (android!), the VM probes first and degrades to −1 results
instead of dying. See `examples/hardware/uring.nan` and
`docs/LANGUAGE.md`.

## Updating

The toolchain knows its own version (`nanvm --version`) and NaN
programs can read it through the MMIO device block. Pull the latest
NaN, rebuild and re-verify with one command:

```sh
make update
```

## Packages

Static linking with the built-in package manager: packages are
directories with a numeric code file and a manifest declaring their
exported functions; `nanpkg` links them into one machine image and
resolves every cross-package call. Package-level ABI: args in `r0`,
`r1`, result in `r5`. See `docs/PACKAGES.md` and `make pkgdemo`.

## Encrypted bytecode

`.nanb` files are not readable — unlike the assembly, a hexdump shows
nothing but noise.  Every field, including the file magic, is XOR-masked
with an xorshift64\* keystream seeded by a per-file nonce and a secret
key compiled into both `nanasm` (encrypts) and `nanvm` (decrypts), and a
masked checksum detects any tampering:

```sh
./bin/nanasm examples/fib.nasm -o fib.nanb && xxd fib.nanb | head -2
./bin/nanvm fib.nanb          # runs fine — only the toolchain can read it
```

Two assemblies of the same program produce different bytes; a flipped
byte is rejected as `corrupt bytecode (checksum mismatch)`.  This is
obfuscation against casual reading — the key ships with the toolchain —
not cryptography against someone holding its source.

## A Pascal compiler written in NaN

The toolchain can compile **itself up**: `pascal/pasc.nma` assembles to
`pascal/pasc.nan`, ~1,034 instructions of **pure numbers** — a NaN
program that compiles a Pascal subset (vars, if/else, while, writeln,
readln, arithmetic, comparisons) into NaN bytecode:

```sh
make pascal
./pascal/demo.sh pascal/demo1.pas              # 1 2 3 4 5 55
printf '17\n5\n' | ./pascal/demo.sh pascal/demo2.pas
```

```
demo.pas ──nanvm pasc.nanb──▶ demo.nan ──nanasm──▶ demo.nanb ──nanvm──▶ output
          (compiler = NaN program, numbers all the way down)
```

Details in `docs/LANGUAGE.md`.

## The VM

`nanvm` is a direct-threaded interpreter (labels-as-values on
GCC/clang, portable switch elsewhere) built for speed *and* size:

- **zero-check fast path**: the loader requires a trailing `HALT` and
  the VM appends a sentinel `HALT`, so running off the end is
  impossible — plain execution performs no fuel/trace/bounds branches
  at all
- **decoded cache + write-through invalidation**: dispatch reads a
  predecoded cache; stores into the code region refresh the touched
  slot, keeping self-modifying code exact at zero per-step cost
- **superinstruction fusion**: the decode fuses `DEC/INC/ADD/SUB` +
  `JNZ` pairs (and triples) into single virtual ops; semantically
  invisible
- **native JIT for hot loops**: a backward jump taken 64 times
  compiles the whole loop body to aarch64 machine code in an
  executable page — NaN `r0..r15` become `x0..x15`, back-edges become
  native `CBZ`/`CBNZ`/`B.ne`, flag-setting `SUBS`/`ADDS` macro-fuse,
  and the loop head is 64-byte aligned. Loads/stores range-check and
  bail to the interpreter for the code region, MMIO, and bad
  addresses, so self-modifying code and devices stay exact.
  bench10 (10M iterations, 30M ops): **12 ms ≈ 2.5G ops/s**, ~14× the
  interpreter (167 ms)
- **256-entry dispatch tables**: garbage opcodes land in a fault
  trampoline with no per-step branch
- **checked tables**: `--trace` / `--max-steps` select a second
  dispatch table whose trampolines apply the guards; you pay only when
  you opt in

```sh
./bin/nanvm examples/bench.nanb                     # 3M ops, JIT'd hot loop
./bin/nanvm --stats examples/bench.nanb             # steps / seconds / ops-per-sec
./bin/nanvm --no-jit examples/bench.nanb            # pure interpreter
./bin/nanvm --trace examples/countdown.nanb         # every instruction, decoded
./bin/nanvm --max-steps 100000 prog.nanb            # fuel: stops runaway programs
./bin/nanvm --dump-regs --mem 200000 prog.nanb      # reg dump on faults, small memory
make light                                          # stripped nanvm-light
```

The machine is von Neumann: code is loaded *into* memory at the reset
vector and fetched from there, so programs can rewrite themselves
(`examples/selfmod.nan` prints ABCDE by patching its own immediate).
I/O is memory-mapped — storing a byte to the console device at the top
of memory prints it (`examples/mmio.nan`). No x86 anywhere: the ISA is
RISC-style, and the whole toolchain is plain C.

Faults print the decoded instruction (`memory write out of bounds ...
at instruction 1: ST 0 5 0`) and optionally all 16 registers. `--mem`
sizes memory in words (default 1 Mi, hard cap 128 Mi).

## Runtime guarantees

Bounds-checked memory and stacks, range-checked registers and jump
targets at both compile time and load time, clean diagnostics with
source line numbers, and graceful traps for division by zero and stack
underflow.
