# The database API (`std.database`)

`std.database` is the standard, driver-based database layer. It is the Oskel
answer to JDBC: a program talks to `DriverManager`/`Connection`/`Statement`/
`ResultSet` and does not depend on the engine underneath. A **driver** is a
separate module that registers itself, so `import std.database.sqlite;` is what
makes `sqlite:` URLs work.

The API is pure Oskel over the portable primitive surface. It runs identically
on the development VM, under `oskel build` and on WebAssembly. Only a driver
may need a host: `std.database.sqlite` reaches SQLite3 through C declarations
and is therefore hosted-only.

```oskl
import std.database;
import std.database.sqlite;

fn main(): void {
  let conn = database.connect("sqlite::memory:");
  defer { conn.close(); }

  conn.exec("CREATE TABLE people (id INTEGER PRIMARY KEY, name TEXT NOT NULL)");
  conn.run("INSERT INTO people (name) VALUES (?)", "Ada");

  for row in conn.all("SELECT id, name FROM people") {
    print(row.id, row.name);
  }
}
```

The module can also be imported as `import std.database as db;` or
`import { connect, DbError } from std.database;`.

## Why a standard API

Before this module a program called `std.sqlite` directly. That wrapper is
good, but it is one engine: the call shape, the error handling and the value
mapping are SQLite's. A second engine would have meant a second, incompatible
API, and a program could not switch without a rewrite.

`std.database` fixes the contract once:

- the same `Connection`, `Statement` and `ResultSet` for every engine;
- one URL syntax (`scheme:...`), parsed by `std.url`;
- one error model (`DbError` with a SQLSTATE, a driver code and the operation);
- one transaction model (`begin`/`commit`/`rollback`, `transaction(body)`,
  autocommit and savepoints);
- one metadata model (`Connection.meta()`, `Statement.meta()`,
  `ResultSet.meta()`);
- one place for batching, generated keys and `try*` variants.

A driver implements a small set of **primitives**; the base classes own
everything else. That is why a new engine is a new module, not a new API.

## JDBC mapping

| JDBC | `std.database` |
|------|----------------|
| `DriverManager.getConnection(url)` | `connect(url)` / `tryConnect(url)` |
| `DriverManager.registerDriver` | `register(driver)` (a driver module does it on import) |
| `Driver` | `Driver` (`name`, `version`, `schemes`, `accepts`, `open`) |
| `Connection` | `Connection` |
| `PreparedStatement` | `Statement` (always prepared) |
| `Statement` | `Statement` |
| `ResultSet` | `ResultSet` (forward-only, read-only) |
| `ResultSet.next()` / `getX()` | `next()` / `get(nameOrIndex)` / `row()` |
| `Connection.setAutoCommit` | `setAutocommit` / `autocommit` |
| `Connection.commit` / `rollback` | `commit` / `rollback` |
| `Savepoint` | `savepoint` / `rollbackTo` / `releaseSavepoint` |
| `addBatch` / `executeBatch` | `addBatch` / `executeBatch` |
| `getGeneratedKeys` | `generatedKeys` |
| `SQLException` | `DbError` (raising) and `{ok, value, error}` (the `try*` forms) |
| `SQLState` | `DbError.sqlState`, `SQLSTATE_*` constants |

Deliberately absent from this first version: scrollable/updatable result sets,
a connection pool, asynchronous execution, `CallableStatement`, a `DataSource`
layer and `DatabaseMetaData`-style schema introspection (`getTables`/
`getColumns`); the connection and column metadata above are the introspection
this version offers. A driver may expose extra methods; the standard surface
stays the one above.

## Connecting

A database URL is a normal URL: `scheme:opaque`, or
`scheme://authority/path?query#fragment`. `std.database` parses it with
`std.url` and keeps the raw text for `meta()`.

```
sqlite::memory:
sqlite:///absolute/path.db
sqlite:///path.db?mode=ro
```

`parseUrl(text)` returns the components plus a `params` map built from the
query; `tryParseUrl(text)` returns `{ok, value, error}`. `redact(text)` replaces
the password with `***` for logs and `meta()`.

The driver is selected by the URL scheme. A scheme with no registered driver is
a `DbError` with `sqlState = "08001"` and a message that lists the registered
names.

