//===----------------------------------------------------------------------===//
//                         duckdb-relate
//
// relate_secret.cpp
//
// The credential a remote statement travels with.
//
// A graph URL is a path like any other, so the credential is a DuckDB secret
// with the URL as its scope: `cypher()` looks one up by address, which is what
// lets one session hold three graphs and three tokens without a global "current
// graph". `relate_token` exists for the session that only ever means one graph.
//
//===----------------------------------------------------------------------===//

#include "relate_remote.hpp"

#include "duckdb/common/exception.hpp"
#include "duckdb/main/config.hpp"
#include "duckdb/main/database.hpp"
#include "duckdb/main/extension/extension_loader.hpp"
#include "duckdb/main/secret/secret_manager.hpp"

namespace duckdb {

//! `CREATE SECRET … (TYPE relate, TOKEN '…', SCOPE 'https://…/graphs/g_…')`
static unique_ptr<BaseSecret> CreateRelateSecret(ClientContext &context, CreateSecretInput &input) {
	auto scope = input.scope;
	if (scope.empty()) {
		// No SCOPE means every path, which is DuckDB's rule for a secret without
		// one. It is the wrong default for a credential, but inventing a scope
		// here would be worse: the secret would silently never match.
		scope = {""};
	}
	auto secret = make_uniq<KeyValueSecret>(scope, input.type, input.provider, input.name);
	if (!secret->TrySetValue("token", input)) {
		throw InvalidInputException("relate secret: a TOKEN is required");
	}
	// The token is the whole point of the secret, so it must not print.
	secret->redact_keys.insert(Identifier("token"));
	return std::move(secret);
}

void RelateRegisterAuth(ExtensionLoader &loader) {
	SecretType type;
	type.name = Identifier("relate");
	type.deserializer = KeyValueSecret::Deserialize<KeyValueSecret>;
	type.default_provider = "config";
	type.extension = "relate";
	loader.RegisterSecretType(type);

	CreateSecretFunction function;
	function.secret_type = "relate";
	function.provider = "config";
	function.function = CreateRelateSecret;
	function.named_parameters["token"] = LogicalType::VARCHAR;
	loader.RegisterFunction(std::move(function));

	auto &db = loader.GetDatabaseInstance();
	db.config.AddExtensionOption("relate_token", "The credential cypher() sends to a graph over HTTP",
	                             LogicalType::VARCHAR);
	db.config.AddExtensionOption("relate_timeout", "Seconds one remote Cypher statement may take",
	                             LogicalType::BIGINT, Value::BIGINT(30));
}

} // namespace duckdb
