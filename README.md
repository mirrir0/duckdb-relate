# duckdb-relate

Cypher over a [Relate](https://github.com/relatedb/relate) database, from DuckDB.

```sql
-- a store on this machine
SELECT * FROM cypher('graph.rl', 'MATCH (p:Person) RETURN p.name, p.age ORDER BY p.name');

-- the same Cypher, against a graph a host owns
SELECT * FROM cypher('https://host/graphs/g_01M8…', 'MATCH (p:Person) RETURN p.name');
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

A store on this machine is opened in-process, through Relate's C ABI: no server,
no token, no network. A graph at a URL is the other case, and this paragraph is
only about the first — see [A graph a host owns](#a-graph-a-host-owns).

Reads are the default and are **read-only**: `cypher('typo.rl', …)` is an error,
not an empty graph, because a read-only open never creates a missing store.
Writing is something you say out loud — see
[Read-only and read-write](#read-only-and-read-write).

## A graph a host owns

The same Cypher, sent instead of opened. A **durelate** host runs one Relate
database per Durable Object, and a graph is a URL:

```sql
CREATE SECRET social (TYPE relate, TOKEN 'dk_…', SCOPE 'https://host/graphs/g_01M8…');
SELECT * FROM cypher('https://host/graphs/g_01M8…', 'MATCH (p:Person) RETURN p.name');
```

Nothing is copied. The statement is posted to the graph, the graph's own engine
runs it against the graph's own storage, and the rows come back. A write lands
where the data lives, in whatever transaction the owner gives it.

The scheme is the whole test: `http://` or `https://` is a graph, anything else
is a store, and a mistyped URL never becomes an empty graph.

### The credential

Every remote statement carries one. There are two ways to supply it, and the
first is the one to use when a session means more than one graph:

```sql
-- scoped to an address, so three graphs and three tokens coexist
CREATE SECRET social (TYPE relate, TOKEN 'dk_…', SCOPE 'https://host/graphs/g_01M8…');

-- or once, for a session that only ever means one
SET relate_token='dk_…';
```

The secret's `token` is redacted in `duckdb_secrets()`. With neither, the
statement is refused at bind, before a byte is sent.

### The mode, over the wire

`read_only` is the default and it travels: a statement posted without
`read_write` carries `accessMode: "READ"`, and the graph refuses a write itself,
with its own `AccessMode` error. The client does not try to guess what a
statement does; the engine that runs it decides.

### What the wire can and cannot say

The host answers with the engine's own envelope — the same one the C ABI carries
— so the two transports produce the same schema for the same statement, and
`test/remote/` asserts it column by column. Where JSON says less than the ABI,
the engine's per-column type stamp fills the gap:

| on the wire | in DuckDB |
|---|---|
| `22` for a `FLOAT` column | `DOUBLE`, because the stamp says so |
| an object for a `POINT` | `STRUCT(srid INTEGER, x DOUBLE, y DOUBLE, z DOUBLE)` |
| `P1Y2M3DT4H5M6.789S` | `INTERVAL` |
| a datetime carrying an offset | `TIMESTAMP WITH TIME ZONE`, not `TIMESTAMP` |

Two things do not survive the trip, and are not pretended to:

- **An integer beyond 2^53.** The host's wire is JSON, and the host parses its
  own numbers as doubles, so `9007199254740993` reaches every client of that
  host as `9007199254740992`. This is the wire, not this extension's decoder.
- **A `RETURN` that projects an entity.** `RETURN n` is refused on both
  transports, for the same reason; project the properties instead.

## Install

```bash
git clone --recurse-submodules git@github.com:mirrir0/duckdb-relate.git
cd duckdb-relate

./scripts/build-relate.sh   # Relate's C ABI static library (cargo, slow the first time)
GEN=ninja make release      # DuckDB + the loadable extension
```

TLS needs OpenSSL, which the build finds if it is installed (`brew install
openssl@3`). Without it the extension still builds and still opens a store, and
it refuses an `https://` graph with a message saying which build it is. A server
on this machine is reachable either way.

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
| `cypher(path, statement)` | run one statement against a store, or a graph at a URL |
| `cypher(path, statement, mode)` | the same, with `mode` = `'read_only'` or `'read_write'` |
| `relate_query(...)` | the same functions, for people who prefer the name |
| `relate_version()` | the extension version and the Relate ABI it was built against |

`path` is a filesystem path (a `file://` URI also works), `:memory:` for an
in-memory graph, or an `http(s)://` graph URL. Every argument is a constant; they
are read at bind.

## Read-only and read-write

```sql
-- the default: a read-only lock on the store
SELECT * FROM cypher('graph.rl', 'MATCH (p:Person) RETURN p.name');

-- writing is explicit, and the statement may create the store
SELECT * FROM cypher('new.rl', 'CREATE (n:Person {name: "Ada"})', 'read_write');
```

A statement with no `RETURN` has no columns to report, so it answers with what it
did — Relate's mutation counters, as JSON. A remote statement answers the same
way, from the same counters:

```sql
D SELECT * FROM cypher('new.rl', 'CREATE (n:Person {name: "Ada"})', 'read_write');
┌─────────────────────────────────────────────────────────────┐
│                            stats                            │
├─────────────────────────────────────────────────────────────┤
│ {"nodes_created":1,"nodes_deleted":0,…,"labels_added":1,…}  │
└─────────────────────────────────────────────────────────────┘
```

Three things follow from the lock, and they are not adjustable. They are about a
store on disk; a graph at a URL has no lock to take, and the mode is enforced by
the host instead (see [The mode, over the wire](#the-mode-over-the-wire)).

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

A graph at a URL produces the same table. The mapping is the same code; what
differs is the input, and the engine's column-type stamp is what keeps it exact
across a wire that cannot tell `22` from `22.0`.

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
  The Cypher is sent whole, to a file and to a host alike.
- **Bolt.** A graph is reached over the host's HTTP API, not over Bolt.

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

A remote statement takes the same shape for the same reason. The host's answer
is one JSON envelope with the rows already in it, so the bind that decodes it is
also the bind that learns the columns — and the scan that follows is the scan
above, unchanged. Two transports, one result type: `relate_result.hpp` is the
seam, and `RelateSettleTypes` is the one place a column is given a type.

## Examples

`examples/` runs the whole idea end to end: a SQLite database and a Relate graph,
joined in one DuckDB statement, with the result written back into both.

```bash
pip install -r examples/requirements.txt
python examples/run.py
```

See [`examples/README.md`](examples/README.md).

`test/remote/` is the round trip against a host that is really running. It
starts a durelate host, creates a graph, and drives it from the CLI over HTTP:
read, write, a write that a read-only credential refuses, and a column-by-column
comparison of the schema a local store and a remote graph produce.

```bash
make remote-test                                  # starts ../durelate on :8799
DURELATE_BASE=http://… make remote-test            # or use a host already up
```

## Layout

| Path | What it is |
|---|---|
| `src/relate_extension.cpp` | the entry point and the registrations |
| `src/relate_scan.cpp` | bind (open or post, then type and materialize) and the scan |
| `src/relate_types.cpp` | Relate's value model → DuckDB's, and the column-type rule both transports share |
| `src/relate_ffi.cpp` | owning handles and the error shape |
| `src/relate_cache.cpp` | one open store per path, per instance |
| `src/relate_remote.cpp` | the HTTP transport and the envelope decoder |
| `src/relate_secret.cpp` | the `relate` secret type and the two settings |
| `relate/` | the Relate submodule, pinned; `librelate_ffi.a` is built from it |
| `duckdb/`, `extension-ci-tools/` | the engine, pinned to v2.0.1 |

## Licence

MIT. Relate is linked in as a static library; see the submodule for its licence.
