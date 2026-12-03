"""The social graph: a Relate `.rl` store, managed through DuckDB.

There is no Python client for Relate, and that is the point of the example: the
DuckDB extension *is* the client. Every statement here is Cypher sent through
`cypher(path, statement, 'read_write')`.

Two escaping rules, both visible below:

  * a Cypher statement is a string literal inside SQL, so `'` doubles;
  * `cypher()` takes constants, not `?` parameters — its arguments are read at
    bind, before DuckDB has evaluated anything. So values going into the graph
    are inlined as Cypher literals by `cypher_literal()`. Parameter binding is
    the next thing this extension needs; until then this is the honest stand-in.
"""

from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path

import duckdb

#: (name, email, handle) — `email` is the join key back to SQLite.
PEOPLE = [
    ("Ada Lovelace", "ada@example.com", "ada"),
    ("Grace Hopper", "grace@example.com", "grace"),
    ("Alan Turing", "alan@example.com", "alan"),
    ("Edsger Dijkstra", "edsger@example.com", "edsger"),
    ("Barbara Liskov", "barbara@example.com", "barbara"),
    ("Katherine Johnson", "katherine@example.com", "katherine"),
]

#: (follower, followed) — asymmetric, so follower counts differ.
FOLLOWS = [
    ("ada@example.com", "grace@example.com"),
    ("alan@example.com", "grace@example.com"),
    ("barbara@example.com", "ada@example.com"),
    ("katherine@example.com", "ada@example.com"),
    ("grace@example.com", "edsger@example.com"),
    ("edsger@example.com", "ada@example.com"),
]


# --------------------------------------------------------------------------
# Escaping — see the module docstring
# --------------------------------------------------------------------------


def sql_literal(text: str) -> str:
    """A SQL string literal: single quotes double."""
    return "'" + text.replace("'", "''") + "'"


def cypher_literal(value: object) -> str:
    """A Cypher literal, for a value going *into* a statement."""
    if value is None:
        return "null"
    if isinstance(value, bool):
        return "true" if value else "false"
    if isinstance(value, (int, float)):
        return repr(value)
    if isinstance(value, str):
        escaped = value.replace("\\", "\\\\").replace("'", "\\'")
        return f"'{escaped}'"
    raise TypeError(f"cannot inline {type(value).__name__} into a Cypher statement")


@dataclass
class Person:
    name: str
    email: str
    handle: str
    followers: int
    spend: float | None
    tier: str | None


class Graph:
    """The `.rl` store, driven through an existing DuckDB connection."""

    def __init__(self, connection: duckdb.DuckDBPyConnection, path: str | Path) -> None:
        self.connection = connection
        self.path = Path(path)
        self.path.parent.mkdir(parents=True, exist_ok=True)

    # -- plumbing ---------------------------------------------------------

    def run(self, statement: str, write: bool = True) -> list[tuple]:
        """Run one Cypher statement and return its rows.

        A statement with no `RETURN` has no columns, so the extension answers
        with one `stats` column holding Relate's mutation counters.
        """
        mode = "read_write" if write else "read_only"
        sql = (
            f"SELECT * FROM cypher({sql_literal(str(self.path))}, "
            f"{sql_literal(statement)}, {sql_literal(mode)})"
        )
        return self.connection.execute(sql).fetchall()

    # -- managing the graph ----------------------------------------------

    def seed(self) -> None:
        """(Re)create the graph. Idempotent: run it as often as you like."""
        self.run("MATCH (n:Person) DETACH DELETE n")
        for name, email, handle in PEOPLE:
            self.run(
                "CREATE (p:Person {"
                f"name: {cypher_literal(name)}, "
                f"email: {cypher_literal(email)}, "
                f"handle: {cypher_literal(handle)}}})"
            )
        for follower, followed in FOLLOWS:
            self.run(
                f"MATCH (a:Person {{email: {cypher_literal(follower)}}}), "
                f"(b:Person {{email: {cypher_literal(followed)}}}) "
                "CREATE (a)-[:FOLLOWS]->(b)"
            )

    def people(self) -> list[Person]:
        rows = self.run(
            "MATCH (p:Person) "
            "OPTIONAL MATCH (p)<-[:FOLLOWS]-(f:Person) "
            "RETURN p.name AS name, p.email AS email, p.handle AS handle, "
            "count(f) AS followers, p.spend AS spend, p.tier AS tier "
            "ORDER BY name",
            write=False,
        )
        return [Person(*row) for row in rows]

    # -- what DuckDB writes into the graph --------------------------------

    def set_score(self, email: str, spend: float, tier: str) -> None:
        self.run(
            f"MATCH (p:Person {{email: {cypher_literal(email)}}}) "
            f"SET p.spend = {cypher_literal(spend)}, p.tier = {cypher_literal(tier)}"
        )
