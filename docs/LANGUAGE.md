# NaN — the language reference

**NaN** is a general purpose language where the *only* syntax is
numbers. no keywords, no identifiers, no operators, no punctuation, no
names of any kind — a program is a sequence of numbers, whitespace
seperated. even the toolchains assembly, **NaNAsm**, is numbers only.

> NaN — *Not A Name*.

A program is a stream of numeric statements:

```
program := { opcode operand* }
```

You read the stream left to right: the first number is an **operation**,
it is followed by as many **operand** numbers as that operation takes,
then the next operation begins. Whitespace (including newlines) is
insignificant. `#` starts a comment running to end of line (comments are
ignored by the toolchain; strictly pure numeric files work too).

Numbers are 64-bit integers, written in decimal or `0x` hexadecimal,
optionally negative.

## The machine

NaN runs on a von Neumann machine (RISC-style, compare-into-register —
think MIPS, not x86). Code and data share one word-addressed memory:
the machine code is loaded at word 0 (the reset vector) and the CPU
fetches every instruction straight from memory, so **programs can read
and rewrite their own code** (see `examples/selfmod.nan`).

| what          | model                                              |
|---------------|----------------------------------------------------|
| registers     | 16 general registers `r0`..`r15`, 64-bit           |
| memory        | one flat space, default 1,048,576 words (`--mem N`) |
| code          | loaded at word 0, 4 words per instruction, pc = instruction index |
| data stack    | 64K words near the top of memory, grows down       |
| call stack    | 64K words above it, grows down                     |
| devices       | 16 MMIO words at the very top                      |
| arithmetic    | signed 64-bit; `SHL`/`SHR`/`AND`/`OR`/`XOR`/`NOT` unsigned |

### Memory map (top down, M = memory size in words)

```
M-16   .. M-1    MMIO devices
M-65552.. M-17   call stack (grows down, CALL pushes, RET pops)
M-131088..       data stack (grows down, PUSH/POP)
0      ..        machine code (reset vector), then free memory
```

### MMIO devices (offsets from `M-16`)

| offset | device  | ST                          | LD                     |
|--------|---------|-----------------------------|------------------------|
| 0      | console | write low byte to stdout    | read char, −1 at EOF   |
| 1      | clock   | ignored                     | cpu clock ticks        |
| 2      | rng     | reseed generator            | random 64-bit          |
| 3      | uring handle | file handle for the next async op | — |
| 4      | uring addr   | memory word address of the data | — |
| 5      | uring len    | length in words              | — |
| 6      | uring cmd    | 1 = submit async write, 2 = wait all, 0 = query | pending count |
| 7      | uring result | —                            | last result (completions, or −1) |
| 8      | version | ignored                     | vm version: major<<16 \| minor<<8 \| patch |
| 9      | caps    | ignored                     | bit0 = JIT on, bit1 = io_uring available |
| 10..15 | reserved| ignored                     | 0                      |

A program can introspect the machine: `LD` from +8 returns the VM
version as one packed number (1.3.0 reads as 66304), and +9 reports
which accelerator features the VM was started with.

The uring device talks to the kernel's **io_uring** (raw syscalls, our
own minimal ring implementation — no liburing). An async write is:
latch handle + addr + len, then store 1 into the cmd register; store 2
to wait for every completion; the result register reports completions
reaped, or −1 when io_uring is unavailable (android's seccomp kills
the syscall outright, so the VM probes politely and stays off unless
`NAN_ALLOW_URING=1`). See `examples/hardware/uring.nan`.

Storing to the console device prints a character with plain `ST` — no
I/O opcode involved (`examples/mmio.nan`).

The interpreter is direct-threaded on GCC/clang. Runtime options:
`--trace` (decoded instruction trace), `--stats` (steps/ops-per-second),
`--max-steps N` (fuel), `--mem N` (memory words), `--dump-regs`
(register dump on faults). `NANVM_TRACE=1` also enables tracing.

