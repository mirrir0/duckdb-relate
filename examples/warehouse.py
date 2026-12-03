"""The operational store: a SQLite database, managed with the standard library.

Nothing here goes through DuckDB. This is the system of record — orders and
customers — and the point of the example is that DuckDB reads it *and* writes to
it later without either side knowing about the other's schema.

    warehouse = Warehouse(data_dir / "warehouse.db")
    warehouse.seed()
    warehouse.scores()          # what DuckDB wrote back
"""

from __future__ import annotations

import sqlite3
from contextlib import contextmanager
from dataclasses import dataclass
from pathlib import Path

# --------------------------------------------------------------------------
# The data
# --------------------------------------------------------------------------

#: (id, name, email, country) — the join key across the three stores is `email`.
CUSTOMERS = [
    (1, "Ada Lovelace", "ada@example.com", "GB"),
    (2, "Grace Hopper", "grace@example.com", "US"),
    (3, "Alan Turing", "alan@example.com", "GB"),
    (4, "Edsger Dijkstra", "edsger@example.com", "NL"),
    (5, "Barbara Liskov", "barbara@example.com", "US"),
    (6, "Katherine Johnson", "katherine@example.com", "US"),
]

#: (customer_id, amount, placed_on) — ids are assigned by SQLite.
ORDERS = [
    (1, 120.00, "2024-01-04"),
    (1, 210.50, "2024-01-19"),
    (1, 99.99, "2024-02-02"),
    (1, 340.00, "2024-03-11"),
    (2, 75.00, "2024-01-07"),
    (2, 88.25, "2024-02-14"),
    (2, 410.00, "2024-03-02"),
    (3, 55.00, "2024-01-22"),
    (3, 61.40, "2024-02-28"),
    (4, 130.00, "2024-02-06"),
    (4, 145.75, "2024-03-19"),
    (5, 22.00, "2024-03-05"),
    (6, 260.00, "2024-01-30"),
    (6, 15.50, "2024-03-21"),
]

SCHEMA = """
CREATE TABLE customers (
    id      INTEGER PRIMARY KEY,
    name    TEXT NOT NULL,
    email   TEXT NOT NULL UNIQUE,
    country TEXT NOT NULL
);

CREATE TABLE orders (
    id          INTEGER PRIMARY KEY AUTOINCREMENT,
    customer_id INTEGER NOT NULL REFERENCES customers(id),
    amount      REAL NOT NULL,
    placed_on   TEXT NOT NULL
);

-- Written by DuckDB, not by this file. It exists so the write-back has a
-- destination; the shape is DuckDB's, not SQLite's.
CREATE TABLE customer_scores (
    email    TEXT PRIMARY KEY,
    spend    REAL NOT NULL,
    orders   INTEGER NOT NULL,
    followers INTEGER NOT NULL,
    tier     TEXT NOT NULL
);
"""


@dataclass
class Score:
    """One row of what the analytics system computed."""

    email: str
    name: str
    country: str
    spend: float
    orders: int
    followers: int
    tier: str


# --------------------------------------------------------------------------
# The store
# --------------------------------------------------------------------------


class Warehouse:
    def __init__(self, path: str | Path) -> None:
        self.path = Path(path)
        self.path.parent.mkdir(parents=True, exist_ok=True)

    @contextmanager
    def session(self):
        """A connection that commits on success and always closes."""
        connection = sqlite3.connect(self.path)
        connection.row_factory = sqlite3.Row
        connection.execute("PRAGMA foreign_keys = ON")
        try:
            yield connection
            connection.commit()
        finally:
            connection.close()

    def seed(self) -> None:
        """(Re)create the schema and load the seed rows."""
        with self.session() as connection:
            connection.executescript(
                "DROP TABLE IF EXISTS customer_scores;"
                "DROP TABLE IF EXISTS orders;"
                "DROP TABLE IF EXISTS customers;"
            )
            connection.executescript(SCHEMA)
            connection.executemany(
                "INSERT INTO customers (id, name, email, country) VALUES (?, ?, ?, ?)",
                CUSTOMERS,
            )
            connection.executemany(
                "INSERT INTO orders (customer_id, amount, placed_on) VALUES (?, ?, ?)",
                ORDERS,
            )

    def summary(self) -> list[sqlite3.Row]:
        """What SQLite itself thinks the operational picture is."""
        with self.session() as connection:
            return connection.execute(
                """
                SELECT c.name,
                       c.country,
                       count(o.id)              AS orders,
                       coalesce(sum(o.amount), 0) AS spend
                FROM customers c
                LEFT JOIN orders o ON o.customer_id = c.id
                GROUP BY c.id
                ORDER BY spend DESC
                """
            ).fetchall()

    def scores(self) -> list[sqlite3.Row]:
        """The table DuckDB wrote. Read with sqlite3, so nothing DuckDB-shaped
        is in the way of believing it."""
        with self.session() as connection:
            return connection.execute(
                "SELECT * FROM customer_scores ORDER BY spend DESC, email"
            ).fetchall()
