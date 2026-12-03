//===----------------------------------------------------------------------===//
//                         duckdb-relate
//
// relate_types.cpp
//
//===----------------------------------------------------------------------===//

#include "relate_types.hpp"

#include "duckdb/common/types/date.hpp"
#include "duckdb/common/types/datetime.hpp"
#include "duckdb/common/types/time.hpp"
#include "duckdb/common/types/timestamp.hpp"

#include "relate_result.hpp"

namespace duckdb {

//===--------------------------------------------------------------------===//
// Accessor plumbing
//===--------------------------------------------------------------------===//

//! Every Relate accessor reports an out-of-kind call as RELATE_ERROR with the
//! out-param untouched — a defined refusal, never a crash. It carries no error
//! JSON (the status is the report), so name the accessor in the message.
static void Refused(const char *what) {
	throw InvalidInputException("relate: value accessor %s refused (unexpected value kind)", what);
}

static int64_t ReadInt(relate_value value, relate_status (*accessor)(relate_value, int64_t *), const char *what) {
	int64_t out = 0;
	if (accessor(value, &out) != RELATE_OK) {
		Refused(what);
	}
	return out;
}

static int32_t ReadOffset(relate_value value) {
	auto offset = ReadInt(value, relate_value_offset_seconds, "relate_value_offset_seconds");
	if (offset > dtime_tz_t::MAX_OFFSET || offset < dtime_tz_t::MIN_OFFSET) {
		// Relate accepts ±18:00; DuckDB's TIME WITH TIME ZONE encoding holds
		// ±15:59:59. No real IANA zone is outside DuckDB's range.
		throw InvalidInputException(
		    "relate: a UTC offset of %lld seconds does not fit DuckDB's TIME WITH TIME ZONE (max ±15:59:59)",
		    static_cast<long long>(offset));
	}
	return static_cast<int32_t>(offset);
}

static string ReadString(relate_value value) {
	size_t len = 0;
	auto ptr = relate_value_string(value, &len);
	if (!ptr) {
		Refused("relate_value_string");
	}
	return string(ptr, len);
}

static LogicalType RelateVectorType(relate_value value) {
	auto dtype = relate_value_vector_dtype(value);
	string name = dtype ? string(dtype) : string();
	// INTEGER8/16/32/INTEGER vs FLOAT16/BFLOAT16/FLOAT32/FLOAT.
	return name.rfind("INTEGER", 0) == 0 ? LogicalType::LIST(LogicalType::BIGINT)
	                                     : LogicalType::LIST(LogicalType::DOUBLE);
}

static LogicalType PointType() {
	child_list_t<LogicalType> children;
	children.emplace_back("srid", LogicalType::INTEGER);
	children.emplace_back("x", LogicalType::DOUBLE);
	children.emplace_back("y", LogicalType::DOUBLE);
	children.emplace_back("z", LogicalType::DOUBLE);
	return LogicalType::STRUCT(std::move(children));
}

[[noreturn]] static void RefuseEntity(int kind) {
	const char *what = kind == RELATE_V_NODE ? "a NODE" : kind == RELATE_V_RELATIONSHIP ? "a RELATIONSHIP" : "a PATH";
	throw InvalidInputException(
	    "relate: returning %s is not supported yet — project the parts you need instead "
	    "(e.g. `RETURN n.name, elementId(n)`, or `RETURN properties(n)`)",
	    what);
}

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
// Value mapping
//===--------------------------------------------------------------------===//

static Value RelateVectorValue(relate_value value) {
	const auto dim = relate_value_vector_dim(value);
	const auto type = RelateVectorType(value);
	const bool integer = ListType::GetChildType(type).id() == LogicalTypeId::BIGINT;
	vector<Value> items;
	items.reserve(static_cast<size_t>(dim < 0 ? 0 : dim));
	for (long long i = 0; i < dim; i++) {
		if (integer) {
			int64_t out = 0;
			if (relate_value_vector_int(value, i, &out) != RELATE_OK) {
				Refused("relate_value_vector_int");
			}
			items.push_back(Value::BIGINT(out));
		} else {
			double out = 0;
			if (relate_value_vector_float(value, i, &out) != RELATE_OK) {
				Refused("relate_value_vector_float");
			}
			items.push_back(Value::DOUBLE(out));
		}
	}
	return Value::LIST(std::move(items));
}

static Value RelatePointValue(relate_value value) {
	int32_t srid = 0;
	int32_t dim = 0;
	double x = 0;
	double y = 0;
	double z = 0;
	if (relate_value_point(value, &srid, &dim, &x, &y, &z) != RELATE_OK) {
		Refused("relate_value_point");
	}
	vector<Value> fields;
	fields.push_back(Value::INTEGER(srid));
	fields.push_back(Value::DOUBLE(x));
	fields.push_back(Value::DOUBLE(y));
	fields.push_back(dim >= 3 ? Value::DOUBLE(z) : Value(LogicalType::DOUBLE));
	return Value::STRUCT(PointType(), std::move(fields));
}

//! The local wall clock, as DuckDB's microsecond timestamp. A zoned DATETIME
//! is this minus its offset — Relate reports the wall clock and the offset, and
//! DuckDB's TIMESTAMPTZ is UTC.
static timestamp_t RelateLocalTimestamp(relate_value value) {
	auto year = static_cast<int32_t>(ReadInt(value, relate_value_year, "relate_value_year"));
	auto month = static_cast<int32_t>(ReadInt(value, relate_value_month, "relate_value_month"));
	auto day = static_cast<int32_t>(ReadInt(value, relate_value_day, "relate_value_day"));
	auto hour = static_cast<int32_t>(ReadInt(value, relate_value_hour, "relate_value_hour"));
	auto minute = static_cast<int32_t>(ReadInt(value, relate_value_minute, "relate_value_minute"));
	auto second = static_cast<int32_t>(ReadInt(value, relate_value_second, "relate_value_second"));
	auto micros = static_cast<int32_t>(ReadInt(value, relate_value_nanosecond, "relate_value_nanosecond") / 1000);
	return Timestamp::FromDatetime(Date::FromDate(year, month, day), Time::FromTime(hour, minute, second, micros));
}

Value RelateValue(relate_value value) {
	const int kind = relate_value_kind(value);
	switch (kind) {
	case RELATE_V_NULL:
		return Value();
	case RELATE_V_BOOL: {
		uint8_t out = 0;
		if (relate_value_bool(value, &out) != RELATE_OK) {
			Refused("relate_value_bool");
		}
		return Value::BOOLEAN(out != 0);
	}
	case RELATE_V_INT:
		return Value::BIGINT(ReadInt(value, relate_value_int, "relate_value_int"));
	case RELATE_V_FLOAT: {
		double out = 0;
		if (relate_value_float(value, &out) != RELATE_OK) {
			Refused("relate_value_float");
		}
		return Value::DOUBLE(out);
	}
	case RELATE_V_STRING:
		return Value(ReadString(value));
	case RELATE_V_LIST: {
		vector<Value> items;
		const auto count = relate_value_list_len(value);
		items.reserve(static_cast<size_t>(count < 0 ? 0 : count));
		for (long long i = 0; i < count; i++) {
			items.push_back(RelateValue(relate_value_list_get(value, i)));
		}
		return Value::LIST(std::move(items));
	}
	case RELATE_V_MAP: {
		vector<Value> keys;
		vector<Value> values;
		const auto count = relate_value_map_len(value);
		keys.reserve(static_cast<size_t>(count < 0 ? 0 : count));
		values.reserve(static_cast<size_t>(count < 0 ? 0 : count));
		LogicalType value_type = LogicalType::SQLNULL;
		bool heterogeneous = false;
		for (long long i = 0; i < count; i++) {
			size_t len = 0;
			auto key = relate_value_map_key(value, i, &len);
			if (!key) {
				Refused("relate_value_map_key");
			}
			auto entry_value = RelateValue(relate_value_map_get(value, key));
			LogicalType next;
			if (!heterogeneous) {
				if (RelateTryUnify(value_type, entry_value.type(), next)) {
					value_type = next;
				} else {
					heterogeneous = true;
				}
			}
			keys.push_back(Value(string(key, len)));
			values.push_back(std::move(entry_value));
		}
		if (heterogeneous) {
			// A Cypher map is heterogeneous by design — `properties(n)` over a
			// node with a string and an integer property is the ordinary case.
			// DuckDB's MAP has one value type, so the values become text; the
			// column's type says so, which is what keeps this honest.
			value_type = LogicalType::VARCHAR;
			for (auto &entry_value : values) {
				if (entry_value.type() != value_type) {
					entry_value = entry_value.DefaultCastAs(value_type);
				}
			}
		}
		if (value_type.id() == LogicalTypeId::SQLNULL) {
			value_type = LogicalType::VARCHAR;
		}
		return Value::MAP(LogicalType::VARCHAR, value_type, std::move(keys), std::move(values));
	}
	case RELATE_V_POINT:
		return RelatePointValue(value);
	case RELATE_V_DATE: {
		auto year = static_cast<int32_t>(ReadInt(value, relate_value_year, "relate_value_year"));
		auto month = static_cast<int32_t>(ReadInt(value, relate_value_month, "relate_value_month"));
		auto day = static_cast<int32_t>(ReadInt(value, relate_value_day, "relate_value_day"));
		return Value::DATE(year, month, day);
	}
	case RELATE_V_LOCAL_TIME: {
		auto hour = static_cast<int32_t>(ReadInt(value, relate_value_hour, "relate_value_hour"));
		auto minute = static_cast<int32_t>(ReadInt(value, relate_value_minute, "relate_value_minute"));
		auto second = static_cast<int32_t>(ReadInt(value, relate_value_second, "relate_value_second"));
		auto micros = static_cast<int32_t>(ReadInt(value, relate_value_nanosecond, "relate_value_nanosecond") / 1000);
		return Value::TIME(hour, minute, second, micros);
	}
	case RELATE_V_TIME: {
		auto hour = static_cast<int32_t>(ReadInt(value, relate_value_hour, "relate_value_hour"));
		auto minute = static_cast<int32_t>(ReadInt(value, relate_value_minute, "relate_value_minute"));
		auto second = static_cast<int32_t>(ReadInt(value, relate_value_second, "relate_value_second"));
		auto micros = static_cast<int32_t>(ReadInt(value, relate_value_nanosecond, "relate_value_nanosecond") / 1000);
		auto offset = ReadOffset(value);
		return Value::TIMETZ(dtime_tz_t(Time::FromTime(hour, minute, second, micros), offset));
	}
	case RELATE_V_LOCAL_DATETIME:
		return Value::TIMESTAMP(RelateLocalTimestamp(value));
	case RELATE_V_DATETIME: {
		auto local = RelateLocalTimestamp(value);
		auto offset = ReadOffset(value);
		// DuckDB's TIMESTAMPTZ is microseconds since the epoch in UTC; Relate
		// reports the local wall clock and its offset.
		auto utc_micros = local.value - static_cast<int64_t>(offset) * 1000000;
		return Value::TIMESTAMPTZ(timestamp_tz_t(utc_micros));
	}
	case RELATE_V_DURATION: {
		int64_t months = 0;
		int64_t days = 0;
		int64_t seconds = 0;
		int64_t nanos = 0;
		if (relate_value_duration(value, &months, &days, &seconds, &nanos) != RELATE_OK) {
			Refused("relate_value_duration");
		}
		auto micros = seconds * 1000000 + nanos / 1000;
		return Value::INTERVAL(static_cast<int32_t>(months), static_cast<int32_t>(days), micros);
	}
	case RELATE_V_VECTOR:
		return RelateVectorValue(value);
	case RELATE_V_NODE:
	case RELATE_V_RELATIONSHIP:
	case RELATE_V_PATH:
		RefuseEntity(kind);
	default:
		throw InvalidInputException("relate: unknown value kind %d — this extension predates it", kind);
	}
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
