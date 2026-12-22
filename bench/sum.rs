// sum.rs - the exact bench10 equivalent: 10M iterations of
// r1 += r0; r0 -= 1 — the same three ops the NaN JIT compiles
fn main() {
    let mut r0: i64 = 10_000_000;
    let mut r1: i64 = 0;
    let r2: i64 = 1;
    while r0 != 0 {
        r1 += r0;
        r0 -= r2;
    }
    println!("{}", r1);
}
