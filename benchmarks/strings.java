// Benchmark: build n short strings, join them with a comma, split them back and
// sum their lengths. Same algorithm as `strings.oskl`; the split is written by
// hand so the row does not pay for a regular expression.
public class strings {
  public static void main(String[] args) {
    final int n = 20000;
    StringBuilder joined = new StringBuilder();
    for (int i = 0; i < n; i++) {
      if (i > 0) {
        joined.append(',');
      }
      joined.append("item-").append(i);
    }
    String text = joined.toString();

    long words = 0;
    long chars = 0;
    int start = 0;
    for (int i = 0; i <= text.length(); i++) {
      if (i == text.length() || text.charAt(i) == ',') {
        words++;
        chars += i - start;
        start = i + 1;
      }
    }
    System.out.println("strings " + text.length() + " " + words + " " + chars);
  }
}
