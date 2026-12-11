# SQL text

`std.sql` is the *text* half of SQL: it lexes a statement, splits a script into
statements, quotes identifiers and literals, numbers placeholders, turns named
parameters into positional ones, builds statements from a fluent chain or from
an options map, and normalises the whitespace of a statement.
It opens no database and imports no driver, so it is part of the portable
surface and runs on the VM, in a native image and on WebAssembly.

The driver is a separate module. `std.database` is the standard driver layer
([Database](database.md)); `std.database.sqlite` is its SQLite driver, and the
lower-level `std.sqlite` opens the connection, prepares the statements and binds
the values. `std.sql` builds the text and the parameter array that go into it:

```oskl
import std.sql;
import std.sqlite;

let db = sqlite.Database(":memory:");
db.exec("CREATE TABLE people (id INTEGER PRIMARY KEY, name TEXT)");

let q = sql.bindNamed(
  "INSERT INTO people (name) VALUES (:name)",
  {":name": "Ada"});
let stmt = db.prepare(q.sql);
stmt.bind(q.params);
stmt.step();
stmt.finalize();

for row in db.query("SELECT id, name FROM people") {
  print(row.id, row.name);
}
db.close();
```

A script runs one statement at a time:

```oskl
for statement in sql.splitStatements(script) {
  db.exec(statement);
}
```

## Dialect

The dialect is SQLite's, because that is the driver in this tree.

| Construct | Accepted form |
| --- | --- |
| String | `'it''s'`; a doubled quote is one quote. |
| Quoted identifier | `"a""b"`, `` `a``b` `` and `[a b]`. The bracket form has no escape, as in SQLite. |
| Line comment | `--` to the end of the line. |
| Block comment | `/* ... */`, not nested. |
| Number | `1`, `1.5`, `.5`, `1.`, `1e3`, `1.5e-2`, `0x1F`. |
| Parameter | `?`, `?12`, `:name`, `@name`, `$name`. |
| Operator | `+ - * / % = == != <> < <= > >= & | ~ ! << >> || -> ->>`. |
| Punctuation | `( ) , ; .` |

The Tcl-style `$name(...)` parameter form is not supported. An unterminated
block comment is an error here, although SQLite quietly treats it as a comment
that runs to the end of the input: a truncated script is a bug the caller wants
to see.

## Tokens

`tokenize(text)` returns one map per token:

```oskl
{
  kind: "word",       // word | number | string | identifier | parameter |
                      // operator | punctuation | comment
  text: "select",     // the exact source slice
  value: "select",    // the decoded text: a string's content, a quoted
                      // identifier's name, a parameter's name without its
                      // sigil; `text` for every other kind
  start: 0,           // code-point offset, inclusive
  end: 6,             // code-point offset, exclusive
  line: 1,            // 1-based, at `start`
  column: 1,          // 1-based, at `start`
}
```

`start`/`end` are code-point offsets, the unit `len` and `s[i]` use, and
`line`/`column` count code points too, so a tab is one column. Comments are
tokens: `splitStatements` keeps them and `bindNamed` ignores their content.
Whitespace produces no token.

| Function | Description |
| --- | --- |
| `tokenize(text)` | The tokens; raises on a malformed statement. |
| `tryTokenize(text)` | `{ok, value, error}` instead of raising. |
| `isValid(text)` | True when the text is lexically valid and every `?N` is in range. |

## Statement splitting

`splitStatements(text)` splits on the `;` separators that are **not** inside a
string, a quoted identifier or a comment. A segment with no statement (only
whitespace or comments) is dropped, and each returned statement keeps the
comments and the formatting it had.

```oskl
splitStatements("select ';'; select 2;")  // ["select ';'", "select 2"]
splitStatements("/* only */")             // []
splitStatements("-- a; b\nselect 1")      // ["-- a; b\nselect 1"]
```

## Quoting

| Function | Result |
| --- | --- |
| `quoteIdent(name)` | `"people"`, with an embedded `"` doubled. An empty identifier is an error. |
| `quoteQualified(parts)` | `["main", "people"]` becomes `"main"."people"`. A dot inside a part stays inside its quotes. |
| `quoteLiteral(text)` | `'it''s'`, with an embedded `'` doubled. |
| `quoteValue(value)` | `NULL`, `1`, `0`, `1.5`, `'text'` or `X'00ff'`. |

