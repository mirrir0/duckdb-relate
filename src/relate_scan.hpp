//===----------------------------------------------------------------------===//
//                         duckdb-relate
//
// relate_scan.hpp
//
// `cypher(path, statement)` — open a Relate store, run one statement, return
// its rows.
//
// The shape of the implementation follows from one fact about Relate's C ABI:
// a query result is already fully materialized. There is no cursor to stream,
// so there is nothing to gain from running the statement at execution time —
// we run it at bind, take the column names and types from it, and keep the rows.
// That also makes the scan trivially parallel and thread-safe: the rows are
// immutable once bound, and no Relate connection outlives bind (Relate's
// threading contract forbids sharing one).
//
//===----------------------------------------------------------------------===//

#pragma once

#include "duckdb/function/table_function.hpp"

namespace duckdb {

//! The bind callback for `cypher(path, statement)`.
unique_ptr<FunctionData> RelateBind(ClientContext &context, TableFunctionBindInput &input,
                                    vector<LogicalType> &return_types, vector<Identifier> &names);

//! The global init callback. One row cursor, shared by every thread.
unique_ptr<GlobalTableFunctionState> RelateInitGlobal(ClientContext &context, TableFunctionInitInput &input);

//! The scan callback.
void RelateScan(ClientContext &context, TableFunctionInput &data, DataChunk &output);

//! EXPLAIN output: the path, the Cypher, and what Relate cost to run it.
InsertionOrderPreservingMap<string> RelateScanToString(TableFunctionToStringInput &input);

} // namespace duckdb
