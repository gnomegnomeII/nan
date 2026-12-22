# The NaN ABI — v1

The NaN ABI is the calling convention between JIT-compiled NaN code
and the rest of the VM. It is **not** the C ABI: no SysV register
roles, no Windows fastcall, no red zone, no argument classification.
The one point of contact with the host is the moment `nan_jit_run`
calls into compiled code — everything inside follows these rules,
and the single obligation we accept is restoring the registers the
*host* ABI calls callee-saved, because the JIT lives in its process.

## Registers

NaN has 16 registers (`r0..r15`), 64-bit. The native mapping is
backend-specific and fixed at compile time:

### aarch64

| NaN    | native | notes                          |
|--------|--------|--------------------------------|
| r0..r15| x0..x15| live in CPU regs for the trace |

Reserved by the implementation: `x16/x17` (scratch), `x28` (context).
The x28 clobber is saved into the context and restored at exit.

### x86-64

| NaN    | native | notes                          |
|--------|--------|--------------------------------|
| r0..r11| rbx, rax, rdx, rsi, r8..r15 | live in CPU regs |
| r12..r15| context slots | traces touching them refuse to compile (for now) |

Reserved by the implementation: `rdi` (context), `rbp` (memory base),
`rcx` (address scratch), `rsp`.

## Calling

A compiled trace takes **one argument**: the context pointer
(backend ARG register). The context carries the register file, the
memory base, limits, and the bail pc slot.

Returns: **exit pc in the RETURN register** (`x0` / `rax`). Bit 63 of
the return value is the **bail flag**: set means "the native code hit
something it refuses to touch — the bail pc is in the context and the
interpreter finishes that instruction itself".

## Memory

One flat word-addressed space, shared with the code (von Neumann).
Compiled traces access it with the ABI BASE register plus scaled
index, guarded to `[code_end, mmio_base)` — anything else bails.

## Preserved state

NaN's ABI is strictly the guest: compiled traces may clobber every
caller-saved register of the host ABI and must restore the
callee-saved set. Violations manifest as the process aborting in
`free()` with "pointer tag truncated" on MTE/TBI systems — ask us how
we know.