`quoteValue` maps `nil` to `NULL`, a `bool` to `1`/`0`, an `int` to its decimal
form, a `double`/`float` to a REAL literal (`1.0` keeps its `.0`, so SQLite
stores it as a REAL and not as an INTEGER), a `string` to a literal and an
array of bytes (`0..255`) to a hexadecimal BLOB. A non-finite number has no SQL
literal and is an error, and so is any other type.

A value that should be data in a statement is better bound as a parameter.
`quoteValue` is for the places a placeholder cannot reach, such as a DDL
default.

An embedded NUL is rejected by the tokenizer and by every quoting function,
because the driver receives the text as a NUL-terminated C string and would
silently operate on the truncated text.

## Qualified names

| Function | Result |
| --- | --- |
| `splitQualified(name)` | `main.people` becomes `["main", "people"]`; `"a.b"` stays `["a.b"]`. |
| `quoteName(name)` | `main.people` becomes `"main"."people"`; `"a.b"` becomes `"a.b"`. |

A dot inside a quoted part stays inside that identifier, so a table whose name
contains a dot is written `"a.b"` and not `a.b`. The parts are returned without
their quotes. `splitQualified` accepts the three quoted forms (`"..."`,
`` `...` ``, `[...]`) and rejects anything that is not a dotted sequence of
names.

## Placeholders

| Function | Result |
| --- | --- |
| `placeholder(index)` | `?1`; the index starts at 1. |
| `placeholders(count)` | `?1, ?2, ?3`; zero is the empty string. |
| `parameterCount(text)` | The highest index SQLite would assign. |

`parameterCount` follows SQLite's numbering: an anonymous `?` takes the next
index, `?N` fixes N, and a named parameter reuses the index of the same name.
The sigil is part of the name, so `:id` and `@id` are different parameters.
`?N` must be between 1 and 250000, SQLite's own limit.

## Named parameters

`bindNamed(text, values)` rewrites every parameter to an explicit `?N` and
returns `{sql, params}`, where `params[i]` is the value of `?N` with
`N = i + 1`:

```oskl
let q = bindNamed(
  "select id, name from people where id = :id and age > :age",
  {":id": 7, ":age": 18});
q.sql      // "select id, name from people where id = ?1 and age > ?2"
q.params   // [7, 18]
```

The key is the placeholder exactly as it is written, sigil included
(`{":id": 1}`, `{"?5": 2}`). A repeated name shares its slot. An anonymous `?`
has no key and is an error; use `?1`, `?2`, ... instead. A `?N` creates slots
1..N, so a slot the text never mentions is taken from `values` by its own key
(`{"?2": 2}`), and a slot with neither a token nor a key is an error. Keys that
the statement does not use are ignored, so one map can serve several
statements.

| Function | Description |
| --- | --- |
| `bindNamed(text, values)` | `{sql, params}`; raises on a missing value. |
| `tryBindNamed(text, values)` | `{ok, value, error}` instead of raising. |

## The builder

`table(name)` starts a statement, and every method returns the builder, so the
code reads as the SQL it writes:

```oskl
import std.sql;

let q = table("people")
  .select("id", "name")
  .where("active").eq(true)
  .where("age").ge(18)
  .or("role").eq("admin")
  .orderDesc("name")
  .limit(10)
  .build();

q.sql     // SELECT "id", "name" FROM "people"
          //   WHERE (("active" = ?1 AND "age" >= ?2) OR "role" = ?3)
          //   ORDER BY "name" DESC LIMIT 10
q.params  // [true, 18, "admin"]
```

`build()` answers `{sql, params}`, the same shape the map layer returns and the
driver binds. A table is a prototype: every verb copies it, so one `table()`
starts several statements and `build()` never changes what the caller named.

### Verbs

| Method | Statement |
| --- | --- |
| `.select(column, ...)` | `SELECT`; a column is a name, `"*"`, `{sql, as}` or a CASE map. |
| `.insert(row)` | One `INSERT`; the map's insertion order is the column order. |
| `.insertMany(columns, rows)` | One `VALUES` tuple per row. |
| `.insertFrom(query)` | `INSERT INTO t SELECT ...`; the query may be a builder or a built statement. |
| `.upsert(row, conflict)` | `INSERT ... ON CONFLICT (...) DO UPDATE`; `.updateColumns([...])` narrows the update list, and `.doNothing()` replaces the update with `DO NOTHING`. |
| `.update(set)` | `UPDATE ... SET`. |
| `.delete()` | `DELETE FROM`. |

