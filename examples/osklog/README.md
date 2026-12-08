# osklog — query JSON, CSV and text logs from the terminal

`osklog` is a small, fast log processor: filter with a regular expression,
query structured fields with `--where`, project with `--select`, and summarize
with `--stats`. It reads files, directories, glob patterns or standard input,
detects JSON lines, JSON documents, CSV and plain text, and prints a colored
table, JSON lines, CSV or the original line.

It is a complete Oskel project, not a snippet. It builds to a single static
executable with no runtime dependency, which is the deployment story Oskel
targets: copy one file to a server and run it.

```sh
cd examples/osklog
oskelp build
./target/osklog samples/access.log
```

```
time                  level  status  latency_ms  method  path      msg
--------------------  -----  ------  ----------  ------  --------  ---------
2026-12-08T10:00:00Z  info   200     12.5        GET     /         ok
2026-12-08T10:00:01Z  info   200     8.2         GET     /health   ok
2026-12-08T10:00:02Z  warn   404     3.1         GET     /missing  not found
...
```

`status` is colored by class (2xx green, 4xx red/yellow, 5xx bold red) and
`level` by severity. `--no-color` turns that off; the color is only in table
output, so a pipe is never polluted.

## Build

The project is an `oskelp` package:

```sh
oskelp build          # -> target/osklog
oskelp test           # unit tests for the scanner, the query parser and the stats
oskelp run -- --help  # the development VM
```

`target/osklog` is a self-contained image on Linux: `ldd` reports *not a dynamic
executable*, and the file is about 1.5 MB. To build it directly, or to
cross-compile:

```sh
# Linux, freestanding (the default on Linux)
OSKEL_MODULE_ROOT=src oskel build src/osklog/main.oskl -o osklog

# Windows PE, using Oskel's own linker: no C toolchain and no runtime DLLs
OSKEL_MODULE_ROOT=src oskel build --target windows-x64 --mode hosted --linker own \
  src/osklog/main.oskl -o osklog.exe

# macOS x86-64, using the own linker
OSKEL_MODULE_ROOT=src oskel build --target macos-x64 --mode hosted --linker own \
  src/osklog/main.oskl -o osklog
```

`--linker own` is the part that makes the cross build a single command: the
Oskel linker writes the ELF/PE/Mach-O image itself instead of invoking `cc` or
`cl`. A hosted image is still a *single file* with no Oskel runtime; it links
the platform C library, which every target already has. On Linux the
freestanding default links nothing at all.

## Usage

```sh
# All records, as a table
osklog samples/access.log

# Only server errors, as JSON lines
osklog --json -w 'status>=500' samples/access.log

# A regex over the source line, with a projection
osklog -e 'timeout|unavailable' -s time,level,msg samples/access.log

# A numeric summary, in table, JSON or CSV form
osklog --stats latency_ms samples/access.log
osklog --stats latency_ms --json samples/access.log
osklog --stats latency_ms --csv samples/access.log

# CSV input, a text log, standard input and a glob
osklog -w 'level=error' samples/access.csv
osklog -e 'ERROR|WARN' samples/app.log
cat samples/access.log | osklog -c -w 'level=error'
osklog -c 'samples/*.log'

# Stop early, count, or print the original lines
osklog -n 5 samples/access.log
osklog -c -w 'status>=400' samples/access.log
osklog -o raw -w 'status>=500' samples/access.log
```

### Options

| Option | Meaning |
| --- | --- |
| `-e`, `--regex <re>` | Keep records whose source line matches a regular expression. |
| `-w`, `--where <cond>` | Keep records where `FIELD OP VALUE`; repeatable. |
| `-s`, `--select <cols>` | Comma-separated fields to print; repeatable. |
| `--stats <field>` | Summarize a numeric field: count, mean, median, stddev, min, max, p95, p99. |
| `-f`, `--format <name>` | `auto`, `json`, `json-doc`, `json-array`, `csv` or `text`. |
| `-o`, `--output <name>` | `table`, `json`, `csv` or `raw`. |
| `--delimiter <char>` | CSV delimiter (one character). |
| `-n`, `--limit <n>` | Stop after `n` matches; `0` means no limit. |
| `-c`, `--count` | Print only the number of matching records. |
| `--json`, `--csv` | Shorthands for `--output json` and `--output csv`. |
| `--no-color` | Disable ANSI colors in table output. |
| `--no-header` | Treat CSV input as having no header row. |

