// Benchmark: a 20 000 000-iteration integer loop. Same algorithm as
// `arith.oskl`.
public class arith {
  public static void main(String[] args) {
    long s = 0;
    for (long i = 0; i < 20000000; i++) {
      s = s + i * 2;
    }
    System.out.println("arith " + s);
  }
}