A column argument is variadic: `select("id")`, `select("id", "name")` and
`select(["id", "name"])` all mean the same thing, so an array built elsewhere
can be passed as one argument. `select()` and `groupBy()` with no argument are
errors -- pass `"*"` for every column -- and `returning("*")` keeps the whole
row.

### Conditions

`where(column)`, `and(column)` and `or(column)` start a condition on a column;
the terminal method finishes it and returns the builder:

| Terminal | SQL |
| --- | --- |
| `.eq(v)` `.ne(v)` `.lt(v)` `.le(v)` `.gt(v)` `.ge(v)` | `=`, `<>`, `<`, `<=`, `>`, `>=` |
| `.like(v)` `.notLike(v)` | `LIKE`, `NOT LIKE` |
| `.inList([...])` `.notInList([...])` | `IN (...)`, `NOT IN (...)` |
| `.inQuery(q)` `.notInQuery(q)` | `IN (SELECT ...)`, `NOT IN (SELECT ...)` |
| `.between(low, high)` | `BETWEEN ... AND ...` |
| `.isNull()` `.notNull()` | `IS NULL`, `IS NOT NULL` |
| `.eqColumn(other)` `.neColumn(other)` | a column against a column |

Conditions join with `AND`; `or(column)` joins with `OR` and groups with the
condition immediately before it, so the precedence is visible in the SQL:

```oskl
table("t").select("id").where("a").eq(1).where("b").eq(2).or("c").eq(3)
// WHERE (("a" = ?1 AND "b" = ?2) OR "c" = ?3)
```

`whereRaw(sql)`, `whereExists(query)` and `whereNotExists(query)` cover the
shapes with no column on the left. A condition that is started and not finished
is an error: `.where("x").build()` reports that it needs a comparison.

`whereExpr(sql)`, `andExpr(sql)`, `orExpr(sql)`, `havingExpr(sql)` and
`onExpr(sql)` start a condition whose left side is an expression, so the value
is still bound instead of being written into the text:

```oskl
table("people").select("id").whereExpr("lower(name)").eq("ada");
// WHERE lower(name) = ?1                     → ["ada"]

table("people").select("id").where("active").eq(true)
  .andExpr("date(at)").eq("2026-01-01");
// WHERE ("active" = ?1 AND date(at) = ?2)     → [true, "2026-01-01"]

table("people").select("role", {sql: "count(*)"}).groupBy("role")
  .havingExpr("count(*)").gt(3);
// GROUP BY "role" HAVING count(*) > ?1        → [3]

case_("size").whenExpr("length(name)").gt(3).then("long").otherwise("short");
// CASE WHEN length(name) > ?1 THEN ?2 ELSE ?3 END AS "size"
```

The expression is emitted as it stands, so it is the caller's text -- the
module neither parses nor quotes it. Every terminal works on it (`eq`, `in`,
`between`, `isNull`, `eqColumn`, ...), and the map layer spells the same
condition `{op: "eq", expr: "lower(name)", value: "ada"}`.

### A CASE column

`case_(alias)` builds a searched `CASE` for the column list: `when(column)`
starts a branch, `then(value)` closes it and `otherwise(value)` is the `ELSE`:

```oskl
table("people").select("id",
  case_("group")
    .when("age").lt(18).then("minor")
    .when("age").ge(65).then("senior")
    .otherwise("adult")
    .build()).build();
// SELECT "id", CASE WHEN "age" < ?1 THEN ?2 WHEN "age" >= ?3 THEN ?4
//   ELSE ?5 END AS "group" FROM "people"
//   → [18, "minor", 65, "senior", "adult"]
```

`whenRaw(sql)`, `whenExists(query)` and `whenNotExists(query)` cover a branch
with no column on the left, and an empty alias leaves the column unnamed. A
branch left without its `then` is an error, so a half-written `CASE` cannot
reach the SQL.

### Joins

The kind is the method name, and `on(column)` starts a condition on the join it
follows:

```oskl
table("people").alias("p").select("p.id", "o.total")
  .leftJoin("orders", "o").on("o.person_id").eqColumn("p.id")
// SELECT "p"."id", "o"."total" FROM "people" AS "p"
//   LEFT JOIN "orders" AS "o" ON "o"."person_id" = "p"."id"
```

