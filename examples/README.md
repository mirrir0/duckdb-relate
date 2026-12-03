# Three stores, one query engine

A worked example: a SQLite database, a Relate graph, and a DuckDB session that
reads both in one statement and writes its result back into both.

```bash
make release                                  # build the extension
python3 -m venv .venv && . .venv/bin/activate
pip install -r examples/requirements.txt
python examples/run.py
```

```
SQLite, read by SQLite
  name               country  orders  spend
  Ada Lovelace       GB       4       770.49
  Grace Hopper       US       3       573.25
  ...

Relate, read through DuckDB
  name               email                  followers
  Ada Lovelace       ada@example.com        3
  Grace Hopper       grace@example.com      2
  ...

DuckDB: spend (SQLite) ⋈ followers (Relate)
  email                  spend   orders  followers  tier
  ada@example.com        770.49  4       3          vip
  grace@example.com      573.25  3       2          vip
  edsger@example.com     275.75  2       1          regular
  ...

Write back
  SQLite  INSERT INTO warehouse.customer_scores   → 6 rows
  Relate  MATCH (p:Person {email: …}) SET p.spend, p.tier → 6 nodes

Reconcile: SQLite tier = Relate tier?
  6 rows agree across both stores
```

## Who owns what

| File | Store | Managed with |
|---|---|---|
| `warehouse.py` | `data/warehouse.db` — customers, orders | the `sqlite3` standard library |
| `graph.py` | `data/social.rl` — people, follows | DuckDB's `cypher(…, 'read_write')` |
| `analytics.py` | — | DuckDB: attaches SQLite, calls Relate |
| `run.py` | — | the narrative: seed, query, write back, verify |

There is no Python client for Relate, so DuckDB is the graph's client — which is
the point rather than a shortcut. The graph is created, seeded, updated and read
through the same `cypher()` the analytics query uses.

## The join

Both stores are joined on `email`, and the whole thing is one statement:

```sql
WITH spend AS (
    SELECT c.email, coalesce(sum(o.amount), 0) AS spend, count(o.id) AS orders
    FROM warehouse.customers c
    LEFT JOIN warehouse.orders o ON o.customer_id = c.id
    GROUP BY ALL
),
social AS (
    SELECT email, followers
    FROM cypher('data/social.rl',
                'MATCH (p:Person) OPTIONAL MATCH (p)<-[:FOLLOWS]-(f:Person)
                 RETURN p.email AS email, count(f) AS followers')
)
SELECT s.email, s.spend, s.orders, coalesce(g.followers, 0) AS followers,
       CASE WHEN s.spend >= 400 AND coalesce(g.followers, 0) >= 2 THEN 'vip'
            WHEN s.spend >= 100 THEN 'regular'
            ELSE 'casual' END AS tier
FROM spend s LEFT JOIN social g USING (email);
```

SQLite arrives as an attached catalog (`ATTACH … (TYPE sqlite)`); Relate arrives
as a table function. DuckDB does the join, the aggregate and the CASE, and
neither store learns about the other.

## The write-back

The result goes back out the same way it came in:

* **SQLite** — `DELETE` + `INSERT` into `warehouse.customer_scores` through the
  attached catalog. DuckDB is writing SQLite rows; no export step.
* **Relate** — one `MATCH … SET p.spend, p.tier` per person, in `read_write`
  mode.

Then the script joins the two write-backs to *each other* and reports any
disagreement. Both were written from the same rows in the same session, so a
mismatch is a bug in the write path, not a rounding difference — which is what
makes the check worth having.

## Two things worth knowing

**`cypher()` takes constants, not `?` parameters.** Its arguments are read at
bind, before DuckDB evaluates anything, so a statement has to be built as text.
`graph.py` has two escapers — `sql_literal()` for embedding the statement in
SQL, `cypher_literal()` for embedding values in Cypher — and they are a
stand-in, not a design. Parameter binding is the next thing the extension needs.

**The sqlite extension downloads on first use.** `INSTALL sqlite` fetches it
from `extensions.duckdb.org` into `~/.duckdb/extensions`. After that the example
runs offline.

## Re-running

Both seeds are idempotent — the warehouse drops and recreates its tables, the
graph runs `MATCH (n:Person) DETACH DELETE n` first — so `python examples/run.py`
gives the same numbers every time. `examples/data/` is generated and gitignored.
