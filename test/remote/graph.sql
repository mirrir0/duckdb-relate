-- The round trip this extension exists for: Cypher read and write against a
-- graph that lives on a host, joined with data that never leaves this machine.
--
-- `@EXT@`, `@URL@` and `@TOKEN@` are substituted by run.sh.

LOAD '@EXT@';

-- The credential is scoped to the graph, so nothing global decides where a
-- statement goes: the URL does.
CREATE SECRET social (TYPE relate, TOKEN '@TOKEN@', SCOPE '@URL@');

-- ---- write: declare a type, then two nodes and an edge ----
SELECT regexp_extract(stats, '"constraints_added":([0-9]+)', 1) AS type_declared
FROM cypher('@URL@', 'ALTER CURRENT GRAPH TYPE SET {
    (:Person => :Entity {name :: STRING, age :: INTEGER}),
    (:Person =>)-[:FOLLOWS =>]->(:Person =>)
}', 'read_write');

SELECT regexp_extract(stats, '"nodes_created":([0-9]+)', 1) AS nodes_created
FROM cypher('@URL@', 'CREATE (n:Person:Entity {name: "Ada", age: 36})', 'read_write');

SELECT regexp_extract(stats, '"nodes_created":([0-9]+)', 1) AS nodes_created
FROM cypher('@URL@', 'CREATE (n:Person:Entity {name: "Grace", age: 45})', 'read_write');

SELECT regexp_extract(stats, '"relationships_created":([0-9]+)', 1) AS edges_created
FROM cypher('@URL@', 'MATCH (a:Person {name: "Ada"}), (g:Person {name: "Grace"}) CREATE (a)-[:FOLLOWS]->(g)', 'read_write');

-- ---- read: the graph's traversal, joined with a table on this machine ----
CREATE TABLE staff(name VARCHAR, team VARCHAR);
INSERT INTO staff VALUES ('Ada', 'core'), ('Grace', 'core'), ('Linus', 'kernel');

SELECT p.name, p.age, p.followers, s.team
FROM cypher('@URL@', '
    MATCH (p:Person)
    OPTIONAL MATCH (p)<-[:FOLLOWS]-(f)
    RETURN p.name AS name, p.age AS age, count(f) AS followers
    ORDER BY name') AS p
JOIN staff s USING (name)
ORDER BY p.age;

-- ---- write again: a SET, then read it back ----
-- The fallback credential: a session that means one graph can say so once.
SET relate_token='@TOKEN@';

SELECT regexp_extract(stats, '"properties_set":([0-9]+)', 1) AS properties_set
FROM cypher('@URL@', 'MATCH (p:Person {name: "Ada"}) SET p.age = 37', 'read_write');

SELECT age FROM cypher('@URL@', 'MATCH (p:Person {name: "Ada"}) RETURN p.age AS age');

-- ---- the wire and the ABI agree on types ----
-- The same statement, run on this machine and run on the graph, has to produce
-- the same schema: a query does not mean two things depending on where it ran.
WITH remote AS (
    DESCRIBE SELECT * FROM cypher('@URL@', '
        RETURN 1 AS i, 1.5 AS f, "s" AS s, true AS b, null AS n, [1,2] AS l,
               {a:1} AS m, {a:1,b:"x"} AS mh, date("2024-01-01") AS d,
               localtime("10:00:00") AS lt, localdatetime("2024-01-01T10:00:00") AS ldt,
               datetime("2024-01-01T10:00:00+02:00") AS dt, point({x:1,y:2}) AS p,
               duration("P1Y2M3DT4H5M6.789S") AS du, 22.0 AS fl, -7 AS neg')
), local AS (
    DESCRIBE SELECT * FROM cypher(':memory:', '
        RETURN 1 AS i, 1.5 AS f, "s" AS s, true AS b, null AS n, [1,2] AS l,
               {a:1} AS m, {a:1,b:"x"} AS mh, date("2024-01-01") AS d,
               localtime("10:00:00") AS lt, localdatetime("2024-01-01T10:00:00") AS ldt,
               datetime("2024-01-01T10:00:00+02:00") AS dt, point({x:1,y:2}) AS p,
               duration("P1Y2M3DT4H5M6.789S") AS du, 22.0 AS fl, -7 AS neg')
)
SELECT count(*) AS columns_with_a_different_type
FROM remote r
JOIN local l USING (column_name)
WHERE r.column_type <> l.column_type;
