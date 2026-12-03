//===----------------------------------------------------------------------===//
//                         duckdb-relate
//
// relate_cache.cpp
//
//===----------------------------------------------------------------------===//

#include "relate_cache.hpp"

#include "duckdb/main/client_context.hpp"

namespace duckdb {

shared_ptr<RelateDatabaseEntry> RelateGetDatabase(ClientContext &context, const string &path, bool read_write) {
	auto &cache = ObjectCache::GetObjectCache(context);
	auto existing = cache.GetWithTypePrefix<RelateDatabaseEntry>(path);
	if (existing && existing->read_write == read_write) {
		return existing;
	}
	if (existing) {
		// The other mode holds the file's lock. Drop it and close it before the
		// new open asks for the lock, or the open fails on our own handle.
		cache.DeleteWithTypePrefix<RelateDatabaseEntry>(path);
		existing.reset();
	}
	auto opened = read_write ? RelateDatabase::Open(path) : RelateDatabase::OpenReadOnly(path);
	auto entry = make_shared_ptr<RelateDatabaseEntry>(std::move(opened), read_write);
	cache.PutWithTypePrefix<RelateDatabaseEntry>(path, entry);
	return entry;
}

} // namespace duckdb