```oskl
let outcome = database.tryConnect("postgres://localhost/app");
if (!outcome.ok) {
  print(outcome.error.message);   // "no driver for scheme 'postgres' (registered: sqlite)"
}
```

`connect(text, options...)` accepts at most one options map, merged over the
URL query (the map wins). The map is driver-specific; the SQLite driver reads
`path`, `flags`, `readOnly` and `mode`.

`withConnection(text, body)` opens, calls `body(conn)` and closes the
connection in a `defer`, including when the body raises:

```oskl
let count = database.withConnection("sqlite::memory:", (c) => {
  c.exec("CREATE TABLE t (n INTEGER)");
  c.run("INSERT INTO t VALUES (?)", 1);
  return c.all("SELECT COUNT(*) AS n FROM t")[0].n;
});
```

## Statements and parameters

A `Statement` is always prepared. Parameters are positional, written `?` (or
`?1`, `?2`) in SQLite and translated to the engine's spelling by a driver that
needs it.

```oskl
let stmt = conn.prepare("SELECT name FROM people WHERE id = ?");
defer { stmt.close(); }

stmt.bind([1]);          // fill every parameter, in order
stmt.set(0, 2);          // change one; the index is 0-based
stmt.clearBindings();    // set every parameter to NULL
stmt.reset();            // rewind the cursor, keep the bindings

while (stmt.step()) {
  print(stmt.row().name);
}
```

`bind` clears the previous bindings first, so a reused statement starts from a
known state. `set(index, value)` is **0-based**, like every other Oskel index.
`parameterCount()` says how many `?` the statement has; `set` past it is a
`22023` error.

The values a driver binds are the portable ones:

| Oskel value | SQL |
|-------------|-----|
| `nil` | `NULL` |
| `bool` | boolean (SQLite stores 0/1) |
| `int` | integer |
| `float` / `double` | real |
| `string` | text |
| array of `0..255` | blob |

A driver may accept more (a date as text, a decimal as text, a UUID as text)
and documents it. `std.database.sqlite` accepts exactly the table above; a map,
an `error` value or a class instance is a `42804` error.

`std.sql.bindNamed` turns named parameters into positional ones and returns the
`{sql, params}` map the API accepts directly:

```oskl
let q = sql.bindNamed("SELECT id FROM people WHERE name = :name", {":name": "Ada"});
let rows = conn.all(q);
```

A `{sql, params}` map may be passed to `query`, `all`, `run` and `exec`. Do not
also pass parameters after it.

### Convenience methods

| Call | Result |
|------|--------|
| `conn.query(sql, params...)` | a `ResultSet`; close it |
| `conn.all(sql, params...)` | an array of row maps (materialises and closes) |
| `conn.run(sql, params...)` | `{changes, lastInsertId}` |
| `conn.exec(sql, params...)` | the changed-row count (`run().changes`) |
| `conn.tryQuery` / `tryRun` | `{ok, value, error}` instead of raising |

`run` refuses a statement that returns rows (`0A000`, "use query()"), so a
mistake does not silently discard the cursor. `exec` is the DDL/UPDATE/DELETE
shortcut.

## Result sets

`ResultSet` is a forward-only cursor. `next()` advances and answers whether
there is a row; `row()` returns the current row as a map; `get(name)` and
`get(index)` read one column; `rows()` materialises the rest; `each(body)` calls
`body(row)` for every remaining row.

```oskl
let rs = conn.query("SELECT id, name FROM people ORDER BY id");
defer { rs.close(); }

print(rs.columns());      // ["id", "name"]
print(rs.meta());         // [{index: 0, name: "id", type: "integer"}, ...]

while (rs.next()) {
  print(rs.get("id"), rs.get(0), rs.row());
}
```

- `next()` after it has returned `false` keeps returning `false`; it does not
  step the engine again.
- `get(index)` is exact when the driver can address a column by position
  (SQLite can). With the default implementation a duplicate column name keeps
  the last value, because `row()` is a map.
- `row()` before `next()`, `get()` before `next()`, an unknown column and a
  closed cursor raise a `DbError`-style message.
- Closing the `Statement` closes the `ResultSet` it owns; closing the
  `Connection` closes its statements.

## Transactions

Autocommit is the default: every statement commits. `begin()` starts a
transaction, `commit()` ends it, `rollback()` discards it.

