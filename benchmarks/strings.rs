// Benchmark: build n short strings, join them with a comma, split them back and
// sum their lengths. Same algorithm as `strings.oskl`.
fn main() {
    let n = 20_000;
    let mut parts: Vec<String> = Vec::new();
    for i in 0..n {
        parts.push(format!("item-{}", i));
    }

    let text = parts.join(",");
    let words: Vec<&str> = text.split(',').collect();
    let mut chars = 0usize;
    for w in &words {
        chars += w.len();
    }
    println!("strings {} {} {}", text.len(), words.len(), chars);
}
