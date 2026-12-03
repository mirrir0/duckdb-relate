//===----------------------------------------------------------------------===//
//                         duckdb-relate
//
// relate_types.hpp
//
// Relate's value model → DuckDB's.
//
//===----------------------------------------------------------------------===//

#pragma once

#include "duckdb/common/types.hpp"
#include "duckdb/common/types/value.hpp"
#include "relate_ffi.hpp"

namespace duckdb {

//! The value, as a DuckDB Value.
//!
//! Entities — NODE, RELATIONSHIP, PATH — are refused with a message that names
//! the fix. A faithful type for one is a STRUCT carrying a recursively unified
//! property map, and a lossy stand-in (VARCHAR, JSON) would be worse than the
//! error: it would look like it worked.
Value RelateValue(relate_value value);

//! Unify two types observed in the same column or the same Cypher map. Returns
//! false when they cannot be reconciled, leaving `result` untouched.
bool RelateTryUnify(const LogicalType &left, const LogicalType &right, LogicalType &result);

//! As above, but a refusal is an exception naming both types.
LogicalType RelateUnify(const LogicalType &left, const LogicalType &right);

} // namespace duckdb