`JGT`/`JLT`/`CMP`/`DIV`/`MOD`/`PRINT` treat register values as *signed*;
bit operations treat them as unsigned bit patterns. Addresses in the
code (`JMP`/`CALL`/`JZ`..) are plain instruction numbers: instruction 0
is the first number-statement of the file. On `HALT` the process exit
code is `r0 & 0xFF`.

## The numeric instruction set

Each row shows the operation number, its operands, and its meaning.
`rd/ra/rs` are register numbers (0..15), `imm` a 64-bit constant,
`addr` an instruction number.

| #  | operands      | effect                                    |
|----|---------------|-------------------------------------------|
| 0  | —             | `HALT` — stop, exit code `r0 & 0xFF`      |
| 1  | `rd imm`      | `rd = imm`                                |
| 2  | `rd rs`       | `rd = rs`                                 |
| 3  | `rd ra rb`    | `rd = ra + rb`                            |
| 4  | `rd ra rb`    | `rd = ra - rb`                            |
| 5  | `rd ra rb`    | `rd = ra * rb`                            |
| 6  | `rd ra rb`    | `rd = ra / rb` — signed, traps on zero    |
| 7  | `rd ra rb`    | `rd = ra % rb` — signed, traps on zero    |
| 8  | `rd ra`       | `rd = mem[ra]`                            |
| 9  | `ra rs`       | `mem[ra] = rs`                            |
| 10 | `addr`        | jump to `addr`                            |
| 11 | `rs addr`     | jump to `addr` if `rs == 0`               |
| 12 | `rs addr`     | jump to `addr` if `rs != 0`               |
| 13 | `rs addr`     | jump to `addr` if `rs > 0`                |
| 14 | `rs addr`     | jump to `addr` if `rs < 0`                |
| 15 | `rd ra rb`    | `rd = −1 / 0 / +1` as `ra < / = / > rb`   |
| 16 | `rs`          | print `rs` as signed decimal + newline    |
| 17 | `rs`          | print low byte of `rs` as a character     |
| 18 | `rd`          | `rd` = next number from stdin (0 at EOF)  |
| 19 | `rs`          | push `rs` onto the data stack             |
| 20 | `rd`          | pop the data stack into `rd`              |
| 21 | `addr`        | call: push return address, jump           |
| 22 | —             | return to caller                          |
| 23 | `rd ra rb`    | `rd = ra & rb`                            |
| 24 | `rd ra rb`    | `rd = ra | rb`                            |
| 25 | `rd ra rb`    | `rd = ra ^ rb`                            |
| 26 | `rd ra rb`    | `rd = ra << rb`                           |
| 27 | `rd ra rb`    | `rd = ra >> rb` (logical)                 |
| 28 | `rd rs`       | `rd = ~rs`                                |
| 29 | `rd`          | `rd = rd + 1`                             |
| 30 | `rd`          | `rd = rd - 1`                             |
| 31 | —             | `NOP` — do nothing                        |
| 32 | `rd`          | `rd` = one char from stdin, or −1 at EOF  |
| 33 | `ra`          | print the string at `mem[ra]`             |
| 34 | `rd ra rb`    | read a line (max `rb` chars) into `mem[ra]`, NUL-terminated; `rd` = length |
| 35 | `rd ra rb`    | open path at `mem[ra]`, mode `rb` (0=r, 1=w, 2=a); `rd` = handle or −1 |
| 36 | `rd ra rb`    | read up to `rd` chars from handle `rb` into `mem[ra]`; `rd` = count (0 at EOF) |
| 37 | `rd ra rb`    | write up to `rd` chars from `mem[ra]` to handle `rb`; `rd` = count written |
| 38 | `rd`          | close handle `rd`; `rd` = 0 or −1         |
| 39 | `rd`          | flush handle `rd`; `rd` = 0 or −1         |
| 40 | `rd`          | `rd` = number of program arguments        |
| 41 | `rd ra`       | copy argument `rd` into `mem[ra]`; `rd` = length or −1 |

Anything ≥ 42 is not an operation and is rejected.

