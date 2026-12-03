//===----------------------------------------------------------------------===//
//                         duckdb-relate
//
// relate_ffi.hpp
//
// Owning handles over Relate's C ABI, and the two things its header makes easy
// to get wrong: which of the two error channels a failure arrives on, and who
// owns every string it hands back.
//
//===----------------------------------------------------------------------===//

#pragma once

#include "duckdb/common/exception.hpp"
#include "duckdb/common/string.hpp"
#include "duckdb/common/unique_ptr.hpp"
#include "duckdb/common/vector.hpp"

#include <memory>

// Relate's typed ABI v2. Plain C, no namespace.
extern "C" {
#include "relate.h"
}

namespace duckdb {

//===--------------------------------------------------------------------===//
// The error shape
//===--------------------------------------------------------------------===//

//! Relate reports one error shape, as JSON:
//!   {"code":"<Neo4j status code>","gql_status":"<GQLSTATUS>","stage":"compile|runtime|internal",
//!    "retryable":<bool>,"kind":"<binding kind>","message":"<message>"}
//!
//! `message` and `code` are what a human needs; the rest is for a driver. This
//! reads a single top-level string field out of that object without pulling a
//! JSON library into a DuckDB extension — the shape is fixed and flat, so a
//! scan is the whole parser. Returns an empty string when the field is absent.
string RelateJsonStringField(const string &json, const string &key);

//! Render the engine's error JSON as `<code>: <message>` (or the raw JSON when
//! the shape is not what we expect — never swallow the detail).
string RelateErrorText(const string &error_json);

//! A caller-owned string returned by Relate (an `error_json` out-param). Freed
//! on scope exit; `relate_free_string` is the only correct way to free it.
class RelateOwnedString {
public:
	RelateOwnedString() = default;
	~RelateOwnedString() {
		if (ptr) {
			relate_free_string(ptr);
		}
	}
	RelateOwnedString(const RelateOwnedString &) = delete;
	RelateOwnedString &operator=(const RelateOwnedString &) = delete;

	//! Take ownership of what a Relate call wrote into an out-param.
	void Reset(char *value) {
		if (ptr) {
			relate_free_string(ptr);
		}
		ptr = value;
	}
	//! Release ownership (used when the callee expects to fill the pointer).
	char **Out() {
		Reset(nullptr);
		return &ptr;
	}
	bool HasValue() const {
		return ptr != nullptr;
	}
	string Str() const {
		return ptr ? string(ptr) : string();
	}
	//! The rendered error, or an empty string when the callee reported none.
	string Text() const {
		return RelateErrorText(Str());
	}

private:
	char *ptr = nullptr;
};

//! Throw a DuckDB exception carrying Relate's error text. `what` names the call
//! that failed, so a stack of them is readable: "relate_query: Neo.ClientError...".
//! `RelateThrow` is for a statement or value that could not be produced;
//! `RelateThrowIO` is for a store that could not be opened or connected to.
[[noreturn]] void RelateThrow(const string &what, const string &error_text);
[[noreturn]] void RelateThrowIO(const string &what, const string &error_text);

//===--------------------------------------------------------------------===//
// Handles
//===--------------------------------------------------------------------===//

//! A Relate database handle. Relate's threading contract allows one to be shared
//! across threads; ours is shared through the object cache and never mutated.
class RelateDatabase {
public:
	RelateDatabase() = default;
	~RelateDatabase();
	RelateDatabase(const RelateDatabase &) = delete;
	RelateDatabase &operator=(const RelateDatabase &) = delete;

	//! Open (or create) a store writable. Callers that only read must use OpenReadOnly.
	static unique_ptr<RelateDatabase> Open(const string &uri);
	//! Open an existing store read-only. Does NOT create a missing store — a
	//! mistyped path is an error, never an empty graph.
	static unique_ptr<RelateDatabase> OpenReadOnly(const string &uri);

	relate_database Get() const {
		return db;
	}

	//! Fold the write-ahead log into the store. A bundle has no background
	//! checkpoint thread, so a writable statement is only durable once this has
	//! run; the read path never needs it.
	void Checkpoint();

private:
	static unique_ptr<RelateDatabase> OpenInternal(const string &uri, bool read_only);

	relate_database db = nullptr;
};

//! A Relate connection. MUST NOT be shared across threads: every call on one
//! has to be serialized by the caller. We open one per bind and close it there,
//! so the rule holds by construction.
class RelateConnection {
public:
	explicit RelateConnection(relate_database db, const char *name = nullptr);
	~RelateConnection();
	RelateConnection(const RelateConnection &) = delete;
	RelateConnection &operator=(const RelateConnection &) = delete;

	relate_connection Get() const {
		return conn;
	}

private:
	relate_connection conn = nullptr;
};

//! A materialized query result. Values it hands out are owned by it and are
//! invalid after destruction.
class RelateResult {
public:
	RelateResult() = default;
	~RelateResult();
	RelateResult(const RelateResult &) = delete;
	RelateResult &operator=(const RelateResult &) = delete;

	void Reset(relate_query_result result) {
		if (res) {
			relate_destroy_result(res);
		}
		res = result;
	}
	relate_query_result Get() const {
		return res;
	}
	bool IsError() const {
		return res && relate_result_is_error(res) != 0;
	}
	//! The statement's failure, rendered. Empty when the result is not an error.
	string ErrorText() const;

	int64_t ColumnCount() const {
		return relate_column_count(res);
	}
	int64_t RowCount() const {
		return relate_row_count(res);
	}
	const char *ColumnName(int64_t col) const {
		return relate_column_name(res, col);
	}
	//! "r" (read), "w" (write), "rw" (read-write) or "s" (schema).
	string QueryType() const {
		auto type = relate_result_query_type(res);
		return type ? string(type) : string();
	}
	double ElapsedMs() const {
		return relate_result_elapsed_ms(res);
	}
	//! The statement's mutation counters, as a JSON object string.
	string Stats() const {
		auto stats = relate_result_stats(res);
		return stats ? string(stats) : string();
	}
	relate_value ValueAt(int64_t row, int64_t col) const {
		return relate_value_at(res, row, col);
	}

private:
	relate_query_result res = nullptr;
};

} // namespace duckdb