`innerJoin`, `leftJoin`, `rightJoin`, `fullJoin` and `crossJoin` take
`(table, alias)`; `crossJoin` takes no `on`. Two `on` calls join with `AND`.

### The rest of the clauses

| Method | Clause |
| --- | --- |
| `.alias(name)` | `AS name` on the table. |
| `.distinct()` | `SELECT DISTINCT`. |
| `.groupBy(column, ...)` | `GROUP BY ...`; an entry is a name, `{sql}` or a CASE. |
| `.having(column)` / `.havingOr(column)` | A condition on the grouped rows. |
| `.havingRaw(sql)` | `HAVING <sql>`, for an aggregate no column names. |
| `.orderBy(entry, "asc" or "desc")`, `.orderAsc(entry)`, `.orderDesc(entry)` | `ORDER BY ...`; an entry is a column name, a `{sql}` expression or a `case_()` column. |
| `.limit(n)`, `.offset(n)` | `LIMIT n`, `OFFSET n` |
| `.with(name, query, columns)` | A CTE; `query` is another statement, built or not. |
| `.returning(column, ...)` | `RETURNING ...`; `"*"` keeps every column. |
| `.build()` | `{sql, params}`. |

An order entry carries its own parameters, so a `CASE` there binds after the
ones the `WHERE` already used:

```oskl
table("t").select("id").where("x").eq(9)
  .orderDesc(case_("").when("a").eq(1).then(0).otherwise(1).build());
// SELECT "id" FROM "t" WHERE "x" = ?1
//   ORDER BY CASE WHEN "a" = ?2 THEN ?3 ELSE ?4 END DESC   → [9, 1, 0, 1]
```

A CTE is another statement's result, and its parameters are renumbered to
follow the ones already bound:

```oskl
table("orders").select("id")
  .with("recent", table("orders").select("id").where("at").gt(10), [])
  .where("total").gt(5);
// WITH "recent" AS (SELECT "id" FROM "orders" WHERE "at" > ?1)
//   SELECT "id" FROM "orders" WHERE "total" > ?2      → [10, 5]
```

Every argument that holds a statement -- `with`, `inQuery`/`notInQuery`,
`whereExists`/`whereNotExists`, `whenExists`/`whenNotExists`, `union`/
`unionAll` and `insertFrom` -- takes a builder or a built `{sql, params}` map,
so an inner statement never needs its own `build()`. Its parameters are
renumbered into the outer statement in clause order.

`update` and `delete` take `.orderBy()` and `.limit()` as well; SQLite's grammar
rejects `RETURNING` on that form, so the pair is reported instead of emitted.

### Compounding statements

`union(query)` and `unionAll(query)` append a member and answer a compound
builder, with `union`/`unionAll`/`all`, `with`, `orderBy`/`orderAsc`/
`orderDesc`, `limit`, `offset` and `build()`. A member is a builder or a built
statement, and its parameters are renumbered to follow the earlier ones:

```oskl
table("open").select("id").where("at").gt(10)
  .unionAll(table("closed").select("id"))
  .orderDesc("id").limit(5).build();
// SELECT "id" FROM "open" WHERE "at" > ?1
//   UNION ALL SELECT "id" FROM "closed" ORDER BY "id" DESC LIMIT 5
```

`all` is compound-wide, which is what the map layer's single flag expresses:
`A UNION ALL B UNION ALL C`, never a mix of `UNION` and `UNION ALL` in one
compound.

### The insert side

`insertFrom(query)` copies the rows a statement selects, and `doNothing()`
turns an insert or an upsert into `ON CONFLICT DO NOTHING`, so a repeated key
is kept instead of raising:

```oskl
table("archive").insertFrom(table("t").select("id", "at").where("at").lt(cut));
// INSERT INTO "archive" SELECT "id", "at" FROM "t" WHERE "at" < ?1

table("t").insert({id: 1, name: "Ada"}).doNothing();
// INSERT INTO "t" ("id", "name") VALUES (?1, ?2) ON CONFLICT DO NOTHING

table("t").upsert({id: 1, name: "Ada"}, ["id"]).doNothing();
// INSERT INTO "t" ("id", "name") VALUES (?1, ?2)
//   ON CONFLICT ("id") DO NOTHING
```

`insertFrom` writes no column list: the target's column order is the
statement's. The map layer's `insertSelect` takes one when you need it.