## I/O model

Strings are NUL-terminated, one character per memory word, so `LD`/`ST`
build and walk them like any other data. File handles are small numbers:
**0 = stdin, 1 = stdout, 2 = stderr**, and `OPEN` hands out 3 and up.
Files are byte streams — `FREAD`/`FWRITE` convert bytes to words and
back. Note that `ARGS` and `FREAD`/`FWRITE` overwrite their `rd`
operand with a result; keep loop counters in a different register.

## Example: countdown from 10

```
1 0 10     # r0 = 10                 (instruction 0)
16 0       # print r0                (instruction 1)
30 0       # r0 = r0 - 1             (instruction 2)
12 0 1     # if r0 != 0 goto 1       (instruction 3)
0          # HALT                    (instruction 4)
```

Note how a "label" is simply the instruction number you want to reach —
numbers instead of names.

## Example: calling a function

```
1 1 21     # r1 = 21
19 1       # push r1                 (pass the argument)
21 5       # call instruction 5
16 1       # print r1                (prints 42)
0          # HALT
20 2       # r2 = pop                <- instruction 5
2 1 2      # r1 = r2
1 2 1      # r2 = 1
26 1 1 2   # r1 = r1 << r2           (double it)
22         # ret
```

## The toolchain

```
program.nan ──nanac──▶ program.nasm ──nanasm──▶ program.nanb ──nanvm──▶ run
   numbers           NaNAsm assembly          encrypted bytecode
```

* **nanac** — the compiler. Lexes numbers, validates the program,
  optimizes (removes `NOP`s and self-moves, collapses overwritten
  `LI` chains — remapping jump targets so addresses stay correct),
  then emits **NaNAsm**, the toolchain's own numeric assembly language.
* **nanasm** — the assembler. Turns NaNAsm (one instruction per line,
  missing operands default to 0) into `.nanb` bytecode. `-l` prints an
  address listing. Written in pure C — no real-CPU assembly, no inline
  asm, no assembly functions; the "assembly" here is *our own* ISA,
  processed as data.
* **nanvm** — the virtual machine. Executes `.nanb` (or assembles and
  runs `.nasm` directly).

## Bytecode obfuscation

`.nanb` is format v2 ("NAN2"): every field including the magic is masked
with an xorshift64\* keystream seeded by a per-file nonce and a secret
key compiled into `nanasm` and `nanvm`, plus a masked FNV-1a checksum —
hexdumps show noise, two assemblies of the same program differ, and any
tampering is rejected at load.  Obfuscation, not cryptography: the key
ships with the toolchain sources.

## Runtime faults

The VM traps with a diagnostic (exit code 1) on: unknown opcode,
running past the end of the code, division/modulo by zero, out-of-bounds
memory access, data-stack or call-stack under/overflow, and `RET` with
no caller.

## A Pascal compiler written in NaN

`pascal/pasc.nma` is labeled numeric assembly that `nma` (a development
tool, ordinary C) assembles into `pascal/pasc.nan` — **1,034
instructions of pure numbers** that run on `nanvm` and compile a Pascal
subset (program/var/integer, begin..end, `:=`, if-then-else, while-do,
writeln, readln, `+ - * div mod`, parentheses, unary minus, `< <= > >=
= <>`). The compiler reads the Pascal source character by character
(`READC`), lexes it with a hash-based keyword table, parses it with a
recursive-descent parser written in CALL/RET, generates stack-machine
code into a buffer in its own memory, patches forward jumps through a
fixup stack, and prints the result as a pure-number NaN stream.

```
demo.pas ──nanvm pasc.nanb──▶ demo.nan ──nanasm──▶ demo.nanb ──nanvm──▶ output
          (the compiler is     (pure numbers)       (bytecode)
           itself a NaN
           program)
```

Build and try:

```sh
make pascal
./pascal/demo.sh pascal/demo1.pas        # 1 2 3 4 5 55
printf '17\n5\n' | ./pascal/demo.sh pascal/demo2.pas
```
