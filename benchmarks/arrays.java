// Benchmark: append n integers to an array, then sum them. Same algorithm as
// `arrays.oskl`; the array doubles its capacity, as the C reference does by hand.
public class arrays {
  public static void main(String[] args) {
    final int n = 200000;
    long[] xs = new long[16];
    int len = 0;
    for (int i = 0; i < n; i++) {
      if (len == xs.length) {
        long[] grown = new long[xs.length * 2];
        System.arraycopy(xs, 0, grown, 0, len);
        xs = grown;
      }
      xs[len++] = i;
    }
    long sum = 0;
    for (int i = 0; i < len; i++) {
      sum += xs[i];
    }
    System.out.println("arrays " + sum + " " + len);
  }
}
