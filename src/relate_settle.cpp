//===----------------------------------------------------------------------===//
//                         duckdb-relate
//
// relate_settle.cpp
//
//===----------------------------------------------------------------------===//

#include "relate_settle.hpp"

#include "duckdb/common/types.hpp"

namespace duckdb {

//===--------------------------------------------------------------------===//
// Type unification
//===--------------------------------------------------------------------===//

bool RelateTryUnify(const LogicalType &left, const LogicalType &right, LogicalType &result) {
	if (left.id() == LogicalTypeId::SQLNULL) {
		result = right;
		return true;
	}
	if (right.id() == LogicalTypeId::SQLNULL) {
		result = left;
		return true;
	}
	if (left == right) {
		result = left;
		return true;
	}
	if (left.id() == LogicalTypeId::LIST && right.id() == LogicalTypeId::LIST) {
		LogicalType child;
		if (!RelateTryUnify(ListType::GetChildType(left), ListType::GetChildType(right), child)) {
			return false;
		}
		result = LogicalType::LIST(child);
		return true;
	}
	if (left.id() == LogicalTypeId::MAP && right.id() == LogicalTypeId::MAP) {
		LogicalType child;
		if (!RelateTryUnify(MapType::ValueType(left), MapType::ValueType(right), child)) {
			return false;
		}
		result = LogicalType::MAP(LogicalType::VARCHAR, child);
		return true;
	}
	return LogicalType::DefaultTryGetMaxLogicalTypeUnchecked(left, right, result);
}

LogicalType RelateUnify(const LogicalType &left, const LogicalType &right) {
	LogicalType result;
	if (!RelateTryUnify(left, right, result)) {
		throw InvalidInputException("relate: cannot reconcile %s and %s in one column", left.ToString(),
		                            right.ToString());
	}
	return result;
}

//===--------------------------------------------------------------------===//
// Column types
//===--------------------------------------------------------------------===//

void RelateSettleTypes(RelateResultData &result) {
	const auto column_count = result.names.size();
	result.types.resize(column_count);
	for (idx_t col = 0; col < column_count; col++) {
		LogicalType column_type = LogicalType::SQLNULL;
		bool reconcilable = true;
		for (auto &row : result.rows) {
			LogicalType next;
			if (!RelateTryUnify(column_type, row[col].type(), next)) {
				reconcilable = false;
				break;
			}
			column_type = next;
		}
		if (!reconcilable) {
			// Only a MAP is expected here: a Cypher map is heterogeneous by
			// design, so a column of them keeps its shape and its values become
			// text — the column's type says so. Anything else that cannot be
			// reconciled is a refusal: guessing a type would be worse.
			bool all_maps = true;
			for (auto &row : result.rows) {
				if (row[col].type().id() != LogicalTypeId::MAP) {
					all_maps = false;
					break;
				}
			}
			if (!all_maps) {
				throw InvalidInputException("relate: column \"%s\" cannot be given one DuckDB type", result.names[col]);
			}
			column_type = LogicalType::MAP(LogicalType::VARCHAR, LogicalType::VARCHAR);
		}
		if (column_type.id() == LogicalTypeId::SQLNULL) {
			// Every row was NULL: the statement's own type said nothing, so
			// name it as text rather than inventing one.
			column_type = LogicalType::VARCHAR;
		}
		result.types[col] = column_type;
		for (auto &row : result.rows) {
			auto &cell = row[col];
			if (cell.type() != column_type) {
				cell = cell.DefaultCastAs(column_type);
			}
		}
	}
}

} // namespace duckdb
