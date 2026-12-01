// Benchmark: append n integers to an array, then sum them. Same algorithm as
// `arrays.oskl`; `Vec` doubles its capacity, as the C reference does by hand.
fn main() {
    let n: i64 = 200_000;
    let mut xs: Vec<i64> = Vec::new();
    for i in 0..n {
        xs.push(i);
    }
    let mut sum: i64 = 0;
    for x in &xs {
        sum += x;
    }
    println!("arrays {} {}", sum, xs.len());
}
