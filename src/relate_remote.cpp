//===----------------------------------------------------------------------===//
//                         duckdb-relate
//
// relate_remote.cpp
//
// One Cypher statement, sent to the database that owns the graph.
//
// The host answers with the engine's own envelope — the same one the local path
// reads through the C ABI, in JSON. So this file is two things: a request, and
// a decoder for that envelope. Nothing here knows what a node is; the rows are
// JSON and become DuckDB values by the same rules the local walker uses.
//
//===----------------------------------------------------------------------===//

#include "relate_remote.hpp"

#include "duckdb/catalog/catalog_transaction.hpp"
#include "duckdb/common/exception.hpp"
#include "duckdb/common/exception/binder_exception.hpp"
#include "duckdb/common/limits.hpp"
#include "duckdb/common/types/value.hpp"
#include "duckdb/main/client_context.hpp"
#include "duckdb/main/secret/secret_manager.hpp"

#ifdef RELATE_REMOTE_ONLY
#include "duckdb/common/http_util.hpp"
#include "duckdb/main/database.hpp"
#endif

#include "relate_settle.hpp"

#include "yyjson.hpp"

#ifndef RELATE_REMOTE_ONLY
// A native build opens a socket, so it owns the transport. The wasm build has
// no sockets at all — see RelatePost below.
#include "httplib.hpp"
#endif

#include <cstdio>
#include <cstdlib>

