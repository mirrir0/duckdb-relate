#!/usr/bin/env bash
#
# The round trip, against a host that is really running.
#
# Every other test in this repository runs in-process. This one does not: it
# starts a durelate host, creates a graph, and drives it from the DuckDB CLI
# over HTTP — the same binary, the same extension, the same statement text a
# user would type. A transport tested only in a mock is a transport that has
# never been asked to open a socket.
#
#   ./test/remote/run.sh                 # starts ../durelate on port 8799
#   DURELATE_BASE=http://… ./test/remote/run.sh   # uses a host already up
#
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)

cli=$root/build/release/duckdb
extension=$root/build/release/extension/relate/relate.duckdb_extension
if [ ! -x "$cli" ] || [ ! -f "$extension" ]; then
	echo "build first: make release" >&2
	exit 1
fi

admin=${DURELATE_ADMIN_TOKEN:-local-operator-token}
base=${DURELATE_BASE:-}
host_pid=""
log=""

cleanup() {
	if [ -n "$host_pid" ]; then
		kill "$host_pid" 2>/dev/null || true
		wait "$host_pid" 2>/dev/null || true
	fi
	if [ -n "$log" ]; then
		rm -f "$log"
	fi
}
trap cleanup EXIT

# ── the host ───────────────────────────────────────────────────────────────
if [ -z "$base" ]; then
	durelate=${DURELATE_DIR:-$root/../durelate}
	if [ ! -d "$durelate" ]; then
		echo "no durelate checkout at $durelate — set DURELATE_DIR or DURELATE_BASE" >&2
		exit 1
	fi
	port=${DURELATE_PORT:-8799}
	base=http://127.0.0.1:$port
	log=$(mktemp)
	(
		cd "$durelate"
		exec env ADMIN_TOKEN="$admin" ./node_modules/.bin/wrangler dev --config wrangler.jsonc --port "$port"
	) >"$log" 2>&1 &
	host_pid=$!
	status=000
	for _ in $(seq 1 60); do
		status=$(curl -s -o /dev/null -w '%{http_code}' "$base/graphs" || true)
		if [ "$status" != "000" ]; then
			break
		fi
		sleep 1
	done
	if [ "$status" = "000" ]; then
		echo "the host did not answer on $base" >&2
		tail -20 "$log" >&2
		exit 1
	fi
fi

# ── a tenant, and a graph of its own ───────────────────────────────────────
field() { python3 -c "import json,sys; print(json.load(sys.stdin)[\"$1\"])"; }

tenant=$(
	curl -sS -X POST "$base/tenants" -H "authorization: Bearer $admin" \
		-H 'content-type: application/json' -d '{"name":"relate-remote"}' | field key
)
graph=$(
	curl -sS -X POST "$base/graphs" -H "authorization: Bearer $tenant" \
		-H 'content-type: application/json' -d '{"name":"people","engine":"relate"}'
)
id=$(printf '%s' "$graph" | field id)
token=$(printf '%s' "$graph" | field token)
url=$base/graphs/$id

# ── the statements ─────────────────────────────────────────────────────────
sql=$(mktemp)
sed -e "s|@EXT@|$extension|g" -e "s|@URL@|$url|g" -e "s|@TOKEN@|$token|g" "$here/graph.sql" >"$sql"
trap 'cleanup; rm -f "$sql"' EXIT

out=$("$cli" -unsigned -no-agent -f "$sql" 2>&1) || true
if ! diff -u "$here/graph.expected" <(printf '%s\n' "$out"); then
	echo "" >&2
	echo "the round trip did not match graph.expected" >&2
	exit 1
fi

# ── the refusal the mode buys ──────────────────────────────────────────────
# Read-only is not a client-side guess: the graph refuses the write itself, so
# the check is that its refusal is what comes back.
refusal=$(
	"$cli" -unsigned -no-agent -c "LOAD '$extension'; SET relate_token='$token';
		SELECT * FROM cypher('$url', 'CREATE (n:Nope)');" 2>&1 || true
)
if ! printf '%s' "$refusal" | grep -q 'AccessMode'; then
	echo "a write without 'read_write' must be refused by the graph, got:" >&2
	printf '%s\n' "$refusal" >&2
	exit 1
fi

echo "remote ok: cypher read and write against $url, joined with a local table"
