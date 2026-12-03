//===----------------------------------------------------------------------===//
//                         duckdb-relate
//
// relate_remote.hpp
//
// `cypher('https://…/graphs/g_…', statement)` — a graph that is not a file.
//
// A Relate store here is bytes on this machine, opened through the C ABI. A
// graph on a durelate host is the same Cypher over HTTP: the owner runs the
// statement in its own object, against its own storage, and answers with the
// rows. Nothing is copied, so a write lands where the data lives.
//
//===----------------------------------------------------------------------===//

#pragma once

#include "duckdb/common/shared_ptr.hpp"
#include "duckdb/common/string.hpp"

#include "relate_result.hpp"

namespace duckdb {
class ClientContext;
class ExtensionLoader;

//! Whether a `cypher()` path names a graph over HTTP rather than a store here.
//!
//! Decided by the scheme alone. A path that begins `http://` or `https://` is
//! never a file — no store is named that, and guessing would make a typo in a
//! URL look like a missing graph.
bool RelateIsRemote(const string &path);

//! Run one statement against a durelate graph and return its rows.
//!
//! Throws when the graph cannot be reached, when the host refuses the
//! statement, or when the engine reports an error on the envelope — the same
//! two channels the local path checks, because a statement error and a
//! connection error are different problems for the caller.
shared_ptr<RelateResultData> RelateRemoteQuery(ClientContext &context, const string &url, const string &statement,
                                               bool read_write);

//! Register the `relate` secret type and the two settings it reads.
void RelateRegisterAuth(ExtensionLoader &loader);

} // namespace duckdb
