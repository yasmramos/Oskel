// Benchmark: naive recursive fibonacci. Same algorithm as `fib.oskl`.
fn fib(n: i64) -> i64 {
    if n < 2 {
        n
    } else {
        fib(n - 1) + fib(n - 2)
    }
}

fn main() {
    println!("fib {}", fib(30));
}