```oskl
conn.begin();
conn.run("INSERT INTO people (name) VALUES (?)", "Ada");
conn.commit();

conn.begin();
conn.run("INSERT INTO people (name) VALUES (?)", "Grace");
conn.rollback();          // Grace is gone
```

`transaction(body)` is the safe form: it begins, runs the body, commits on
success, rolls back on a raised error and re-raises it. It returns the body's
value.

```oskl
let id = conn.transaction(() => {
  let inserted = conn.run("INSERT INTO people (name) VALUES (?)", "Linus");
  return inserted.lastInsertId;
});
```

`setAutocommit(false)` starts a transaction; `setAutocommit(true)` commits the
current one. `autocommit()` and `inTransaction()` read the state. A nested
`begin()` is `25001`, not a savepoint; use `savepoint(name)` for nesting:

```oskl
conn.begin();
conn.savepoint("before");
conn.run("INSERT INTO people (name) VALUES (?)", "Temporary");
conn.rollbackTo("before");     // keep the transaction, drop the insert
conn.releaseSavepoint("before");
conn.commit();
```

`savepoint`/`rollbackTo`/`releaseSavepoint` quote the name as an identifier and
require an active transaction.

The isolation level is a hint the driver may refuse. SQLite supports only
`SERIALIZABLE`, so `setIsolation(READ_COMMITTED)` succeeds as a property but
`begin()` fails with `0A000` and a message saying so. `setIsolation` during a
transaction is `25001`.

## Batching and generated keys

```oskl
let stmt = conn.prepare("INSERT INTO people (name) VALUES (?)");
defer { stmt.close(); }

stmt.addBatch(["Ada"]);
stmt.addBatch(["Grace"]);
let results = stmt.executeBatch();   // [{changes: 1, lastInsertId: 1}, ...]
stmt.clearBatch();
```

`executeBatch` resets and rebinds before every entry, so the statement is
reusable afterwards. A failure raises and stops the batch; the entries already
run stay applied unless the caller wrapped the batch in a transaction.

`generatedKeys()` returns `[lastInsertId]` when the engine reports one, and `[]`
otherwise. It is a convenience for a single-row insert; a driver with richer
key support may expose more.

## Metadata

`Connection.meta()` returns a map that always contains `driver`, `url` (with the
password redacted), `autocommit`, `isolation`, `inTransaction` and `closed`, plus
the driver's own fields. The SQLite driver adds `serverVersion`,
`serverVersionNumber`, `path` and `readOnly`.

`Statement.meta()` and `ResultSet.meta()` return one entry per column:

```oskl
{index: 0, name: "id", type: "integer"}
```

`type` is one of the `TYPE_*` constants (`integer`, `real`, `text`, `blob`,
`boolean`, `timestamp`, `numeric`, `json`, `uuid`, `null`, `unknown`). It is a
hint: the value itself is still one of the Oskel types in the table above. A
driver that cannot know the declared type reports `TYPE_UNKNOWN`; SQLite reads
`sqlite3_column_decltype` and applies its affinity rules.

## Errors

A `DbError` carries:

| Field | Meaning |
|-------|---------|
| `message` | the engine's message, with the operation when it adds context |
| `code` | the driver's native code (SQLite's extended result code, for example) |
| `sqlState` | the ANSI/PostgreSQL five-character code (`SQLSTATE_*`) |
| `driver` | the driver name |
| `operation` | `connect`, `prepare`, `bind`, `step`, `row`, `commit`, ... |
| `retryable` | the driver's own hint (SQLITE_BUSY/LOCKED, serialization) |
| `cause` | the underlying error value, when there is one |

Predicates: `isConstraint()`, `isUniqueViolation()`, `isConnectionError()`,
`isRetryable()`, `isUnsupported()`. `toString()` renders
`driver: message (operation) [sqlState]`.

Every operation has two forms:

```oskl
// Raising: the message is the error's message. The code and SQLSTATE are on
// `lastError()`; a raised Oskel error does not carry them.
try {
  conn.run("INSERT INTO people (name) VALUES (?)", "Ada");
} catch (e) {
  print(conn.lastError().sqlState);   // "23505"
}

// Structured: no exception, the DbError is a value.
let outcome = conn.tryRun("INSERT INTO people (name) VALUES (?)", "Ada");
if (!outcome.ok) {
  print(outcome.error.sqlState, outcome.error.code);
}
```

