#!/usr/bin/env python3
"""Three stores, one query engine.

    SQLite  warehouse.db   the operational record — customers and orders
    Relate  social.rl      the social graph — people and who follows whom
    DuckDB  (in memory)    the analytics system — reads both, writes both

The script seeds the two stores, joins them in a single DuckDB statement, then
writes the result back into *both* — an INSERT through SQLite's attached
catalog, and a `SET` in Cypher — and finally joins the two write-backs to each
other to prove they agree.

    python examples/run.py

Needs the extension built (`make release`) and `pip install -r requirements.txt`.
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

from analytics import Analytics
from warehouse import Warehouse

REPO_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_EXTENSION = REPO_ROOT / "build/release/extension/relate/relate.duckdb_extension"


def rule(title: str) -> None:
    print(f"\n\033[1m{title}\033[0m")
    print("─" * len(title))


def table(headers: list[str], rows: list[tuple], widths: list[int] | None = None) -> None:
    if widths is None:
        widths = [max(len(str(h)), *(len(str(r[i])) for r in rows)) for i, h in enumerate(headers)]
    line = "  ".join(str(h).ljust(w) for h, w in zip(headers, widths))
    print("  " + line)
    print("  " + "  ".join("─" * w for w in widths))
    for row in rows:
        print("  " + "  ".join(str(v).ljust(w) for v, w in zip(row, widths)))


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--data-dir", default=str(Path(__file__).parent / "data"),
                        help="where the two stores live (default: examples/data)")
    parser.add_argument("--extension", default=str(DEFAULT_EXTENSION),
                        help="path to relate.duckdb_extension")
    args = parser.parse_args(argv)

    data_dir = Path(args.data_dir)
    data_dir.mkdir(parents=True, exist_ok=True)
    extension = Path(args.extension)
    if not extension.exists():
        print(f"no extension at {extension}\n  build it first: make release", file=sys.stderr)
        return 1

    warehouse = Warehouse(data_dir / "warehouse.db")
    warehouse.seed()

    analytics = Analytics(extension, warehouse.path, data_dir / "social.rl")
    try:
        # The graph is seeded through DuckDB too — it is the only Relate client here.
        analytics.graph.seed()

        # ---- what each store knows on its own ----------------------------
        rule("SQLite, read by SQLite")
        table(["name", "country", "orders", "spend"],
              [(r["name"], r["country"], r["orders"], f"{r['spend']:.2f}") for r in warehouse.summary()])

        rule("Relate, read through DuckDB")
        table(["name", "email", "followers"],
              [(p.name, p.email, p.followers) for p in analytics.graph.people()])

        # ---- one statement over both ------------------------------------
        rule("DuckDB: spend (SQLite) ⋈ followers (Relate)")
        scores = analytics.scores()
        table(["email", "spend", "orders", "followers", "tier"],
              [(s.email, f"{s.spend:.2f}", s.orders, s.followers, s.tier) for s in scores])

        # ---- write the result back into both ----------------------------
        rule("Write back")
        print(f"  SQLite  INSERT INTO warehouse.customer_scores   → {analytics.publish_to_sqlite(scores)} rows")
        print(f"  Relate  MATCH (p:Person {{email: …}}) SET p.spend, p.tier → {analytics.publish_to_graph(scores)} nodes")

        # ---- and prove it, from each side's own client -------------------
        rule("Read back with sqlite3")
        table(["email", "spend", "followers", "tier"],
              [(r["email"], f"{r['spend']:.2f}", r["followers"], r["tier"]) for r in warehouse.scores()])

        rule("Read back through Cypher")
        scored = [p for p in analytics.graph.people() if p.tier is not None]
        table(["name", "tier", "spend"],
              [(p.name, p.tier, f"{p.spend:.2f}" if p.spend is not None else "—") for p in scored])

        rule("Reconcile: SQLite tier = Relate tier?")
        disagreements = analytics.reconcile()
        if disagreements:
            table(["email", "sqlite_tier", "graph_tier"], disagreements)
            print("\n  the two write-backs disagree — that is a bug, not a rounding error")
            return 1
        print(f"  {len(scores)} rows agree across both stores")
        print(f"  {len(scored)} graph nodes carry a tier; "
              f"{len(scores) - len(scored)} customers have no node")
        return 0
    finally:
        analytics.close()


if __name__ == "__main__":
    raise SystemExit(main())
