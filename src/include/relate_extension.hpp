//===----------------------------------------------------------------------===//
//                         duckdb-relate
//
// relate_extension.hpp
//
//===----------------------------------------------------------------------===//

#pragma once

#include "duckdb.hpp"

namespace duckdb {

class ExtensionLoader;

//! Cypher over a Relate `.rl` database file.
//!
//! One surface: a table function that opens a Relate store and runs a statement
//! against it. The store is a single file (`.rl`), read-only, opened in-process
//! through Relate's C ABI — no server, no token, no network.
class RelateExtension : public Extension {
public:
	void Load(ExtensionLoader &loader) override;
	std::string Name() override;
	std::string Version() const override;
};

} // namespace duckdb