Use the `try*` form when the failure is part of the flow (a duplicate, a
missing table, an optional migration); use the raising form when it is a bug.

The SQLSTATE constants are the PostgreSQL/ANSI spellings:
`SQLSTATE_GENERAL`, `SQLSTATE_CONNECTION_FAILED`, `SQLSTATE_CONNECTION_CLOSED`,
`SQLSTATE_FEATURE_NOT_SUPPORTED`, `SQLSTATE_UNIQUE_VIOLATION`,
`SQLSTATE_FOREIGN_KEY_VIOLATION`, `SQLSTATE_NOT_NULL_VIOLATION`,
`SQLSTATE_CHECK_VIOLATION`, `SQLSTATE_INVALID_CURSOR`,
`SQLSTATE_INVALID_TRANSACTION`, `SQLSTATE_ACTIVE_TRANSACTION`,
`SQLSTATE_READ_ONLY`, `SQLSTATE_SYNTAX`, `SQLSTATE_UNDEFINED_TABLE`,
`SQLSTATE_UNDEFINED_COLUMN`, `SQLSTATE_DATATYPE_MISMATCH`,
`SQLSTATE_INVALID_PARAMETER`, `SQLSTATE_SERIALIZATION_FAILURE`,
`SQLSTATE_DEADLOCK`, `SQLSTATE_DISK_FULL`, `SQLSTATE_PROGRAM_LIMIT`,
`SQLSTATE_IO_ERROR`, `SQLSTATE_CORRUPT`, and a few more. Compare against the
names, never the numbers.

## The SQLite driver (`std.database.sqlite`)

```oskl
import std.database;
import std.database.sqlite;

let conn = database.connect("sqlite::memory:");
```

Importing the module registers the driver under the `sqlite` scheme; there is
no explicit `register` call. The URL path is the database file, or `:memory:`
when it is empty. `sqlite:///absolute/path.db` uses three slashes (an empty
authority). Options:

| Option | Meaning |
|--------|---------|
| `path` | overrides the path from the URL |
| `flags` | the `sqlite3_open_v2` flags as an int |
| `readOnly` | `true` opens `SQLITE_OPEN_READONLY` |
| `mode` | `"ro"` opens `SQLITE_OPEN_READONLY` |

The driver enables SQLite's extended result codes on every connection and maps
them onto SQLSTATE:

| SQLite | SQLSTATE |
|--------|----------|
| `SQLITE_CONSTRAINT_UNIQUE` / `PRIMARYKEY` | `23505` |
| `SQLITE_CONSTRAINT_FOREIGNKEY` | `23503` |
| `SQLITE_CONSTRAINT_NOTNULL` | `23502` |
| `SQLITE_CONSTRAINT_CHECK` | `23514` |
| `SQLITE_CONSTRAINT` | `23000` |
| `SQLITE_BUSY` / `LOCKED` | `40001` (retryable) |
| `SQLITE_READONLY` | `25006` |
| `SQLITE_IOERR` | `58030` |
| `SQLITE_CORRUPT` | `XX001` |
| `SQLITE_FULL` | `53100` |
| `SQLITE_CANTOPEN` / `NOTADB` | `08001` |
| `SQLITE_TOOBIG` | `54000` |
| `SQLITE_MISMATCH` | `42804` |
| `SQLITE_AUTH` | `42501` |
| `SQLITE_RANGE` | `22023` |

A prepare failure is `SQLITE_ERROR` for both a syntax error and a missing
table, so the driver reads the message and reports `42601`, `42P01` or `42703`
when it can. Anything else is `HY000`.

The driver is **hosted**: `std.sqlite` declares the `sqlite3_*` symbols, so a
freestanding image or a WebAssembly module fails with exit 65 and a message
naming the symbol (`memcpy` or a `sqlite3_*` name), never a mis-compiled image.

