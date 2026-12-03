//===----------------------------------------------------------------------===//
//                         duckdb-relate
//
// relate_cache.cpp
//
//===----------------------------------------------------------------------===//

#include "relate_cache.hpp"

#include "duckdb/main/client_context.hpp"

namespace duckdb {

shared_ptr<RelateDatabaseEntry> RelateGetDatabase(ClientContext &context, const string &path) {
	auto &cache = ObjectCache::GetObjectCache(context);
	auto existing = cache.GetWithTypePrefix<RelateDatabaseEntry>(path);
	if (existing) {
		return existing;
	}
	// GetOrCreate holds the cache lock across the open, so two threads binding
	// the same path concurrently open it once. A failed open throws and leaves
	// no entry behind.
	auto opened = make_shared_ptr<RelateDatabaseEntry>(RelateDatabase::OpenReadOnly(path));
	cache.PutWithTypePrefix<RelateDatabaseEntry>(path, std::move(opened));
	return cache.GetWithTypePrefix<RelateDatabaseEntry>(path);
}

} // namespace duckdb
