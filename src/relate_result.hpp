//===----------------------------------------------------------------------===//
//                         duckdb-relate
//
// relate_result.hpp
//
// What one bound `cypher()` call produced, and the one rule that turns it into
// a table.
//
// Two transports fill this: a store opened here through Relate's C ABI, and a
// graph over HTTP. They differ in where the bytes come from and in nothing
// else — the same names, the same rows, the same type reconciliation — so the
// scan, the EXPLAIN output and every test see one shape.
//
//===----------------------------------------------------------------------===//

#pragma once

#include "duckdb/common/string.hpp"
#include "duckdb/common/types.hpp"
#include "duckdb/common/types/value.hpp"
#include "duckdb/common/vector.hpp"

namespace duckdb {

//! Everything one bound call produced. Immutable after bind, so every scan
//! thread and every Copy() shares it.
struct RelateResultData {
	//! The path the caller gave: a store on disk, `:memory:`, or a graph URL.
	string path;
	string statement;
	//! The engine's statement kind — "r" for a read, anything else for a write.
	string query_type;
	vector<string> names;
	vector<LogicalType> types;
	vector<vector<Value>> rows;
	double elapsed_ms = 0;
	//! Whether the rows came from a graph over HTTP rather than a store here.
	bool remote = false;
};

//! Give every column one DuckDB type and cast its values to it.
//!
//! A result's rows can disagree about a type — a NULL here, a FLOAT where an
//! INT was — so the column is unified first and each value is cast once. The
//! rule lives in one place because both transports must answer the same way:
//! a query run locally and the same query run against a graph over the wire
//! cannot produce two different schemas.
void RelateSettleTypes(RelateResultData &result);

} // namespace duckdb
