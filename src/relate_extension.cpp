//===----------------------------------------------------------------------===//
//                         duckdb-relate
//
// relate_extension.cpp
//
//===----------------------------------------------------------------------===//

#define DUCKDB_EXTENSION_MAIN

#include "relate_extension.hpp"

#include "duckdb/common/exception.hpp"
#include "duckdb/common/types/string_type.hpp"
#include "duckdb/function/function_set.hpp"
#include "duckdb/function/scalar_function.hpp"
#include "duckdb/function/table_function.hpp"
#include "duckdb/main/extension/extension_loader.hpp"

#include "relate_remote.hpp"
#include "relate_scan.hpp"

#ifndef RELATE_REMOTE_ONLY
#include "relate_ffi.hpp"
#endif

namespace duckdb {

static constexpr const char *RELATE_EXTENSION_VERSION = "0.2.0";

//===--------------------------------------------------------------------===//
// cypher(path, statement)
//===--------------------------------------------------------------------===//

static void RegisterCypher(ExtensionLoader &loader, const char *name) {
	TableFunctionSet set(name);

	// cypher(path, statement) — read-only, and the only mode anyone gets by
	// accident.
	TableFunction read_only({LogicalType::VARCHAR, LogicalType::VARCHAR}, RelateScan, RelateBind, RelateInitGlobal);
	read_only.to_string = RelateScanToString;
	set.AddFunction(std::move(read_only));

	// cypher(path, statement, mode) — mode is 'read_only' or 'read_write'.
	TableFunction with_mode({LogicalType::VARCHAR, LogicalType::VARCHAR, LogicalType::VARCHAR}, RelateScan, RelateBind,
	                        RelateInitGlobal);
	with_mode.to_string = RelateScanToString;
	set.AddFunction(std::move(with_mode));

	loader.RegisterFunction(std::move(set));
}

//===--------------------------------------------------------------------===//
// relate_version()
//===--------------------------------------------------------------------===//

static void RelateVersionFunction(DataChunk &args, ExpressionState &state, Vector &result) {
#ifdef RELATE_REMOTE_ONLY
	// No C ABI is linked in this build, so there is no ABI version to report —
	// saying which build this is beats printing a zero.
	auto text = string("duckdb-relate ") + RELATE_EXTENSION_VERSION + " (remote only)";
#else
	auto text = string("duckdb-relate ") + RELATE_EXTENSION_VERSION + " (relate abi " +
	            std::to_string(relate_abi_version()) + ")";
#endif
	result.SetVectorType(VectorType::CONSTANT_VECTOR);
	ConstantVector::GetData<string_t>(result)[0] = StringVector::AddString(result, text);
}

//===--------------------------------------------------------------------===//
// Extension
//===--------------------------------------------------------------------===//

void RelateExtension::Load(ExtensionLoader &loader) {
#ifdef RELATE_REMOTE_ONLY
	loader.SetDescription("Cypher over a Relate graph, over HTTP");
#else
	loader.SetDescription("Cypher over a Relate store, on disk or over HTTP");
#endif

	// The credential a remote statement travels with, and the two settings that
	// stand in for one when a session means exactly one graph.
	RelateRegisterAuth(loader);

	// The name people type, and the name that reads well in EXPLAIN.
	RegisterCypher(loader, "cypher");
	RegisterCypher(loader, "relate_query");

	ScalarFunction version("relate_version", vector<LogicalType> {}, LogicalType::VARCHAR, RelateVersionFunction);
	loader.RegisterFunction(std::move(version));
}

std::string RelateExtension::Name() {
	return "relate";
}

std::string RelateExtension::Version() const {
#ifdef EXT_VERSION_RELATE
	return EXT_VERSION_RELATE;
#else
	return RELATE_EXTENSION_VERSION;
#endif
}

} // namespace duckdb

extern "C" {

DUCKDB_CPP_EXTENSION_ENTRY(relate, loader) {
	duckdb::RelateExtension extension;
	extension.Load(loader);
}

} // extern "C"
