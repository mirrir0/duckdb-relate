# duckdb-relate — how to work here

A DuckDB extension that runs Cypher against a Relate store — a file on this
machine, or a graph a host owns. `README.md` is the user-facing contract; this
file is the loop and the invariants.

## The loop

```bash
make check        # relate lib + release build + in-process tests + smoke
make test         # the fast half, against the built artifact
make remote-test  # the round trip over HTTP, against a host that is really running
make doctor       # when something is missing or the build is stale
```

Run `make check` before you call a change done. If it is red, the change is not
done — do not report it as working. `make remote-test` is not part of `check`
(it needs a durelate checkout and opens a socket), but a change to the remote
transport is not proved until it is green.

## Layout

| Path | Owns |
| --- | --- |
| `src/relate_extension.cpp` | the entry point, the registrations, `relate_version()` |
| `src/relate_scan.cpp` | bind (open or post → run → infer → materialize), the scan cursor, EXPLAIN output |
| `src/relate_types.cpp` | the value walker: Relate kind → DuckDB type, Relate value → DuckDB `Value`, and `RelateSettleTypes` |
| `src/relate_ffi.cpp` | owning handles, the one error shape, the JSON field reader |
| `src/relate_cache.cpp` | one open store per path, per database instance |
| `src/relate_result.hpp` | the result both transports fill, and the column-type rule they share |
| `src/relate_remote.cpp` | the HTTP transport, the envelope decoder, the column-type stamps |
| `src/relate_secret.cpp` | the `relate` secret type and the two settings |
| `test/sql/` | sqllogictest against the statically linked extension |
| `test/remote/` | the round trip over HTTP, against a running host |

## Rules

- **Fail closed on an unknown kind.** `relate_value_kind` is an additive ABI: a
  future Relate may hand us a kind this build has never seen. The `default:` arm
  throws. Never add a fallback that renders it as text — a silent wrong answer
  is worse than a refusal.
- **Two error channels, both checked.** `relate_query_params` returns
  `RELATE_OK` for a *statement* failure, with the error riding the result
  (`relate_result_is_error`). Only connection-level failures use the status.
  Check the status, then the result. Skipping the second check turns every
  Cypher syntax error into an empty result set.
- **Never share a `relate_connection` across threads.** Relate's contract says
  so explicitly. This codebase keeps that true by construction: a connection is
  opened and closed inside bind. If you ever move a connection into a
  `GlobalTableFunctionState`, you have broken it.
- **Read-only is the default, and it means read-only.** `relate_database_open`
  is open-or-create; a typo'd path would silently create an empty graph. Without
  a third argument the scan uses `relate_database_open_read_only`, and the bind
  refuses a statement whose `relate_result_query_type` is not `r`. Writing is a
  word the caller has to say.
- **One handle per store, ever.** Relate takes a shared lock for a read-only
  open and an exclusive one for a writable open, so two handles on the same file
  cannot coexist. The cache entry records its mode and is replaced on a flip —
  and the old handle must be closed *before* the new open asks for the lock, or
  the open fails on our own handle.
- **A writable statement checkpoints before it returns.** A `.rl` bundle has no
  background checkpoint thread. Skipping `relate_checkpoint` makes the statement
  report success for a write that is still only in this process.
- **No columns is not no answer.** A statement without `RETURN` produces zero
  columns, which is not a table. It answers with one `stats` column holding
  Relate's mutation counters; keep that, rather than inventing a fake row count.
- **The result is materialized; do not pretend it streams.** Relate hands back a
  complete result. Buffering it into `Value`s at bind is a copy, not a policy —
  if you ever need real streaming, that is an upstream ABI change, not a loop.
- **A URL is a graph, and the scheme is the whole test.** `http://` and
  `https://` are remote; everything else is a store. Do not add a fallback that
  tries one and then the other: a mistyped URL would silently become a new,
  empty graph, which is the failure `relate_database_open` already taught us to
  refuse.
- **The credential is required, and its scope is the address.** A secret's
  `SCOPE` is what lets one session hold three graphs and three tokens. Do not
  add a global "current graph".
- **Read-only travels; the owner enforces it.** A remote statement without
  `read_write` is posted with `accessMode: "READ"` and the graph refuses the
  write itself. Do not re-implement the check client-side by inspecting the
  statement text — the engine that runs it is the one that knows.
- **Two channels again, now on the wire.** A status of 200 with `error` set is a
  statement failure; a 4xx with `errors[]` is a refusal by the host. Check both,
  exactly as the FFI path checks the status and then the result.
- **The wire says less than the ABI, so the stamp decides.** JSON cannot tell
  `22` from `22.0`; the engine's `columnTypes` can. Where the two transports can
  disagree, `test/remote/` compares the schemas column by column — keep that
  green rather than documenting a difference.
- **`yyjson_get_int` is 32 bits.** It is an `int`. Use `yyjson_get_sint` for a
  JSON integer; the short one truncates `1000000000000` to `-727379968` and does
  it silently.
- **Every behavior change lands with a test.** A type mapping, an error path, or
  a new function needs an assertion in `test/sql/` — and, if it crosses the
  wire, in `test/remote/graph.sql`.
- **No attribution trailers in commits.** No `Co-Authored-By`, no "generated
  with" lines.

## Time sinks

- **The relate static library is 290 MB on disk and slow to build.** It is a
  prerequisite target (`make relate-lib`), not a step to remember, and cargo
  caches it: the second build is seconds.
- **`CARGO_PROFILE_RELEASE_STRIP` does not shrink it much** — the size is code,
  not symbols. What lands in the extension is only what the linker pulls.
- **The submodule pins matter.** `duckdb` at `v2.0.1`, `extension-ci-tools` at
  `v2.0-cyanoptera`, `relate` at the commit in
  `../durelate/src/relate-wasm/MANIFEST.json`. A different relate commit is a
  different ABI.
- **`:memory:` is a real store** for Relate, and read-only opens of it work, so
  the whole surface is testable without a fixture file.
- **DuckDB's own HTTP client cannot POST.** `HTTPUtil` is the right door for a
  request and the built-in `httplib` client throws `NotImplementedException` on
  `Post` — GET only. The transport therefore goes one layer down, to the
  vendored `httplib.hpp`, which is why the CMakeLists adds its include path.
- **TLS is a build option, not a runtime one.** `CPPHTTPLIB_OPENSSL_SUPPORT`
  selects both the TLS support and the namespace (`duckdb_httplib_openssl`), so
  a build without OpenSSL cannot silently pretend. If `https://` refuses, check
  that OpenSSL was found at configure time before reading the C++.
- **`yyjson_get_int` is an `int`.** See the invariant above; the symptom is a
  plausible-looking wrong number, not a crash.

## Canon

Trust: the source, `test/sql/*.test`, and `relate/surfaces/relate-ffi/include/relate.h`
— which is the authority on the ABI, ownership and the threading contract. Where
a comment here disagrees with that header, the header wins.
