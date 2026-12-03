# duckdb-relate

Cypher over a [Relate](https://github.com/relatedb/relate) database, from DuckDB.

```sql
SELECT * FROM cypher('graph.rl', 'MATCH (p:Person) RETURN p.name, p.age ORDER BY p.name');
```

One statement, one plan: Relate does the graph traversal, DuckDB does everything
else — joins against Parquet, aggregates, `COPY`, the lot.

```sql
SELECT o.region, count(*)
FROM cypher('social.rl', 'MATCH (p:Person)-[:FOLLOWS]->(f) RETURN p.name AS name, f.name AS follows')
  AS g
JOIN lake.main.orders o USING (name)
GROUP BY o.region;
```

## What a Relate database is

One file. `.rl` (the legacy spelling `.cl` also opens) is a single-file bundle —
Relate's `BundleVfs`, holding its snapshot objects, with an optional sidecar.
It copies, it `ls -l`s, it goes in a git repo. Anything else is the
native-directory form, which this extension does not open yet.

The store is opened in-process, through Relate's C ABI. No server, no token, no
network. Reads are the default and are **read-only**: `cypher('typo.rl', …)` is
an error, not an empty graph, because a read-only open never creates a missing
store. Writing is something you say out loud — see
[Read-only and read-write](#read-only-and-read-write).

## Install

```bash
git clone --recurse-submodules git@github.com:mirrir0/duckdb-relate.git
cd duckdb-relate

./scripts/build-relate.sh   # Relate's C ABI static library (cargo, slow the first time)
GEN=ninja make release      # DuckDB + the loadable extension
```

Or `make check`, which does both and then runs the tests and a smoke test.

The artifact lands at `build/release/extension/relate/relate.duckdb_extension`:

```bash
duckdb -unsigned
D LOAD 'build/release/extension/relate/relate.duckdb_extension';
D SELECT * FROM cypher(':memory:', 'RETURN 1 + 2 AS sum');
┌───────┐
│  sum  │
│ int64 │
├───────┤
│     3 │
└───────┘
```

It is self-contained: Relate is linked in statically, so there is no shared
library and no `INSTALL` step.

## The surface

| function | what it does |
|---|---|
| `cypher(path, statement)` | open a Relate store read-only and run one statement |
| `cypher(path, statement, mode)` | the same, with `mode` = `'read_only'` or `'read_write'` |
| `relate_query(...)` | the same functions, for people who prefer the name |
| `relate_version()` | the extension version and the Relate ABI it was built against |

`path` is a filesystem path (a `file://` URI also works) or `:memory:` for an
in-memory graph. Every argument is a constant; they are read at bind.

## Read-only and read-write

```sql
-- the default: a read-only lock on the store
SELECT * FROM cypher('graph.rl', 'MATCH (p:Person) RETURN p.name');

-- writing is explicit, and the statement may create the store
SELECT * FROM cypher('new.rl', 'CREATE (n:Person {name: "Ada"})', 'read_write');
```

A statement with no `RETURN` has no columns to report, so it answers with what it
did — Relate's mutation counters, as JSON:

```sql
D SELECT * FROM cypher('new.rl', 'CREATE (n:Person {name: "Ada"})', 'read_write');
┌─────────────────────────────────────────────────────────────┐
│                            stats                            │
├─────────────────────────────────────────────────────────────┤
│ {"nodes_created":1,"nodes_deleted":0,…,"labels_added":1,…}  │
└─────────────────────────────────────────────────────────────┘
```

Three things follow from the lock, and they are not adjustable:

- **One handle per store, per mode.** Relate takes a shared lock for a read-only
  open and an exclusive one for a writable open, so the two cannot coexist.
  Asking for the other mode drops the cached handle and reopens; alternating
  reads and writes therefore reopens the bundle each time it flips.
- **A writable statement checkpoints.** A `.rl` bundle has no background
  checkpoint thread, so the write is folded into the store before the call
  returns. If the checkpoint fails, the statement fails — a write you cannot
  find later is not a successful write.
- **A write to a missing path creates the store.** That is what `CREATE` means
  everywhere else. Reads never create anything.
- **`:memory:` follows the same rule**, so it survives across statements that use
  one mode and is replaced when the mode flips. An in-memory store cannot outlive
  its handle, and the handle is the mode.

## Types

| Cypher | DuckDB |
|---|---|
| `INTEGER` | `BIGINT` |
| `FLOAT` | `DOUBLE` |
| `STRING` | `VARCHAR` |
| `BOOLEAN` | `BOOLEAN` |
| `LIST` | `LIST<T>` |
| `MAP` | `MAP(VARCHAR, T)` |
| `DATE` / `LOCAL_TIME` / `LOCAL_DATETIME` | `DATE` / `TIME` / `TIMESTAMP` |
| `TIME` / `DATETIME` | `TIME WITH TIME ZONE` / `TIMESTAMP WITH TIME ZONE` |
| `DURATION` | `INTERVAL` |
| `POINT` | `STRUCT(srid INTEGER, x DOUBLE, y DOUBLE, z DOUBLE)` |
| `VECTOR` | `LIST<DOUBLE>` (or `LIST<BIGINT>` for integer coordinate types) |

A column whose rows disagree about a type is unified across the result and each
value is cast once, so `1` in one row and `1.5` in another is a `DOUBLE` column.

## What is not supported yet

- **Returning an entity.** `RETURN n` is an error; project instead —
  `RETURN n.name, elementId(n)`. A faithful type for a node is a `STRUCT` over a
  recursively unified property map, and a lossy stand-in would look like it
  worked.
- **Parameters.** `cypher(path, statement)` runs the statement at bind, where
  DuckDB has not evaluated `?` yet, so there is nothing to bind them to.
- **`ATTACH`.** `ATTACH 'graph.rl' AS g (TYPE relate)` — a catalog where element
  types are tables — is the next stage, not this one.
- **Pushdown.** Filters and projections are applied by DuckDB after the scan.
  The Cypher is sent whole.
- **Remote databases.** Only a local file or `:memory:`; Bolt and HTTP are not
  wired up.

## How it works

Relate's query result is fully materialized — there is no cursor — so running the
statement at bind costs nothing extra, and it is what gives the bind callback its
column names and types. The rows are converted to DuckDB `Value`s at bind, the
per-column types are unified and cast once, and the scan is a shared cursor over
an immutable vector. That is also why the scan is parallel-safe: no Relate
connection outlives bind, which is required, because Relate's threading contract
forbids sharing one across threads.

Opening a store is not free (the bundle's objects are read and a catalog is
built), so open stores live in DuckDB's `ObjectCache`, keyed by path and scoped
to the database instance. The entry records the mode it was opened in, because
the mode is the file's lock.

## Examples

`examples/` runs the whole idea end to end: a SQLite database and a Relate graph,
joined in one DuckDB statement, with the result written back into both.

```bash
pip install -r examples/requirements.txt
python examples/run.py
```

See [`examples/README.md`](examples/README.md).

## Layout

| Path | What it is |
|---|---|
| `src/relate_extension.cpp` | the entry point and the registrations |
| `src/relate_scan.cpp` | bind (open, run, type, materialize) and the scan |
| `src/relate_types.cpp` | Relate's value model → DuckDB's |
| `src/relate_ffi.cpp` | owning handles and the error shape |
| `src/relate_cache.cpp` | one open store per path, per instance |
| `relate/` | the Relate submodule, pinned; `librelate_ffi.a` is built from it |
| `duckdb/`, `extension-ci-tools/` | the engine, pinned to v2.0.1 |

## Licence

MIT. Relate is linked in as a static library; see the submodule for its licence.
