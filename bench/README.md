# bench — NaN vs Rust, same machine

## THE fair benchmark: unreducible recurrence (fibloop)

iterative fibonacci — a 2-register dependency chain no compiler can
close-form away, runtime trip count on both sides, 30M iterations,
6 ISA ops each (180M ops):

| what                          | best of 5 | throughput |
|-------------------------------|-----------|------------|
| rustc -O (native)             | 73 ms     | 2.47G ops/s |
| **nanvm --jit (NaN ABI)**     | **74 ms** | **2.43G ops/s** |
| nanvm --no-jit (interpreter)  | —         | slower      |

**a tie.** the JIT'd loop is the same ~4-cycle recurrence rustc
emits, bit-identical output (wrapping fib, the honest kind — rustc
deleted the naive sum loop via closed-form reduction, wich is legal
but not a speed comparison).

## the naive sum loop (bench10/bench100 shape)

rustc deletes this entire loop (the modular sum is closed-form even
under wrapping semantics — legal, clever, and irrelevant to a fight):
10M iterations vanish into one multiply. the NaN JIT does the honest
thing and executes all 30M ops in 33 ms (0.91G ops/s).

## the interpreter

fibloop / bench10 interpreted: ~2.4-9 ns per fused dispatch —
beats unoptimized rust builds on register workloads.

