// Benchmark: naive recursive fibonacci. Same algorithm as `fib.oskl`.
public class fib {
  static long fib(long n) {
    return n < 2 ? n : fib(n - 1) + fib(n - 2);
  }

  public static void main(String[] args) {
    System.out.println("fib " + fib(30));
  }
}