`--where` accepts `=`, `==`, `!=`, `>`, `>=`, `<`, `<=`, `~` (regular
expression) and `contains`. The value is parsed as JSON when it can be, so
`status>=500` compares numbers and `level=error` compares text; a value that is
not JSON (`level=err*`) is the literal text. `--where` conditions combine with
`AND`.

A field is a top-level name (`status`) or a dotted path (`request.status`). A
missing field is `nil` and does not match a comparison.

## How it works

| Module | Responsibility |
| --- | --- |
| `src/osklog/main.oskl` | The `std.cli` specification and the per-row query pipeline. |
| `src/osklog/input.oskl` | Path/glob expansion, standard input, format detection and the 64 KiB line walker. |
| `src/osklog/jsonl.oskl` | A field scanner for JSON lines: it reads only the queried fields, not the whole object. |
| `src/osklog/query.oskl` | The `--where` parser and the comparison rules. |
| `src/osklog/render.oskl` | Table, JSON, CSV and the `--stats` card. |
| `src/osklog/model.oskl` | Field access, numeric coercion and row-aware accessors. |

The standard library does the rest: `std.cli` for the command line, `std.regex`
for `--regex` and `~`, `std.json` for JSON documents and for decoding a small
value, `std.csv` for CSV, `std.stats` for mean/stddev, `std.glob` and
`std.fs.dir` for patterns, `std.fs.File` for the chunked reader, `std.terminal`
for the colors and `std.sys` for the exit code.

A JSON-lines stream is the common case and the one that is optimized: the
scanner jumps to the requested key with `indexOf`, scans the value, and parses
an integer or a double with a builtin conversion. A whole-object map is built
only for a JSON document or a CSV row. That is why `--count`, `--json` and
`--csv` walk a stream in 64 KiB chunks instead of parsing every record into a
map first.

## Benchmarks

Measured on Linux x86-64 (4 vCPU), Python 3.13, Node 24, jq 1.7. Each row is the
same query: count the records whose `status` is at least 500.

### Startup (median of 30 runs)

| Command | Time |
| --- | ---: |
| `osklog --help` | **0.47 ms** |
| `jq --version` | 1.36 ms |
| `python3 -c pass` | 12.14 ms |
| `node -e ''` | 24.65 ms |

### 1 000 records (10.2 ms end to end)

| Tool | Time |
| --- | ---: |
| `jq ... \| wc -l` | 6.0 ms |
| **`osklog`** | **10.2 ms** |
| `python3` script | 22.9 ms |
| `node` script | 27.5 ms |

At this size jq wins: its C parser reads the whole record in one pass, while
`osklog` pays a per-field scan. `osklog` is still about twice as fast as the
Python and Node scripts end to end, because the static image starts in under a
millisecond and the interpreters do not.

### 1 000 000 records / 117 MB

| Tool | Time | Peak RSS |
| --- | ---: | ---: |
| `node` script | 0.90 s | 287 MB |
| `jq ... \| wc -l` | 2.11 s | 11 MB |
| `python3` script | 2.31 s | 11 MB |
| **`osklog`** | **9.46 s** | **1.05 GB** |

The throughput result is honest: CPython's `json.loads` and V8's `JSON.parse`
are C/C++ parsers, and a pure-Oskel scanner is about 4.1x slower than CPython on
a stream this large. The AOT arena is a bump allocator, so it does not reclaim
the per-line strings; the peak RSS grows with the stream. The VM uses the cycle
collector and stays near 11 MB, at the cost of speed.

`std.mem.scoped` bounds that where a line's values do not outlive it -- a block
hands back everything it allocated in one store:

```oskel
let size = mem.scoped(() => len(json.stringify(record)));
```

This program cannot use it as it stands: its per-line work runs in a callback
that writes `ctx`, and `--json`/`--csv` accumulate the emitted rows there, so
the scope would free the output. Only the counting paths could take one, which
needs a second handler. The engine-side fix -- an implicit mark around a loop
body whose allocations provably stay inside it -- is tracked in
`docs/BACKLOG.md` §6 item 49.

The deployment result is the one that matters for a CLI: a 1.5 MB static file
that starts in under a millisecond, versus a 38 MB Python installation or a
Node runtime that takes 24 ms to print nothing. Copy `target/osklog` to a
container and it runs; there is no interpreter, no `node_modules`, no virtual
environment.

## Tests

```sh
oskelp test
```

The suite covers the line splitter, dotted field access, numeric string
comparison, the `--where` parser (including a malformed condition), regex
conditions, column flattening, format detection (JSON lines, JSON array, CSV and
text) and the number formatting of the stats card. `oskelp test` runs each
`@Test` in its own process, so a panic in one case does not hide its siblings.
