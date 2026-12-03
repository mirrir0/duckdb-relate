//===----------------------------------------------------------------------===//
//                         duckdb-relate
//
// relate_scan.cpp
//
//===----------------------------------------------------------------------===//

#include "relate_scan.hpp"

#include "duckdb/common/atomic.hpp"
#include "duckdb/common/exception/binder_exception.hpp"
#include "duckdb/common/identifier.hpp"
#include "duckdb/common/insertion_order_preserving_map.hpp"
#include "duckdb/common/vector_size.hpp"
#include "duckdb/main/client_context.hpp"

#include "relate_cache.hpp"
#include "relate_ffi.hpp"
#include "relate_types.hpp"

namespace duckdb {

//===--------------------------------------------------------------------===//
// Bind data
//===--------------------------------------------------------------------===//

//! Everything one bound call produced. Immutable after bind, so every scan
//! thread and every Copy() shares it.
struct RelateResultData {
	string path;
	string statement;
	string query_type;
	vector<string> names;
	vector<LogicalType> types;
	vector<vector<Value>> rows;
	double elapsed_ms = 0;
};

struct RelateScanBindData : public TableFunctionData {
	explicit RelateScanBindData(shared_ptr<RelateResultData> result_p) : result(std::move(result_p)) {
	}

	shared_ptr<RelateResultData> result;

	unique_ptr<FunctionData> Copy() const override {
		return make_uniq<RelateScanBindData>(result);
	}
	bool Equals(const FunctionData &other_p) const override {
		auto &other = other_p.Cast<RelateScanBindData>();
		return result.get() == other.result.get();
	}
};

struct RelateScanGlobalState : public GlobalTableFunctionState {
	//! Rows are immutable, so the scan is a shared cursor and any number of
	//! threads may pull from it.
	atomic<idx_t> offset {0};