## The map layer

The builder produces these calls, and they stay public for a condition that is
assembled from data rather than written by hand. The builder turns an options
map into a statement and its parameter array. Values always become `?N`
parameters and names are always quoted, so a value never reaches the SQL text:

```oskl
let q = select({
  table: "people",
  columns: ["id", "name"],
  where: {op: "and", parts: [
    {op: "eq", column: "active", value: true},
    {op: "ge", column: "age", value: 18}]},
  orderBy: [{column: "name"}, {column: "age", desc: true}],
  limit: 10});
q.sql     // SELECT "id", "name" FROM "people" WHERE ("active" = ?1 AND "age" >= ?2)
          //   ORDER BY "name", "age" DESC LIMIT 10
q.params  // [true, 18]
```

| Function | Result |
| --- | --- |
| `select(options)` | `SELECT ... FROM ...` with the clauses below. |
| `insert({table, row})` | One row; the map's insertion order is the column order. |
| `insertMany({table, columns, rows})` | One `VALUES` tuple per row. |
| `insertSelect({table, columns?, query})` | `INSERT INTO t [(columns)] SELECT ...`; the query's parameters become the statement's. |
| `upsert({table, row, conflict?, update?})` | `INSERT ... ON CONFLICT ... DO UPDATE`, reading `excluded."column"`. |
| `update({table, set, where?, orderBy?, limit?, offset?})` | `UPDATE ... SET ...`; no `where` updates every row. |
| `deleteFrom({table, where?, orderBy?, limit?, offset?})` | `DELETE FROM ...`; no `where` deletes every row. |
| `union({queries, all?, orderBy?, limit?, offset?})` | `UNION`/`UNION ALL` of two or more statements. |

Every builder accepts `with` (a common table expression list), and every builder
except `select` accepts `returning`; both are described below. The inserts
(`insert`, `insertMany`, `insertSelect` and `upsert`) also accept
`nothing: true`, which appends `ON CONFLICT DO NOTHING` -- for `upsert` that
replaces the `DO UPDATE` and cannot be combined with `update`.

`select` options:

| Key | Value |
| --- | --- |
| `table` | A name, possibly qualified (`main.people`). Required. |
| `alias` | An alias for `table`. |
| `join` | Array of `{table, kind?, alias?, on?}`. |
| `with` | Array of `{name, query, columns?}` CTE entries. |
| `columns` | Names, `"*"`, `{sql, as}` or `{cases, otherwise, as}`. Default `["*"]`. |
| `distinct` | A boolean. |
| `where` | A condition. |
| `groupBy` | Names or `{sql}`. |
| `having` | A condition. |
| `orderBy` | Names or `{column|sql, desc}`. |
| `limit` | A non-negative integer. |
| `offset` | A non-negative integer; needs `limit`. |

A `join` entry's `kind` is `inner` (the default), `left`, `right`, `full` or
`cross`, case-insensitive; `alias` names the joined table and `on` is a
condition. A `cross` join takes no `on`, and every other kind requires one. The
`on` conditions are rendered in order, so their parameters come before the
`where` ones:

```oskl
let q = select({table: "people", alias: "p", columns: ["p.id", "o.total"],
  join: [{table: "orders", kind: "left", alias: "o",
    on: {op: "column", left: "o.person_id", operator: "=", right: "p.id"}}],
  where: {op: "gt", column: "o.total", value: 100}});
q.sql     // SELECT "p"."id", "o"."total" FROM "people" AS "p"
          //   LEFT JOIN "orders" AS "o" ON "o"."person_id" = "p"."id"
          //   WHERE "o"."total" > ?1
q.params  // [100]
```

`upsert` writes SQLite's form. `conflict` names the conflict target and must be
a column of `row`; `update` defaults to every row column except the target. The
assignments read `excluded."column"`, so the parameters are only the inserted
values:

```oskl
let q = upsert({table: "people", row: {id: 1, name: "Ada"}, conflict: ["id"]});
q.sql  // INSERT INTO "people" ("id", "name") VALUES (?1, ?2)
       //   ON CONFLICT ("id") DO UPDATE SET "name" = excluded."name"
```

`with` prefixes any statement with a CTE list. Each entry is
`{name, query, columns?}`, where `query` is a `{sql, params}` map (the result of
another builder or `bindNamed`) and `columns` renames its result columns. The
parameters of the entries come first, in order, and each query's `?N` is
renumbered to follow them, so the array always matches the SQL:

