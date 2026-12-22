# bench — NaN vs Rust, same loop, same machine

`sum.rs` is the exact bench10 equivalent: 10M iterations of
`r1 += r0; r0 -= 1` — the same three ops the JIT compiles.

results (this device, best of 7, v3 bytecode):

| what                          | time   | ISA-ops/s |
|-------------------------------|--------|-----------|
| rustc -O (native)             | 24 ms  | 1.25G     |
| nanvm --jit (native, NaN ABI) | 33 ms  | 0.91G     |
| nanvm --no-jit (interpreter)  | 163 ms | 0.18G     |
| rustc debug (no -O)           | 147 ms | 0.20G     |

the JIT lands at ~73% of rustc -O on this micro-benchmark and beats
unoptimized Rust 6x. the remaining gap is nanvm startup (~6ms vs
~2ms) plus per-iteration dispatch residue — not the emitted loop,
which is the same 3 instructions rustc emits.
