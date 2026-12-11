#!/usr/bin/env python3
"""Benchmark regression check for the development engine.

Every program in `benchmarks/` is run through `oskel` a few times; the median
wall-clock time and the program's own output are recorded. A later run compares
against a baseline file:

  * the output must be identical (a faster program that prints something else
    is a divergence, not a win);
  * the median time must stay within `--max-regression` percent of the baseline.

Times are machine-specific, so the baseline is generated on the machine that
runs the check and the CTest entry is off by default:

    python3 tests/bench_regression.py --oskel build/oskel \\
        --baseline tests/bench/baseline.json --write-baseline
    cmake -S . -B build -DOSKEL_BENCH_REGRESSION=ON
    ctest -R oskel.bench_regression -V

`--only <substring>` narrows the set, and `--reps` sets the sample count.
"""

import argparse
import json
import statistics
import subprocess
import sys
import time
from pathlib import Path


def benchmark_files(root, only):
    files = sorted((root / "benchmarks").glob("*.oskl"))
    if only:
        files = [path for path in files if only in path.name]
    return files


def measure(oskel, path, reps, timeout):
    samples = []
    output = None
    for _ in range(reps):
        start = time.perf_counter()
        completed = subprocess.run([oskel, str(path)], capture_output=True, text=True, timeout=timeout)
        elapsed = time.perf_counter() - start
        if completed.returncode != 0:
            raise SystemExit(f"{path}: exit {completed.returncode}\n{completed.stderr}")
        samples.append(elapsed)
        if output is None:
            output = completed.stdout
        elif completed.stdout != output:
            raise SystemExit(f"{path}: output changed between runs")
    return statistics.median(samples), output


def main(argv):
    parser = argparse.ArgumentParser(description="Compare benchmark timings with a baseline.")
    parser.add_argument("--oskel", required=True, help="path to the oskel executable")
    parser.add_argument("--baseline", required=True, help="baseline JSON file")
    parser.add_argument("--max-regression", type=float, default=25.0,
                        help="allowed slowdown in percent (default 25)")
    parser.add_argument("--reps", type=int, default=3, help="samples per benchmark (median)")
    parser.add_argument("--timeout", type=float, default=120.0, help="per-run timeout in seconds")
    parser.add_argument("--only", default=None, help="run benchmarks whose name contains this")
    parser.add_argument("--write-baseline", action="store_true",
                        help="record the current timings as the baseline")
    parser.add_argument("--root", default=".", help="repository root (default: the working directory)")
    args = parser.parse_args(argv)

    root = Path(args.root).resolve()
    oskel = str(Path(args.oskel).resolve())
    baseline_path = Path(args.baseline)
    files = benchmark_files(root, args.only)
    if not files:
        raise SystemExit("no benchmarks matched")

    baseline = {}
    if baseline_path.exists() and not args.write_baseline:
        baseline = json.loads(baseline_path.read_text())

    failures = 0
    rows = []
    updated = {}
    for path in files:
        name = path.stem
        seconds, output = measure(oskel, path, args.reps, args.timeout)
        updated[name] = {"seconds": seconds, "output": output}
        reference = baseline.get(name)
        if args.write_baseline or reference is None:
            rows.append((name, seconds, None, "recorded" if args.write_baseline else "new"))
            if reference is None and not args.write_baseline:
                failures += 1
            continue
        if output != reference["output"]:
            rows.append((name, seconds, reference["seconds"], "output differs"))
            failures += 1
            continue
        allowed = reference["seconds"] * (1.0 + args.max_regression / 100.0)
        if seconds > allowed:
            rows.append((name, seconds, reference["seconds"], "regressed"))
            failures += 1
        else:
            rows.append((name, seconds, reference["seconds"], "ok"))

    print(f"{'benchmark':24} {'now (s)':>9} {'base (s)':>9}  status")
    for name, seconds, reference, status in rows:
        base = "-" if reference is None else f"{reference:.3f}"
        print(f"{name:24} {seconds:9.3f} {base:>9}  {status}")

    if args.write_baseline:
        baseline_path.parent.mkdir(parents=True, exist_ok=True)
        baseline_path.write_text(json.dumps(updated, indent=2, sort_keys=True) + "\n")
        print(f"baseline written to {baseline_path}")
        return 0

    if failures:
        print(f"{failures} benchmark(s) failed", file=sys.stderr)
        return 1
    print("benchmarks within tolerance")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
