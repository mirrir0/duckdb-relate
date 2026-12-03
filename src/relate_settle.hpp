//===----------------------------------------------------------------------===//
//                         duckdb-relate
//
// relate_settle.hpp
//
// The column-type rules, with no dependency on Relate's C ABI.
//
// These live apart from `relate_types.*` because there are two builds of this
// extension: one that opens a store here, and one that only reaches a graph over
// HTTP (the wasm module inside a durelate host). The second has no C ABI to link
// and must still answer with the same schema as the first, so the rule that
// decides a column's type cannot be on the far side of that line.
//
//===----------------------------------------------------------------------===//

#pragma once

#include "duckdb/common/types.hpp"
#include "duckdb/common/types/value.hpp"

#include "relate_result.hpp"

namespace duckdb {

//! Unify two types observed in the same column or the same Cypher map. Returns
//! false when they cannot be reconciled, leaving `result` untouched.
bool RelateTryUnify(const LogicalType &left, const LogicalType &right, LogicalType &result);

//! As above, but a refusal is an exception naming both types.
LogicalType RelateUnify(const LogicalType &left, const LogicalType &right);

//! Give every column of a result one DuckDB type and cast its values to it.
void RelateSettleTypes(RelateResultData &result);

} // namespace duckdb