`std.sqlite` itself is unchanged except for two additive helpers the driver
uses: `Statement.set(index, value)` (bind one position) and
`Statement.declType(index)` (the declared column type, or `nil` for an
expression). The lower-level `std.sqlite.Statement.set` is **1-based**
(SQLite's convention); the standard `std.database.Statement.set` is **0-based**.

## The PostgreSQL driver (`std.database.postgres`)

```oskl
import std.database;
import std.database.postgres;

let conn = database.connect("postgres://ada:secret@localhost/app");
```

Importing the module registers the driver under both `postgres` and
`postgresql`. The URL components become a libpq conninfo string:

| URL | libpq |
|-----|-------|
| `postgres://user:password@host:port/database` | `user`, `password`, `host`, `port`, `dbname` |
| `postgresql:///database` | `dbname` only (local socket, OS user) |
| `?sslmode=require&application_name=app` | the same keyword on the conninfo string |

Every query parameter and every key of the options map is passed through as a
libpq keyword, except `mode`, which is ignored so a URL shared with the SQLite
driver still parses. The options map wins over the URL, and `database` is
accepted as an alias of `dbname`. An invalid keyword is rejected before the
connection is opened. Credentials are percent-decoded, and `meta().url` is
redacted like every other driver's.

Statements accept `$1`, `$2` placeholders. A `?` or `?n` outside a string
literal or a comment is rewritten to `$n`, so the same SQL text works on
SQLite and PostgreSQL:

```oskl
conn.run("INSERT INTO people (name, age) VALUES (?, ?)", "Ada", 36);
conn.all("SELECT * FROM people WHERE id = $1", 7);
```

A statement that already contains a `$n` placeholder keeps its `?` characters
untouched, which is what lets the PostgreSQL JSONB `?` operator through:

```oskl
conn.all("SELECT $1::jsonb ? 'name' AS has", "{\"name\": \"Ada\"}");
```

Use one style per statement; a JSONB `?` in a statement with no `$n` is
indistinguishable from a parameter, so spell that statement with `$n` (or use
`jsonb_exists`).

The driver passes parameters as **unknown** types and lets the server infer
them from context. A parameter whose type the server cannot infer needs a cast:
`SELECT $1::int AS n`. This is what makes `WHERE date_col = $1` work with a
string argument.

Values map as follows:

| SQL type | Oskel value |
|----------|-------------|
| `boolean` | `bool` |
| `smallint`, `integer`, `bigint` | `int` |
| `real`, `double precision` | `double` |
| `bytea` | an array of bytes (0..255) |
| `numeric`, `date`, `time`, `timestamp`, `timestamptz`, `uuid`, `json`, `jsonb`, `text`, `varchar`, `char` | `string` |
| `NULL` | `nil` |

`numeric` stays a string so its precision is not lost; a date and a timestamp
stay the ISO text the server sent. `bytea` round-trips as an array of bytes,
including through a `?` parameter.

The server's SQLSTATE is the driver's `DbError.sqlState`; `DbError.code` is 0
because PostgreSQL has no numeric code. The detail, hint, constraint, schema,
table and column fields travel in `DbError.cause`, and `retryable` is true for
`40001`, `40P01`, `55P03`, `53300` and the `08` connection class. A duplicate
key is `23505`, so `isUniqueViolation()` works unchanged.

PostgreSQL has no last-insert id: `lastInsertId` is `nil` and `generatedKeys()`
is `[]`. Use `RETURNING` with `query()` to read a generated key. `COPY` is not
supported and is reported as a feature-not-supported error.

The driver is **hosted**: `std.internal.postgres_bindings` declares the `PQ*`
symbols, so a freestanding image or a WebAssembly module fails with exit 65 and
a message naming the symbol, never a mis-compiled image. The engine links libpq
when CMake finds it; a native binary needs
`oskel build --mode hosted --link-lib pq`. The binding module is generated from
`bindings/postgres/libpq_subset.h` with `bindgen`; regenerate it after editing
the header (`tests/postgres.bindgen` compares the two).

## Writing a driver

A driver is a module that:

1. imports `std.database as db`;
2. defines a `Driver` subclass whose `open(url, options)` returns
   `{ok, value: connection, error: nil}` or `{ok: false, value: nil, error:
   DbError}`;
3. defines a `Connection` subclass and a `Statement` subclass;
4. calls `db.register(driver())` at module load.

The base classes call these primitives. Each one is **total**: it never raises,
it returns `{ok, value, error}`. The base classes add the raising form, the
`try*` form, the error bookkeeping and the `ResultSet` wrapper.

### `Connection`

| Primitive | Returns |
|-----------|---------|
| `_prepare(sql)` | `{ok, value: Statement}` |
| `_begin(isolation)` | `{ok, value: nil}` |
| `_commit()` | `{ok, value: nil}` |
| `_rollback()` | `{ok, value: nil}` |
| `_close()` | `{ok, value: nil}` |
| `_meta()` | a map of driver fields (optional; defaults to `{}`) |

`_prepare` is called once per statement; it must not bind. `_close` must
finalise the statements the connection created (the SQLite driver keeps a list
and closes every one, because `sqlite3_close` refuses an open statement).

### `Statement`

| Primitive | Returns |
|-----------|---------|
| `_bindOne(index, value)` | `{ok, value: nil}`; `index` is 0-based |
| `_clearBindings()` | `{ok, value: nil}` |
| `_parameterCount()` | the number of parameters |
| `_columns()` | the column names, in order |
| `_meta()` | `[{index, name, type}]` |
| `_step()` | `{ok, value: bool}` (a row / no row) |
| `_row()` | `{ok, value: map}` |
| `_reset()` | `{ok, value: nil}` |
| `_finalize()` | `{ok, value: nil}` |
| `_changes()` | the changed-row count |
| `_lastInsertId()` | the generated key, or `nil` |
| `_value(index)` | optional; the exact value by position |

`_step` returning `false` means "no more rows", not an error. `_row` is called
only after `_step` returned `true`. `_value` defaults to reading `_row()` by
column name; a driver that can address a column exactly overrides it.

The `error` in a failed result should be a `db.DbError` with the driver's code,
the SQLSTATE and the operation. The base classes copy it into `lastError()` and
raise its message.

### `Driver`

`name()` is the registry key; `schemes()` is the list of URL schemes `accepts`
matches; `version()` is informational; `open(url, options)` builds the
connection. `accepts` may be overridden for a scheme that needs more than a
name match.

### Registration

`register` replaces an existing driver with the same `name`, so importing a
module twice is harmless. `unregister(name)` removes one; `drivers()` returns a
copy of the list; `find(url)` returns the driver for a parsed URL or `nil`.
Registration is a module-load operation, not a thread-safe hot path.

## Portability and builds

`std.database` is in the portable module set: `tests/native_build_database.oskl`
runs on the VM, as a freestanding image and as a WebAssembly module, with a
driver written in the test. The SQLite driver has its own gates:

| Test | What it proves |
|------|----------------|
| `tests/107_std_database.oskl` | the full API on the VM |
| `oskel.build_hosted_database` | the same file through `oskel build --mode hosted --link-lib sqlite3`, output identical to the VM |
| `oskel.build_database_freestanding` | exit 65 and a symbol-naming message on a freestanding target |
| `oskel.build_database_rejects_wasm` | the same refusal on WebAssembly |
| `tests/native_build_database.oskl` | the API over a fake driver on the VM, native and WASM |
| `tests/108_std_postgres.oskl` | the PostgreSQL driver on the VM, when `OSKEL_TEST_POSTGRES_URL` is set |
| `oskel.build_hosted_postgres` | the same file through `oskel build --mode hosted --link-lib pq`, output identical to the VM |
| `oskel.build_postgres_freestanding` | exit 65 and a symbol-naming message on a freestanding target |
| `oskel.build_postgres_rejects_wasm` | the same refusal on WebAssembly |
| `postgres.bindgen` | the checked-in binding module matches `bindings/postgres/libpq_subset.h` |

The PostgreSQL fixture is skipped when `OSKEL_TEST_POSTGRES_URL` is unset; CI
installs PostgreSQL on every matrix runner and sets the URL, so the test runs
there instead of skipping.

## Threading

A `Connection` is not thread-safe, like a JDBC connection. Use one connection
per worker; a `std.thread` worker that opens its own connection is fine. The
driver registry is intended for module load and for tests; do not register or
unregister concurrently with a `connect`.

## Limitations

- No connection pool, no asynchronous queries, no scrollable or updatable
  result sets, no `CallableStatement`, no `DataSource`.
- No type inference beyond the declared column type; a date is text unless a
  driver says otherwise.
- `std.database` is not a query builder; `std.sql` is the text half, and the
  two compose through `{sql, params}`.