	idx_t MaxThreads() const override {
		return GlobalTableFunctionState::MAX_THREADS;
	}
};

//===--------------------------------------------------------------------===//
// Bind
//===--------------------------------------------------------------------===//

static string GetConstantArgument(TableFunctionBindInput &input, idx_t index, const char *what) {
	auto &value = input.inputs[index];
	if (value.IsNull()) {
		throw BinderException("cypher: the %s must not be NULL", what);
	}
	return value.GetValue<string>();
}

//! The optional third argument. Two spellings, no synonyms: a mode is a
//! decision about the file's lock, and guessing at it is how someone's store
//! gets opened for writing by accident.
static bool ParseReadWrite(const string &mode) {
	if (mode == "read_only") {
		return false;
	}
	if (mode == "read_write") {
		return true;
	}
	throw BinderException("cypher: the mode must be 'read_only' or 'read_write', not '%s'", mode);
}

unique_ptr<FunctionData> RelateBind(ClientContext &context, TableFunctionBindInput &input,
                                    vector<LogicalType> &return_types, vector<Identifier> &names) {
	if (input.inputs.size() != 2 && input.inputs.size() != 3) {
		throw BinderException("cypher expects cypher(path, statement) or cypher(path, statement, mode)");
	}
	auto path = GetConstantArgument(input, 0, "path");
	auto statement = GetConstantArgument(input, 1, "statement");
	if (statement.empty()) {
		throw BinderException("cypher: the statement must not be empty");
	}
	const bool read_write = input.inputs.size() == 3 ? ParseReadWrite(GetConstantArgument(input, 2, "mode")) : false;

	auto result = make_shared_ptr<RelateResultData>();
	result->path = path;
	result->statement = statement;

	// Read-only is the default: `relate_database_open` creates a missing store,
	// so opening for writing on a mistyped path would look like an empty graph.
	// Writing is something the caller says out loud.
	auto database = RelateGetDatabase(context, path, read_write);
	RelateConnection connection(database->database->Get());

	RelateOwnedString error;
	relate_query_result raw_result = nullptr;
	auto status = relate_query_params(connection.Get(), statement.c_str(), nullptr, &raw_result, error.Out());
	RelateResult query_result;
	query_result.Reset(raw_result);
	if (status != RELATE_OK) {
		RelateThrow("query failed to run", error.Text());
	}
	if (query_result.IsError()) {
		// A statement failure rides the result, not the status.
		RelateThrow("statement failed", query_result.ErrorText());
	}

	result->query_type = query_result.QueryType();
	if (!read_write && result->query_type != "r") {
		// The store's own read-only lock normally refuses this first; the check
		// is here so the message names the fix rather than the engine's internals.
		throw BinderException(
		    "cypher: '%s' is not a read statement, and this store was opened read-only — "
		    "pass 'read_write' as the third argument to allow it",
		    result->query_type.empty() ? "?" : result->query_type.c_str());
	}
	result->elapsed_ms = query_result.ElapsedMs();

	if (read_write && result->query_type != "r") {
		// A bundle has no background checkpoint thread: until the log is folded
		// into the store, the write exists only in this process.
		database->database->Checkpoint();
	}

	const auto column_count = query_result.ColumnCount();
	if (column_count < 0) {
		RelateThrow("result reported no columns", query_result.ErrorText());
	}
	const auto row_count = query_result.RowCount();
	if (row_count < 0) {
		RelateThrow("result reported no row count", query_result.ErrorText());
	}

	if (column_count == 0) {
		// A statement with no RETURN — a CREATE, a constraint, a SET — has no
		// columns to report, and a table with no columns is not a thing. Answer
		// with what the statement did instead: Relate's mutation counters.
		result->names.emplace_back("stats");
		result->types.emplace_back(LogicalType::VARCHAR);
		vector<Value> counters;
		counters.emplace_back(Value(query_result.Stats()));
		result->rows.emplace_back(std::move(counters));
		return_types.push_back(result->types[0]);
		names.emplace_back(Identifier(result->names[0]));
		return make_uniq<RelateScanBindData>(std::move(result));
	}

	result->names.reserve(static_cast<size_t>(column_count));
	for (int64_t col = 0; col < column_count; col++) {
		auto name = query_result.ColumnName(col);
		result->names.emplace_back(name ? string(name) : "column" + std::to_string(col));
	}

	// Materialize. Relate's result is already fully in memory, so this is a
	// copy, not a buffering decision — and it lets the connection close here.
	result->rows.reserve(static_cast<size_t>(row_count));
	for (int64_t row = 0; row < row_count; row++) {
		vector<Value> cells;
		cells.reserve(static_cast<size_t>(column_count));
		for (int64_t col = 0; col < column_count; col++) {
			try {
				cells.push_back(RelateValue(query_result.ValueAt(row, col)));
			} catch (duckdb::Exception &) {
				// A refusal from the walker is already the message a user needs.
				throw;
			} catch (std::exception &ex) {
				throw InvalidInputException("relate: column \"%s\", row %lld: %s", result->names[col],
				                            static_cast<long long>(row), ex.what());
			}
		}
		result->rows.push_back(std::move(cells));
	}

	// A result column's rows can disagree about a type (a NULL here, a FLOAT
	// where an INT was), so unify first and cast once.
	result->types.resize(static_cast<size_t>(column_count));
	for (int64_t col = 0; col < column_count; col++) {
		const auto index = static_cast<size_t>(col);
		LogicalType column_type = LogicalType::SQLNULL;
		bool reconcilable = true;
		for (auto &row : result->rows) {
			LogicalType next;
			if (!RelateTryUnify(column_type, row[index].type(), next)) {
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
			for (auto &row : result->rows) {
				if (row[index].type().id() != LogicalTypeId::MAP) {
					all_maps = false;
					break;
				}
			}
			if (!all_maps) {
				throw InvalidInputException("relate: column \"%s\" cannot be given one DuckDB type", result->names[col]);
			}
			column_type = LogicalType::MAP(LogicalType::VARCHAR, LogicalType::VARCHAR);
		}
		if (column_type.id() == LogicalTypeId::SQLNULL) {
			// Every row was NULL: the statement's own type said nothing, so
			// name it as text rather than inventing one.
			column_type = LogicalType::VARCHAR;
		}
		result->types[index] = column_type;
		for (auto &row : result->rows) {
			auto &cell = row[index];
			if (cell.type() != column_type) {
				cell = cell.DefaultCastAs(column_type);
			}
		}
	}

	for (idx_t col = 0; col < result->types.size(); col++) {
		return_types.push_back(result->types[col]);
		names.emplace_back(Identifier(result->names[col]));
	}

	return make_uniq<RelateScanBindData>(std::move(result));
}

//===--------------------------------------------------------------------===//
// Execute
//===--------------------------------------------------------------------===//

unique_ptr<GlobalTableFunctionState> RelateInitGlobal(ClientContext &context, TableFunctionInitInput &input) {
	return make_uniq<RelateScanGlobalState>();
}

void RelateScan(ClientContext &context, TableFunctionInput &data, DataChunk &output) {
	auto &bind_data = data.bind_data->Cast<RelateScanBindData>();
	auto &state = data.global_state->Cast<RelateScanGlobalState>();
	auto &rows = bind_data.result->rows;

	const auto start = state.offset.fetch_add(STANDARD_VECTOR_SIZE);
	if (start >= rows.size()) {
		return;
	}
	const auto count = MinValue<idx_t>(STANDARD_VECTOR_SIZE, rows.size() - start);
	const auto column_count = output.ColumnCount();
	for (idx_t row = 0; row < count; row++) {
		auto &source = rows[start + row];
		for (idx_t col = 0; col < column_count; col++) {
			output.data[col].SetValue(row, source[col]);
		}
	}
	// Vector::SetValue writes at an index without resizing, so the chunk's
	// cardinality is the only thing left to set.
	output.SetCardinalityUnsafe(count);
}

//===--------------------------------------------------------------------===//
// Explain
//===--------------------------------------------------------------------===//

InsertionOrderPreservingMap<string> RelateScanToString(TableFunctionToStringInput &input) {
	InsertionOrderPreservingMap<string> result;
	if (!input.bind_data) {
		return result;
	}
	auto &bind_data = input.bind_data->Cast<RelateScanBindData>();
	result["Path"] = bind_data.result->path;
	result["Cypher"] = bind_data.result->statement;
	result["Rows"] = std::to_string(bind_data.result->rows.size());
	result["Relate"] = std::to_string(bind_data.result->elapsed_ms) + "ms";
	return result;
}

} // namespace duckdb
