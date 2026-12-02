// Benchmark: a 20 000 000-iteration integer loop. Same algorithm as
// `arith.oskl`; `-O` may fold the sum into a closed form, as the C reference
// can.
fn main() {
    let mut s: i64 = 0;
    let mut i: i64 = 0;
    while i < 20_000_000 {
        s = s + i * 2;
        i += 1;
    }
    println!("arith {}", s);
}
