// Benchmark: build and use objects with methods. Same algorithm as
// `classes.oskl`; the methods are `impl` blocks on a plain struct.
struct Point {
    x: i64,
    y: i64,
}

impl Point {
    fn add(&self, o: &Point) -> Point {
        Point {
            x: self.x + o.x,
            y: self.y + o.y,
        }
    }

    fn dot(&self, o: &Point) -> i64 {
        self.x * o.x + self.y * o.y
    }

    fn shift(&mut self, dx: i64) {
        self.x += dx;
    }
}

fn main() {
    let n: i64 = 200_000;
    let mut p = Point { x: 1, y: 2 };
    let q = Point { x: 3, y: 5 };
    let mut acc: i64 = 0;
    for _ in 0..n {
        let r = p.add(&q);
        acc += r.dot(&p);
        p.shift(1);
    }
    println!("classes {} {}", acc, n);
}
