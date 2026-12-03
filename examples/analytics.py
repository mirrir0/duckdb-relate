"""The analytics system: one DuckDB session that sees both stores at once.

That is the whole idea. SQLite is attached as a catalog, Relate is a table
function, and a single SQL statement joins them. Nothing is exported, nothing is
copied into an intermediate file, and the write-back goes out the same way it
came in: an INSERT into the attached SQLite catalog, and a `SET` in Cypher.
"""

from __future__ import annotations

from pathlib import Path

import duckdb

from graph import Graph, sql_literal
from warehouse import Score


class Analytics:
    def __init__(
        self,
        extension: str | Path,
        warehouse_path: str | Path,
        graph_path: str | Path,
    ) -> None:
        self.connection = duckdb.connect(
            # The extension is a local build, not a signed one from a repository.
            config={"allow_unsigned_extensions": "true"}
        )
        self.connection.execute(f"LOAD {sql_literal(str(extension))}")
        self._attach_sqlite(warehouse_path)
        self.graph = Graph(self.connection, graph_path)

    def _attach_sqlite(self, path: str | Path) -> None:
        try:
            self.connection.execute("INSTALL sqlite")
        except duckdb.Error as error:  # pragma: no cover - environment dependent
            raise RuntimeError(
                "DuckDB's sqlite extension is not installed and could not be fetched. "
                "It is downloaded on first use, so this needs network once; after that "
                "it is cached in ~/.duckdb/extensions."
            ) from error
        self.connection.execute("LOAD sqlite")
        self.connection.execute(
            f"ATTACH {sql_literal(str(path))} AS warehouse (TYPE sqlite)"
        )

    # -- the cross-store query -------------------------------------------

    def scores(self) -> list[Score]:
        """One statement: spend from SQLite, followers from Relate, joined on email."""
        sql = f"""
            WITH spend AS (
                SELECT c.email,
                       c.name,
                       c.country,
                       coalesce(sum(o.amount), 0) AS spend,
                       count(o.id)                AS orders
                FROM warehouse.customers c
                LEFT JOIN warehouse.orders o ON o.customer_id = c.id
                GROUP BY ALL
            ),
            social AS (
                SELECT email, followers
                FROM cypher(
                    {sql_literal(str(self.graph.path))},
                    'MATCH (p:Person) OPTIONAL MATCH (p)<-[:FOLLOWS]-(f:Person)
                     RETURN p.email AS email, count(f) AS followers'
                )
            )
            SELECT s.email,
                   s.name,
                   s.country,
                   s.spend,
                   s.orders,
                   coalesce(g.followers, 0) AS followers,
                   CASE
                       WHEN s.spend >= 400 AND coalesce(g.followers, 0) >= 2 THEN 'vip'
                       WHEN s.spend >= 100 THEN 'regular'
                       ELSE 'casual'
                   END AS tier
            FROM spend s
            LEFT JOIN social g USING (email)
            ORDER BY s.spend DESC, s.email
        """
        return [Score(*row) for row in self.connection.execute(sql).fetchall()]

    # -- the write-back ---------------------------------------------------

    def publish_to_sqlite(self, scores: list[Score]) -> int:
        """Replace the scores table through the attached catalog."""
        self.connection.execute("DELETE FROM warehouse.customer_scores")
        self.connection.executemany(
            "INSERT INTO warehouse.customer_scores (email, spend, orders, followers, tier) "
            "VALUES (?, ?, ?, ?, ?)",
            [(s.email, s.spend, s.orders, s.followers, s.tier) for s in scores],
        )
        return len(scores)

    def publish_to_graph(self, scores: list[Score]) -> int:
        """Set a property on each node, one statement per person."""
        written = 0
        for score in scores:
            self.graph.set_score(score.email, score.spend, score.tier)
            written += 1
        return written

    # -- did both writes land, and do they agree? -------------------------

    def reconcile(self) -> list[tuple]:
        """Join the two write-backs to each other.

        Both sides were written from the same rows in the same session, so any
        disagreement is a bug in the write path rather than in the analysis —
        which is exactly what makes this worth running.
        """
        sql = f"""
            SELECT s.email, s.tier AS sqlite_tier, g.tier AS graph_tier
            FROM warehouse.customer_scores s
            JOIN cypher(
                {sql_literal(str(self.graph.path))},
                'MATCH (p:Person) RETURN p.email AS email, p.tier AS tier'
            ) g ON g.email = s.email
            WHERE s.tier IS DISTINCT FROM g.tier
        """
        return self.connection.execute(sql).fetchall()

    def close(self) -> None:
        self.connection.close()