```oskl
let active = select({table: "people", columns: ["id"],
  where: {op: "eq", column: "active", value: true}});
let q = select({with: [{name: "active", query: active}],
  table: "active", columns: ["id"], where: {op: "gt", column: "id", value: 10}});
q.sql     // WITH "active" AS (SELECT "id" FROM "people" WHERE "active" = ?1)
          //   SELECT "id" FROM "active" WHERE "id" > ?2
q.params  // [true, 10]
```

`recursive: true` writes `WITH RECURSIVE`. A CTE query must number its
parameters (`?1`, `?2`, ...), which every builder and `bindNamed` already does;
an anonymous `?` or a `:name` form is rejected rather than mis-numbered, and a
query whose `?N` slots and `params` array disagree is an error, because SQLite
would silently bind the missing slot as NULL.

`returning` appends `RETURNING` to `insert`, `insertMany`, `upsert`, `update`
and `deleteFrom`. An entry is a name, `"*"` or `{sql}`; SQLite's `RETURNING`
takes no alias, so an `as` is rejected:

```oskl
insert({table: "people", row: {name: "Ada"}, returning: ["id"]});
// INSERT INTO "people" ("name") VALUES (?1) RETURNING "id"
```

## Compound statements

`union({queries, all?, orderBy?, limit?, offset?})` joins two or more
statements (the builder's `union`/`unionAll` produce this call); `all: true`
keeps duplicates. The queries' parameters are
concatenated in order and renumbered, and `orderBy`/`limit`/`offset` apply to
the whole compound:

```oskl
let a = select({table: "t", columns: ["id"], where: {op: "eq", column: "x", value: 1}});
let b = select({table: "u", columns: ["id"], where: {op: "eq", column: "y", value: 2}});
union({queries: [a, b], all: true, orderBy: [{column: "id"}], limit: 3});
// SELECT "id" FROM "t" WHERE "x" = ?1 UNION ALL
//   SELECT "id" FROM "u" WHERE "y" = ?2 ORDER BY "id" LIMIT 3
```

## CASE

A `select` column may be a searched `CASE`: `{cases: [{when, then}, ...],
otherwise?, as?}` (the builder's `case_` produces this map). Each `when` is an
ordinary condition and each `then` (and `otherwise`) is a bound value, so the
parameters follow the text:

```oskl
select({table: "people", columns: [
  {cases: [
    {when: {op: "lt", column: "age", value: 18}, then: "minor"},
    {when: {op: "ge", column: "age", value: 65}, then: "senior"}],
   otherwise: "adult", as: "group"}]});
// SELECT CASE WHEN "age" < ?1 THEN ?2 WHEN "age" >= ?3 THEN ?4 ELSE ?5 END
//   AS "group" FROM "people"   → params [18, "minor", 65, "senior", "adult"]
```

## Ordering and limiting a write

`update` and `deleteFrom` also take `orderBy`, `limit` and `offset` (and the
builder's `.orderBy()`/`.limit()`/`.offset()` on a write reach the same code);
SQLite accepts that form only when the library is built with
`SQLITE_ENABLE_UPDATE_DELETE_LIMIT`:

```oskl
deleteFrom({table: "t", where: {op: "eq", column: "a", value: 1},
  orderBy: [{column: "id"}], limit: 1});
// DELETE FROM "t" WHERE "a" = ?1 ORDER BY "id" LIMIT 1
```

SQLite's grammar does not allow `RETURNING` on that form, so the builder
rejects `returning` together with `orderBy`, `limit` or `offset` instead of
emitting SQL the engine refuses.

A column, group or order entry that is a map carries raw SQL
(`{sql: "count(*)", as: "n"}`). An expression is copied verbatim, so it must
not contain a placeholder of its own: the builder numbers the parameters it
creates and a stray `?` would shift every later one.

A condition is a map with an `op`:

| `op` | Fields | Renders |
| --- | --- | --- |
| `eq` `ne` `lt` `le` `gt` `ge` | `column`, `value` | `"c" = ?N` (and `<>`, `<`, `<=`, `>`, `>=`). |
| `in` `notIn` | `column`, `values` or `query` | `"c" IN (?1, ?2)` or `"c" IN (SELECT ...)`; the list cannot be empty or hold `nil`. |
| `exists` `notExists` | `query` | `EXISTS (SELECT ...)`. |
| `between` | `column`, `low`, `high` | `"c" BETWEEN ?1 AND ?2`. |
| `like` `notLike` | `column`, `value` | `"c" LIKE ?N`. |
| `isNull` `isNotNull` | `column` | `"c" IS NULL` / `"c" IS NOT NULL`. |
| `and` `or` | `parts` | `(a AND b)`; the parts are parenthesized. |
| `not` | `part` | `NOT (a)`. |
| `column` | `left`, `operator`, `right` | `"a"."id" = "b"."person_id"`; the operator is one of `= <> < <= > >=`. |
| `raw` | `sql` | The text verbatim; it carries no parameter. |

A condition value may not be `nil`: `= NULL` never matches, so the builder
rejects it and points at `{op: "isNull"}`. `nil` is still a valid value in
`insert` and `update`, where it becomes a bound NULL.

A `query` field is a `{sql, params}` map; its parameters are renumbered to
follow the ones already rendered, so a subquery after a bound value continues
the numbering:

```oskl
let ids = select({table: "orders", columns: ["person_id"],
  where: {op: "gt", column: "total", value: 100}});
let q = select({table: "people", columns: ["id"],
  where: {op: "and", parts: [
    {op: "eq", column: "active", value: true},
    {op: "in", column: "id", query: ids}]}});
q.sql     // SELECT "id" FROM "people" WHERE ("active" = ?1
          //   AND "id" IN (SELECT "person_id" FROM "orders" WHERE "total" > ?2))
q.params  // [true, 100]
```

```oskl
let q = update({table: "people", set: {name: "Ada"},
  where: {op: "eq", column: "id", value: 1}});
q.sql     // UPDATE "people" SET "name" = ?1 WHERE "id" = ?2
q.params  // ["Ada", 1]

let d = deleteFrom({table: "people", where: {op: "in", column: "id", values: [1, 2]}});
d.sql     // DELETE FROM "people" WHERE "id" IN (?1, ?2)
```

## Minify and format

| Function | Result |
| --- | --- |
| `minify(text)` | The statement on one line, comments removed, with the smallest whitespace that keeps the tokens apart. |
| `format(text)` | A layout pass: one line per major clause, nested clauses indented by their parenthesis depth, `ON` under its join. |

Both work on the token stream: every token keeps its spelling, so a string, an
identifier and a number are copied verbatim and a keyword's case is left alone.
`format` keeps comments and always ends a `--` comment's line; `minify` drops
comments, including a hint, because a comment is not part of the statement.
`format(format(x))` and `minify(minify(x))` are idempotent.

```oskl
format("select a,b from t left join u on u.id=t.id where x=1");
// select a, b
// from t
// left join u
//   on u.id = t.id
// where x = 1

minify("SELECT  a , b\nFROM t -- hi\nWHERE x = 'a  b';");
// SELECT a, b FROM t WHERE x = 'a  b';
```

Neither function parses the statement: a word that happens to be a clause
keyword starts a line even when it is an unquoted identifier, so quote a column
named `order` or `from` as `"order"` or `"from"`.

## Errors

A malformed statement raises `std.sql: line:column: reason`, the same shape
`std.toml` and `std.ini` use. `tryTokenize` and `tryBindNamed` return that text
in `error` without aborting. A binding problem names the function:
`std.sql.bindNamed: no value for parameter ':id'`, and the argument checks do
the same (`std.sql.quoteIdent: the identifier is empty`).

A builder mistake names the entry point: `std.sql.table: 'on' needs a join
before it`, `std.sql.table: a condition needs a comparison before build`, and
`std.sql.table: no statement was started`. Everything the map layer validates
-- a missing `set`, an `offset` without a `limit`, a `returning` with a
`limit` -- keeps its own `std.sql.<verb>` prefix, because the builder reaches
the same code.

## Portability

The module is plain Oskel over indexing, slicing, `len`, `ord`, `str`, `type`,
`panic`, `for ... in`, closures and `std.bytes`, so the VM, `oskel build` on
every target and WebAssembly produce the same tokens, statements, bound
parameters and built statements. It has no host dependency and no build mode of
its own. `tests/101_std_sql.oskl` is the VM fixture, and
`tests/native_build_sql.oskl` is the AOT/WASM parity fixture.
