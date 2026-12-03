/*
 * make-fixture — write the test store `test/data/social.rl`.
 *
 * Compiled against Relate's own C ABI and linked against the same static
 * library the extension links, so the fixture is written by exactly the code
 * that reads it back. `make fixture` builds and runs this; the resulting `.rl`
 * file is committed, and the tests read it.
 *
 * The extension itself only ever opens stores read-only — a fixture writer is
 * a tool, not a surface.
 */

#include <stdio.h>
#include <string.h>

#include "relate.h"

static int report(const char *what, char *error_json) {
	fprintf(stderr, "%s: %s\n", what, error_json ? error_json : "no detail");
	if (error_json) {
		relate_free_string(error_json);
	}
	return 1;
}

static int run(relate_connection conn, const char *cypher) {
	char *error_json = NULL;
	relate_query_result result = NULL;
	if (relate_query_params(conn, cypher, NULL, &result, &error_json) != RELATE_OK) {
		return report(cypher, error_json);
	}
	if (result && relate_result_is_error(result)) {
		const char *detail = relate_result_error_json(result);
		fprintf(stderr, "%s: %s\n", cypher, detail ? detail : "no detail");
		relate_destroy_result(result);
		return 1;
	}
	if (result) {
		relate_destroy_result(result);
	}
	return 0;
}

int main(int argc, char **argv) {
	if (argc < 2) {
		fprintf(stderr, "usage: %s <store.rl>\n", argv[0]);
		return 2;
	}
	const char *path = argv[1];
	char *error_json = NULL;

	relate_database db = NULL;
	if (relate_database_open(path, &db, &error_json) != RELATE_OK) {
		return report("open", error_json);
	}

	relate_connection conn = NULL;
	if (relate_connect_namespace(db, NULL, &conn, &error_json) != RELATE_OK) {
		relate_database_close(db);
		return report("connect", error_json);
	}

	static const char *const statements[] = {
	    "CREATE (ada:Person {name: 'Ada', age: 36, active: true})",
	    "CREATE (grace:Person {name: 'Grace', age: 45, active: true})",
	    "CREATE (alan:Person {name: 'Alan', age: 41, active: false})",
	    "CREATE (edsger:Person {name: 'Edsger', age: 72, active: false})",
	    "MATCH (a:Person {name: 'Ada'}), (g:Person {name: 'Grace'}) CREATE (a)-[:FOLLOWS {since: 2019}]->(g)",
	    "MATCH (g:Person {name: 'Grace'}), (e:Person {name: 'Edsger'}) CREATE (g)-[:FOLLOWS {since: 2021}]->(e)",
	    "MATCH (a:Person {name: 'Alan'}), (g:Person {name: 'Grace'}) CREATE (a)-[:FOLLOWS {since: 2020}]->(g)",
	    "MATCH (a:Person {name: 'Ada'}) SET a.tags = ['math', 'navy'], a.rating = 4.5",
	    NULL};

	for (int i = 0; statements[i]; i++) {
		if (run(conn, statements[i]) != 0) {
			relate_disconnect(conn);
			relate_database_close(db);
			return 1;
		}
	}

	// Fold the write-ahead log into the bundle before closing, so what lands on
	// disk is one checkpointed store rather than a store plus a sidecar.
	if (relate_checkpoint(db, &error_json) != RELATE_OK) {
		relate_disconnect(conn);
		relate_database_close(db);
		return report("checkpoint", error_json);
	}

	relate_disconnect(conn);
	relate_database_close(db);
	printf("wrote %s\n", path);
	return 0;
}
