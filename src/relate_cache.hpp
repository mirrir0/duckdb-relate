//===----------------------------------------------------------------------===//
//                         duckdb-relate
//
// relate_cache.hpp
//
// One open store per path, per database instance.
//
// Opening a `.rl` bundle is not free — it reads the bundle's objects and builds
// a catalog — so a per-query open would dominate every query. The cache is
// DuckDB's own ObjectCache, which makes it instance-scoped: two DuckDB databases
// in one process do not share handles, and the handles die with the instance.
//
//===----------------------------------------------------------------------===//

#pragma once

#include "duckdb/common/common.hpp"
#include "duckdb/common/optional_idx.hpp"
#include "duckdb/common/shared_ptr.hpp"
#include "duckdb/storage/object_cache.hpp"

#include "relate_ffi.hpp"

namespace duckdb {

class ClientContext;

//! An open Relate store, held by the ObjectCache.
//!
//! One handle per path, ever: Relate takes a shared lock for a read-only open
//! and an exclusive one for a writable open, so two handles on the same file
//! cannot coexist. A request for the other mode therefore replaces the entry.
class RelateDatabaseEntry : public ObjectCacheEntry {
public:
	static string ObjectType() {
		return "relate_database";
	}
	string GetObjectType() override {
		return ObjectType();
	}
	//! Never evicted: an open store holds the file. `shared_ptr` keeps it alive
	//! for the duration of any statement that is using it.
	optional_idx GetEstimatedCacheMemory() const override {
		return optional_idx();
	}

	RelateDatabaseEntry(unique_ptr<RelateDatabase> database_p, bool read_write_p)
	    : database(std::move(database_p)), read_write(read_write_p) {
	}

	unique_ptr<RelateDatabase> database;
	//! Which mode this handle was opened in — the lock it holds.
	bool read_write = false;
};

//! The store for `path`, opened on first use and reused afterwards.
//!
//! A read-only open never creates a missing file: a mistyped path is an error,
//! not an empty graph. A writable open does create one — the same trade a
//! `CREATE` statement makes everywhere else — and is the caller's explicit
//! choice, never a default.
shared_ptr<RelateDatabaseEntry> RelateGetDatabase(ClientContext &context, const string &path, bool read_write);

} // namespace duckdb