namespace duckdb {

#ifndef RELATE_REMOTE_ONLY
// The header picks its namespace from the TLS switch, so the two builds cannot
// be confused: a plaintext build never sees `duckdb_httplib_openssl` symbols.
#ifdef CPPHTTPLIB_OPENSSL_SUPPORT
namespace http = duckdb_httplib_openssl;
#else
namespace http = duckdb_httplib;
#endif
#endif

using namespace duckdb_yyjson; // NOLINT

//===--------------------------------------------------------------------===//
// The URL
//===--------------------------------------------------------------------===//

static bool StartsWith(const string &text, const char *prefix) {
	return text.rfind(prefix, 0) == 0;
}

bool RelateIsRemote(const string &path) {
	return StartsWith(path, "http://") || StartsWith(path, "https://");
}

//! The client base (`https://host:port`) and the request path.
//!
//! `…/graphs/g_…` is the graph; `/query` is what a statement is posted to. A
//! caller who pasted the endpoint instead of the graph is not wrong, so the
//! suffix is added only when it is not already there.
static void SplitUrl(const string &url, string &base, string &path) {
	const auto scheme_end = url.find("://");
	const auto authority_start = scheme_end + 3;
	const auto path_start = url.find('/', authority_start);
	base = url.substr(0, path_start == string::npos ? url.size() : path_start);
	path = path_start == string::npos ? string() : url.substr(path_start);
	if (base.size() <= authority_start) {
		throw BinderException("cypher: \"%s\" is not a URL — there is no host in it", url);
	}
	while (!path.empty() && path.back() == '/') {
		path.pop_back();
	}
	if (path.size() < 6 || path.compare(path.size() - 6, 6, "/query") != 0) {
		path += "/query";
	}
}

//===--------------------------------------------------------------------===//
// The credential
//===--------------------------------------------------------------------===//

//! The token that may read this graph.
//!
//! A secret first: its scope is the URL, so a session talking to three graphs
//! carries three credentials and picks by address. `relate_token` is the
//! one-graph fallback — and a token is required, because a graph that answers
//! without one is a graph anyone on the network can write.
static string RelateToken(ClientContext &context, const string &url) {
	// Both lookups are spelled out rather than taken from KeyValueSecretReader:
	// its ClientContext constructor leaves the database unset, and its setting
	// fallback drops the lookup's result on the floor. Either would report a
	// credential the user has configured as missing.
	auto transaction = CatalogTransaction::GetSystemCatalogTransaction(context);
	auto match = SecretManager::Get(context).LookupSecret(transaction, url, "relate");
	if (match.HasMatch()) {
		Value token;
		auto &secret = match.GetSecret().Cast<KeyValueSecret>();
		if (secret.TryGetValue("token", token) && !token.IsNull()) {
			auto text = token.ToString();
			if (!text.empty()) {
				return text;
			}
		}
	}

	Value configured;
	if (context.TryGetCurrentSetting("relate_token", configured) && !configured.IsNull()) {
		auto text = configured.ToString();
		if (!text.empty()) {
			return text;
		}
	}

	throw BinderException("cypher: %s needs a credential — either "
	                      "CREATE SECRET … (TYPE relate, TOKEN '…', SCOPE '%s'), or SET relate_token='…'",
	                      url, url);
}

//! How long one statement may take, in seconds.
static int64_t RelateTimeout(ClientContext &context) {
	Value value;
	if (context.TryGetCurrentSetting("relate_timeout", value) && !value.IsNull()) {
		return value.GetValue<int64_t>();
	}
	return 30;
}

//===--------------------------------------------------------------------===//
// JSON
//===--------------------------------------------------------------------===//

//! Append `text` as a JSON string, quotes included.
static void AppendJsonString(string &out, const string &text) {
	out.push_back('"');
	for (const auto raw : text) {
		const auto c = static_cast<unsigned char>(raw);
		switch (c) {
		case '"':
			out += "\\\"";
			break;
		case '\\':
			out += "\\\\";
			break;
		case '\b':
			out += "\\b";
			break;
		case '\f':
			out += "\\f";
			break;
		case '\n':
			out += "\\n";
			break;
		case '\r':
			out += "\\r";
			break;
		case '\t':
			out += "\\t";
			break;
		default:
			if (c < 0x20) {
				char escape[7];
				snprintf(escape, sizeof(escape), "\\u%04x", c);
				out += escape;
			} else {
				out.push_back(static_cast<char>(c));
			}
		}
	}
	out.push_back('"');
}

//! A string field of an object, or an empty string when it is absent or null.
static string JsonStringField(yyjson_val *object, const char *key) {
	if (!object || !yyjson_is_obj(object)) {
		return string();
	}
	auto value = yyjson_obj_get(object, key);
	if (!value || !yyjson_is_str(value)) {
		return string();
	}
	return string(yyjson_get_str(value), yyjson_get_len(value));
}

static Value JsonValue(yyjson_val *value);

//! A JSON object as DuckDB's MAP.
//!
//! The same rule as the local walker: a Cypher map is heterogeneous by design,
//! so when its members cannot share one type the values become text and the
//! column's type says so.
static Value JsonMap(yyjson_val *object) {
	vector<Value> keys;
	vector<Value> values;
	LogicalType value_type = LogicalType::SQLNULL;
	bool heterogeneous = false;

	auto iterator = yyjson_obj_iter_with(object);
	while (auto key = yyjson_obj_iter_next(&iterator)) {
		auto entry = JsonValue(yyjson_obj_iter_get_val(key));
		LogicalType next;
		if (!heterogeneous) {
			if (RelateTryUnify(value_type, entry.type(), next)) {
				value_type = next;
			} else {
				heterogeneous = true;
			}
		}
		keys.emplace_back(Value(string(yyjson_get_str(key), yyjson_get_len(key))));
		values.push_back(std::move(entry));
	}
	if (heterogeneous) {
		value_type = LogicalType::VARCHAR;
		for (auto &entry : values) {
			if (entry.type() != value_type) {
				entry = entry.DefaultCastAs(value_type);
			}
		}
	}
	if (value_type.id() == LogicalTypeId::SQLNULL) {
		value_type = LogicalType::VARCHAR;
	}
	return Value::MAP(LogicalType::VARCHAR, value_type, std::move(keys), std::move(values));
}

//! One JSON value as a DuckDB value, at its narrowest natural type.
static Value JsonValue(yyjson_val *value) {
	if (!value || yyjson_is_null(value)) {
		return Value();
	}
	if (yyjson_is_bool(value)) {
		return Value::BOOLEAN(yyjson_get_bool(value));
	}
	// `yyjson_get_int` is an `int` — 32 bits. A JSON integer is 64, and
	// `yyjson_get_sint` is the accessor that says so; using the short one turns
	// 1000000000000 into -727379968 without a warning.
	if (yyjson_is_uint(value)) {
		const auto number = yyjson_get_uint(value);
		if (number <= static_cast<uint64_t>(NumericLimits<int64_t>::Maximum())) {
			return Value::BIGINT(static_cast<int64_t>(number));
		}
		return Value::UBIGINT(number);
	}
	if (yyjson_is_sint(value)) {
		return Value::BIGINT(yyjson_get_sint(value));
	}
	if (yyjson_is_real(value)) {
		return Value::DOUBLE(yyjson_get_real(value));
	}
	if (yyjson_is_str(value)) {
		return Value(string(yyjson_get_str(value), yyjson_get_len(value)));
	}
	if (yyjson_is_arr(value)) {
		vector<Value> items;
		const auto count = yyjson_arr_size(value);
		items.reserve(count);
		for (idx_t i = 0; i < count; i++) {
			items.push_back(JsonValue(yyjson_arr_get(value, i)));
		}
		return Value::LIST(std::move(items));
	}
	if (yyjson_is_obj(value)) {
		return JsonMap(value);
	}
	throw InvalidInputException("relate: the graph answered with a value JSON cannot carry");
}

//! The host's own error shape: `{"errors":[{"code","message"}]}`.
static string HostErrorText(const string &body) {
	auto document = yyjson_read(body.data(), body.size(), 0);
	if (!document) {
		return body.substr(0, 300);
	}
	auto root = yyjson_doc_get_root(document);
	auto errors = yyjson_obj_get(root, "errors");
	string text;
	if (errors && yyjson_is_arr(errors) && yyjson_arr_size(errors) > 0) {
		auto first = yyjson_arr_get(errors, 0);
		auto code = JsonStringField(first, "code");
		auto message = JsonStringField(first, "message");
		if (!code.empty()) {
			text = code + ": " + message;
		} else if (!message.empty()) {
			text = message;
		}
	}
	yyjson_doc_free(document);
	return text.empty() ? body.substr(0, 300) : text;
}

//===--------------------------------------------------------------------===//
// The request
//===--------------------------------------------------------------------===//

struct RemoteResponse {
	int status = 0;
	string body;
};

static RemoteResponse RelatePost(ClientContext &context, const string &url, const string &body, const string &token) {
	// The graph's URL is the address; `/query` is the endpoint. Both transports
	// need that split — one posts a path to a client bound to the host, the other
	// posts a whole URL — so it happens before the branch, not inside one of them.
	string base;
	string path;
	SplitUrl(url, base, path);

#ifdef RELATE_REMOTE_ONLY
	// The wasm build has no socket: DuckDB's HTTP client here is the host's
	// `fetch`, reached through an import that suspends the wasm stack. The
	// request below is the same one the native build makes; only the layer under
	// `HTTPUtil` differs. Suspending only works from a JSPI entry point, which is
	// why the host runs a statement that can reach a peer through the async one.
	auto &db = DatabaseInstance::GetDatabase(context);
	auto &http_util = HTTPUtil::Get(db);
	auto params = http_util.InitializeParameters(context, url);
	params->timeout = static_cast<uint64_t>(RelateTimeout(context));
	// The host's client must not follow redirects either, and `fetch` does by
	// default. This build cannot set that here — the request leaves through
	// DuckDB-wasm's HTTPUtil, whose `fetch` the host owns — so the host sets
	// `redirect: "manual"`. A policy pinned to a URL is only a policy if the URL
	// that answered is the URL that was asked for.

	HTTPHeaders headers(db);
	headers.Insert("accept", "application/json");
	headers.Insert("authorization", "Bearer " + token);

	PostRequestInfo request(base + path, headers, *params, const_data_ptr_cast(body.data()), body.size());
	auto response = http_util.Request(request);
	RemoteResponse result;
	result.status = static_cast<int>(response->status);
	result.body = response->body;
	return result;
#else
	const auto timeout = RelateTimeout(context);
	const auto connect = timeout < 10 ? timeout : 10;

	http::Client client(base);
	// Redirects are OFF, and that is a security decision rather than a default.
	// The credential is scoped to one URL and an engine may pin a policy to that
	// URL; a client that follows a 302 can be walked from the host it was allowed
	// to reach onto one it was not, and the policy would have been checked against
	// the URL that was asked for, not the one that answered. A graph is addressed
	// directly, so there is nothing a redirect could usefully add.
	client.set_follow_location(false);
	// A statement is not idempotent: a retried write is a second write. Nothing
	// below retries, and keep-alive is off so a stale socket cannot replay one.
	client.set_keep_alive(false);
	client.set_connection_timeout(static_cast<time_t>(connect), 0);
	client.set_read_timeout(static_cast<time_t>(timeout), 0);
	client.set_write_timeout(static_cast<time_t>(timeout), 0);

	http::Headers headers;
	headers.emplace("accept", "application/json");
	headers.emplace("authorization", "Bearer " + token);

	auto response = client.Post(path, headers, body, "application/json");
	if (!response) {
		throw IOException("relate: cannot reach %s: %s", base, http::to_string(response.error()));
	}
	RemoteResponse result;
	result.status = response->status;
	result.body = response->body;
	return result;
#endif
}

//===--------------------------------------------------------------------===//
// The envelope
//===--------------------------------------------------------------------===//

//! Whether a temporal string carries a UTC offset.
//!
//! It decides between `TIMESTAMP` and `TIMESTAMP WITH TIME ZONE`, and the
//! difference is not cosmetic: DuckDB casts `2024-01-01T10:00:00+02:00` to
//! `TIMESTAMP` by dropping the offset, so guessing the local type would lose
//! information the engine took the trouble to send.
static bool HasUtcOffset(const string &text) {
	if (text.empty()) {
		return false;
	}
	if (text.back() == 'Z' || text.back() == 'z') {
		return true;
	}
	// In a datetime the date part has hyphens too, so the offset is only an
	// offset after the `T`. A time-only string has no date part.
	const auto date_end = text.find('T');
	const auto from = date_end == string::npos ? 0 : date_end + 1;
	for (idx_t i = from; i < text.size(); i++) {
		if (text[i] == '+' || text[i] == '-') {
			return true;
		}
	}
	return false;
}

//! An ISO 8601 duration as DuckDB's interval.
//!
//! The wire sends what Cypher's `toString` of a duration sends — `P1Y2M3DT4H5M6.789S`,
//! `P-2D`, `PT1H30M` — and DuckDB's interval parser takes neither `P` nor `T`, so
//! the text is read here. A component may carry its own sign, which is how a
//! negative duration is spelled.
static bool ParseIsoDuration(const string &text, interval_t &out) {
	idx_t at = 0;
	if (at >= text.size() || (text[at] != 'P' && text[at] != 'p')) {
		return false;
	}
	at++;
	int32_t months = 0;
	int32_t days = 0;
	int64_t micros = 0;
	bool in_time = false;
	bool any = false;
	while (at < text.size()) {
		if (text[at] == 'T' || text[at] == 't') {
			in_time = true;
			at++;
			continue;
		}
		double sign = 1;
		if (text[at] == '-') {
			sign = -1;
			at++;
		} else if (text[at] == '+') {
			at++;
		}
		const auto start = at;
		while (at < text.size() && ((text[at] >= '0' && text[at] <= '9') || text[at] == '.')) {
			at++;
		}
		if (at == start || at >= text.size()) {
			return false;
		}
		const auto number = sign * strtod(text.substr(start, at - start).c_str(), nullptr);
		const auto unit = text[at++];
		any = true;
		switch (unit) {
		case 'Y':
		case 'y':
			months += static_cast<int32_t>(number * 12);
			break;
		case 'W':
		case 'w':
			days += static_cast<int32_t>(number * 7);
			break;
		case 'D':
		case 'd':
			days += static_cast<int32_t>(number);
			break;
		case 'H':
		case 'h':
			micros += static_cast<int64_t>(number * 3600.0 * 1000000.0);
			break;
		case 'M':
		case 'm':
			// Minutes after the `T`, months before it.
			if (in_time) {
				micros += static_cast<int64_t>(number * 60.0 * 1000000.0);
			} else {
				months += static_cast<int32_t>(number);
			}
			break;
		case 'S':
		case 's':
			micros += static_cast<int64_t>(number * 1000000.0);
			break;
		default:
			return false;
		}
	}
	if (!any) {
		return false;
	}
	out.months = months;
	out.days = days;
	out.micros = micros;
	return true;
}

//! A point's JSON object as the struct the local path produces.
static Value PointStruct(const Value &object) {
	Value srid;
	Value x;
	Value y;
	Value z;
	// A MAP's children are one `{key, value}` struct per entry.
	for (auto &entry : MapValue::GetChildren(object)) {
		auto &pair = StructValue::GetChildren(entry);
		if (pair.size() != 2 || pair[0].IsNull()) {
			continue;
		}
		const auto name = pair[0].ToString();
		if (name == "srid") {
			srid = pair[1].DefaultCastAs(LogicalType::INTEGER);
		} else if (name == "x") {
			x = pair[1].DefaultCastAs(LogicalType::DOUBLE);
		} else if (name == "y") {
			y = pair[1].DefaultCastAs(LogicalType::DOUBLE);
		} else if (name == "z") {
			z = pair[1].DefaultCastAs(LogicalType::DOUBLE);
		}
	}
	child_list_t<Value> children;
	children.emplace_back("srid", srid.IsNull() ? Value::INTEGER(0) : std::move(srid));
	children.emplace_back("x", std::move(x));
	children.emplace_back("y", std::move(y));
	children.emplace_back("z", std::move(z));
	return Value::STRUCT(std::move(children));
}

//! The first non-null text in a column, for deciding a temporal column's type.
static string FirstText(const vector<vector<Value>> &rows, idx_t col) {
	for (auto &row : rows) {
		auto &cell = row[col];
		if (!cell.IsNull() && cell.type().id() == LogicalTypeId::VARCHAR) {
			return cell.ToString();
		}
	}
	return string();
}

//! Narrow a column to the type the engine stamped, when the values alone cannot
//! say it.
//!
//! `22.0` is `22` in JSON, so a FLOAT column would otherwise arrive as BIGINT.
//! The stamp is the engine's, so it is trusted — except for the temporal
//! families, whose wire form is text: if that text does not parse, the column
//! stays text rather than failing a statement that already ran.
//!
//! A column stamped NODE, RELATIONSHIP or PATH is refused here. The local path
//! refuses `RETURN n` for the same reason: an entity is not a property map with
//! a type, and a lossy stand-in would look like it worked.
static void ApplyColumnStamps(RelateResultData &result, yyjson_val *stamps) {
	if (!stamps || !yyjson_is_arr(stamps)) {
		return;
	}
	const auto count = yyjson_arr_size(stamps) < result.names.size() ? yyjson_arr_size(stamps) : result.names.size();
	for (idx_t col = 0; col < count; col++) {
		auto value = yyjson_arr_get(stamps, col);
		if (!value || !yyjson_is_str(value)) {
			continue;
		}
		const string name(yyjson_get_str(value), yyjson_get_len(value));

		if (name == "NODE" || name == "RELATIONSHIP" || name == "PATH") {
			throw InvalidInputException("relate: column \"%s\" returns a %s — project its properties instead "
			                            "(`RETURN n.name, elementId(n)`), because an entity has no one DuckDB type",
			                            result.names[col], name);
		}
		if (name == "POINT") {
			for (auto &row : result.rows) {
				auto &cell = row[col];
				if (!cell.IsNull() && cell.type().id() == LogicalTypeId::MAP) {
					cell = PointStruct(cell);
				}
			}
			result.types[col] = LogicalType::STRUCT({{"srid", LogicalType::INTEGER},
			                                         {"x", LogicalType::DOUBLE},
			                                         {"y", LogicalType::DOUBLE},
			                                         {"z", LogicalType::DOUBLE}});
			continue;
		}

		LogicalType target;
		bool tolerant = false;
		if (name == "FLOAT") {
			target = LogicalType::DOUBLE;
		} else if (name == "INTEGER") {
			target = LogicalType::BIGINT;
		} else if (name == "BOOLEAN") {
			target = LogicalType::BOOLEAN;
		} else if (name == "STRING" || name == "UUID") {
			target = LogicalType::VARCHAR;
		} else if (name == "DATE") {
			target = LogicalType::DATE;
			tolerant = true;
		} else if (name == "TIME") {
			target = HasUtcOffset(FirstText(result.rows, col)) ? LogicalType::TIME_TZ : LogicalType::TIME;
			tolerant = true;
		} else if (name == "DATETIME") {
			target = HasUtcOffset(FirstText(result.rows, col)) ? LogicalType::TIMESTAMP_TZ : LogicalType::TIMESTAMP;
			tolerant = true;
		} else if (name == "DURATION") {
			// ISO 8601 is what Cypher writes, so it is parsed rather than
			// guessed at. A shape this build cannot read keeps its text.
			vector<Value> cast;
			cast.reserve(result.rows.size());
			bool ok = true;
			for (auto &row : result.rows) {
				auto &cell = row[col];
				interval_t interval;
				if (cell.IsNull()) {
					cast.emplace_back(Value(LogicalType::INTERVAL));
				} else if (cell.type().id() == LogicalTypeId::VARCHAR &&
				           ParseIsoDuration(cell.ToString(), interval)) {
					cast.emplace_back(Value::INTERVAL(interval.months, interval.days, interval.micros));
				} else {
					ok = false;
					break;
				}
			}
			if (ok) {
				for (idx_t row = 0; row < result.rows.size(); row++) {
					result.rows[row][col] = std::move(cast[row]);
				}
				result.types[col] = LogicalType::INTERVAL;
			}
			continue;
		} else {
			// ANY says nothing; LIST, MAP and VECTOR already arrived as the shape
			// their values have.
			continue;
		}
		if (result.types[col] == target) {
			continue;
		}

		vector<Value> cast;
		cast.reserve(result.rows.size());
		bool ok = true;
		for (auto &row : result.rows) {
			auto &cell = row[col];
			if (cell.type() == target) {
				cast.push_back(cell);
				continue;
			}
			if (tolerant) {
				auto attempt = cell.DefaultTryCastAs(target);
				if (!attempt) {
					ok = false;
					break;
				}
				cast.push_back(std::move(*attempt));
			} else {
				cast.push_back(cell.DefaultCastAs(target));
			}
		}
		if (!ok) {
			continue;
		}
		for (idx_t row = 0; row < result.rows.size(); row++) {
			result.rows[row][col] = std::move(cast[row]);
		}
		result.types[col] = target;
	}
}

//===--------------------------------------------------------------------===//
// The query
//===--------------------------------------------------------------------===//

shared_ptr<RelateResultData> RelateRemoteQuery(ClientContext &context, const string &url, const string &statement,
                                               bool read_write) {
	auto result = make_shared_ptr<RelateResultData>();
	result->path = url;
	result->statement = statement;
	result->remote = true;

#if !defined(CPPHTTPLIB_OPENSSL_SUPPORT) && !defined(RELATE_REMOTE_ONLY)
	// A native build without TLS can still talk to a server on this machine, and
	// saying which build this is beats a connection that fails for no visible
	// reason. The wasm build is never in this position: its transport is the
	// host's `fetch`, and TLS there belongs to the platform.
	if (StartsWith(url, "https://")) {
		throw BinderException("cypher: this build has no TLS — it was compiled without OpenSSL, so it cannot reach %s. "
		                      "Rebuild with OpenSSL available, or point it at an http:// host.",
		                      url);
	}
#endif

	const auto token = RelateToken(context, url);

	// The statement is the whole body. `accessMode` narrows a credential to a
	// read; leaving it out asks for what the credential may do — which is what
	// `read_write` means when the owner, not a file's lock, decides.
	string body = "{\"cypher\":";
	AppendJsonString(body, statement);
	if (!read_write) {
		body += ",\"accessMode\":\"READ\"";
	}
	body += "}";

	const auto response = RelatePost(context, url, body, token);
	if (response.status >= 400) {
		throw InvalidInputException("relate: %s refused the statement (%d): %s", url, response.status,
		                            HostErrorText(response.body));
	}

	auto document = yyjson_read(response.body.data(), response.body.size(), 0);
	if (!document) {
		throw InvalidInputException("relate: %s did not answer with JSON: %s", url, response.body.substr(0, 300));
	}
	auto root = yyjson_doc_get_root(document);
	if (!root || !yyjson_is_obj(root)) {
		yyjson_doc_free(document);
		throw InvalidInputException("relate: %s answered with something that is not a result envelope", url);
	}

	// The statement ran and failed: the engine's error rides the envelope, and
	// the status is 200. Checking only the status would report a Cypher error
	// as an empty result.
	const auto error = JsonStringField(root, "error");
	if (!error.empty()) {
		const auto code = JsonStringField(root, "errorCode");
		yyjson_doc_free(document);
		if (!code.empty()) {
			throw InvalidInputException("relate: %s: %s", code, error);
		}
		throw InvalidInputException("relate: %s", error);
	}

	auto elapsed = yyjson_obj_get(root, "elapsed_ms");
	if (elapsed && yyjson_is_num(elapsed)) {
		result->elapsed_ms = yyjson_get_num(elapsed);
	}

	auto columns = yyjson_obj_get(root, "columns");
	auto rows = yyjson_obj_get(root, "rows");
	if (!columns || !yyjson_is_arr(columns) || !rows || !yyjson_is_arr(rows)) {
		yyjson_doc_free(document);
		throw InvalidInputException("relate: %s answered without columns and rows", url);
	}

	const auto column_count = yyjson_arr_size(columns);
	if (column_count == 0) {
		// A statement with no RETURN — a CREATE, a SET, a constraint — has no
		// columns to report, and a table with no columns is not a thing. Answer
		// with what the statement did, exactly as the local path does.
		result->query_type = "w";
		result->names.emplace_back("stats");
		result->types.emplace_back(LogicalType::VARCHAR);
		vector<Value> counters;
		auto stats = yyjson_obj_get(root, "stats");
		char *text = stats ? yyjson_val_write(stats, 0, nullptr) : nullptr;
		counters.emplace_back(Value(text ? string(text) : string("{}")));
		free(text);
		result->rows.emplace_back(std::move(counters));
		yyjson_doc_free(document);
		return result;
	}
	result->query_type = "r";

	result->names.reserve(column_count);
	for (idx_t col = 0; col < column_count; col++) {
		auto name = yyjson_arr_get(columns, col);
		if (name && yyjson_is_str(name)) {
			result->names.emplace_back(string(yyjson_get_str(name), yyjson_get_len(name)));
		} else {
			result->names.push_back("column" + std::to_string(col));
		}
	}

	// Rows arrive as objects keyed by column name — the wire's shape, not a
	// positional array — so the projection follows `columns` and a column a row
	// omits is NULL.
	const auto row_count = yyjson_arr_size(rows);
	result->rows.reserve(row_count);
	for (idx_t row = 0; row < row_count; row++) {
		auto object = yyjson_arr_get(rows, row);
		vector<Value> cells;
		cells.reserve(column_count);
		for (idx_t col = 0; col < column_count; col++) {
			cells.push_back(JsonValue(yyjson_obj_get(object, result->names[col].c_str())));
		}
		result->rows.push_back(std::move(cells));
	}

	auto stamps = yyjson_obj_get(root, "columnTypes");
	RelateSettleTypes(*result);
	ApplyColumnStamps(*result, stamps);

	yyjson_doc_free(document);
	return result;
}

} // namespace duckdb
