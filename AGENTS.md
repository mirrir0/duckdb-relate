# duckdb-relate — how to work here

A DuckDB extension that runs Cypher against a Relate store. `README.md` is the
user-facing contract; this file is the loop and the invariants.

## The loop

```bash
make check      # relate lib + release build + in-process tests + smoke
make test       # the fast half, against the built artifact
make doctor     # when something is missing or the build is stale
```

Run `make check` before you call a change done. If it is red, the change is not
done — do not report it as working.

## Layout

| Path | Owns |
| --- | --- |
| `src/relate_extension.cpp` | the entry point, the registrations, `relate_version()` |
| `src/relate_scan.cpp` | bind (open → run → infer → materialize), the scan cursor, EXPLAIN output |
| `src/relate_types.cpp` | the value walker: Relate kind → DuckDB type, Relate value → DuckDB `Value` |
| `src/relate_ffi.cpp` | owning handles, the one error shape, the JSON field reader |
| `src/relate_cache.cpp` | one open store per path, per database instance |
| `test/sql/` | sqllogictest against the statically linked extension |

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
- **Read-only means read-only.** `relate_database_open` is open-or-create; a
  typo'd path would silently create an empty graph. The scan uses
  `relate_database_open_read_only`, and the bind refuses a statement whose
  `relate_result_query_type` is not `r`. Keep both.
- **The result is materialized; do not pretend it streams.** Relate hands back a
  complete result. Buffering it into `Value`s at bind is a copy, not a policy —
  if you ever need real streaming, that is an upstream ABI change, not a loop.
- **Every behavior change lands with a test.** A type mapping, an error path, or
  a new function needs an assertion in `test/sql/`.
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

## Canon

Trust: the source, `test/sql/*.test`, and `relate/surfaces/relate-ffi/include/relate.h`
— which is the authority on the ABI, ownership and the threading contract. Where
a comment here disagrees with that header, the header wins.
