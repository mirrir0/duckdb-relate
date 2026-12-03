//===----------------------------------------------------------------------===//
//                         duckdb-relate
//
// relate_ffi.cpp
//
//===----------------------------------------------------------------------===//

#include "relate_ffi.hpp"

namespace duckdb {

//===--------------------------------------------------------------------===//
// The error shape
//===--------------------------------------------------------------------===//

//! Read one JSON string starting at the opening quote at `pos`. Handles the
//! escapes Relate emits (its messages are ordinary text, so this is the whole
//! grammar we need); a truncated or malformed string ends at the current byte
//! rather than throwing, because this runs while reporting a failure.
static string ReadJsonString(const string &json, size_t pos) {
	string result;
	pos++; // opening quote
	while (pos < json.size()) {
		char c = json[pos];
		if (c == '"') {
			break;
		}
		if (c != '\\') {
			result.push_back(c);
			pos++;
			continue;
		}
		if (pos + 1 >= json.size()) {
			break;
		}
		char esc = json[pos + 1];
		switch (esc) {
		case '"':
			result.push_back('"');
			pos += 2;
			break;
		case '\\':
			result.push_back('\\');
			pos += 2;
			break;
		case '/':
			result.push_back('/');
			pos += 2;
			break;
		case 'b':
			result.push_back('\b');
			pos += 2;
			break;
		case 'f':
			result.push_back('\f');
			pos += 2;
			break;
		case 'n':
			result.push_back('\n');
			pos += 2;
			break;
		case 'r':
			result.push_back('\r');
			pos += 2;
			break;
		case 't':
			result.push_back('\t');
			pos += 2;
			break;
		case 'u': {
			// \uXXXX. Decode the BMP range; a surrogate pair is left as a
			// replacement character, which no Relate message has needed yet.
			if (pos + 5 < json.size()) {
				unsigned int code = 0;
				bool ok = true;
				for (size_t k = pos + 2; k < pos + 6; k++) {
					char h = json[k];
					code <<= 4;
					if (h >= '0' && h <= '9') {
						code |= static_cast<unsigned int>(h - '0');
					} else if (h >= 'a' && h <= 'f') {
						code |= static_cast<unsigned int>(h - 'a' + 10);
					} else if (h >= 'A' && h <= 'F') {
						code |= static_cast<unsigned int>(h - 'A' + 10);
					} else {
						ok = false;
						break;
					}
				}
				if (ok) {
					if (code < 0x80) {
						result.push_back(static_cast<char>(code));
					} else if (code < 0x800) {
						result.push_back(static_cast<char>(0xC0 | (code >> 6)));
						result.push_back(static_cast<char>(0x80 | (code & 0x3F)));
					} else {
						result.push_back(static_cast<char>(0xE0 | (code >> 12)));
						result.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
						result.push_back(static_cast<char>(0x80 | (code & 0x3F)));
					}
					pos += 6;
					break;
				}
			}
			result.push_back('?');
			pos += 2;
			break;
		}
		default:
			result.push_back(esc);
			pos += 2;
			break;
		}
	}
	return result;
}

string RelateJsonStringField(const string &json, const string &key) {
	const string needle = "\"" + key + "\"";
	size_t pos = json.find(needle);
	while (pos != string::npos) {
		size_t cursor = pos + needle.size();
		while (cursor < json.size() && (json[cursor] == ' ' || json[cursor] == '\t' || json[cursor] == '\n' ||
		                                json[cursor] == '\r')) {
			cursor++;
		}
		// Only a field, not a value that happens to spell the key.
		if (cursor < json.size() && json[cursor] == ':') {
			cursor++;
			while (cursor < json.size() && (json[cursor] == ' ' || json[cursor] == '\t' || json[cursor] == '\n' ||
			                                json[cursor] == '\r')) {
				cursor++;
			}
			if (cursor < json.size() && json[cursor] == '"') {
				return ReadJsonString(json, cursor);
			}
			return string();
		}
		pos = json.find(needle, pos + 1);
	}
	return string();
}

string RelateErrorText(const string &error_json) {
	if (error_json.empty()) {
		return string();
	}
	auto message = RelateJsonStringField(error_json, "message");
	auto code = RelateJsonStringField(error_json, "code");
	if (message.empty() && code.empty()) {
		// Not the shape we know. Never swallow what the engine said.
		return error_json;
	}
	if (code.empty()) {
		return message;
	}
	return code + ": " + message;
}

void RelateThrow(const string &what, const string &error_text) {
	auto detail = error_text.empty() ? string("no detail") : error_text;
	throw InvalidInputException("relate: %s: %s", what, detail);
}

void RelateThrowIO(const string &what, const string &error_text) {
	auto detail = error_text.empty() ? string("no detail") : error_text;
	throw IOException("relate: %s: %s", what, detail);
}

//===--------------------------------------------------------------------===//
// Handles
//===--------------------------------------------------------------------===//

RelateDatabase::~RelateDatabase() {
	if (db) {
		relate_database_close(db);
		db = nullptr;
	}
}

unique_ptr<RelateDatabase> RelateDatabase::OpenInternal(const string &uri, bool read_only) {
	RelateOwnedString error;
	auto handle = unique_ptr<RelateDatabase>(new RelateDatabase());
	auto status = read_only ? relate_database_open_read_only(uri.c_str(), &handle->db, error.Out())
	                        : relate_database_open(uri.c_str(), &handle->db, error.Out());
	if (status != RELATE_OK || !handle->db) {
		handle->db = nullptr;
		RelateThrowIO(read_only ? "cannot open database read-only" : "cannot open database", error.Text());
	}
	return handle;
}

unique_ptr<RelateDatabase> RelateDatabase::Open(const string &uri) {
	return OpenInternal(uri, false);
}

unique_ptr<RelateDatabase> RelateDatabase::OpenReadOnly(const string &uri) {
	return OpenInternal(uri, true);
}

void RelateDatabase::Checkpoint() {
	RelateOwnedString error;
	if (relate_checkpoint(db, error.Out()) != RELATE_OK) {
		RelateThrowIO("cannot checkpoint the store", error.Text());
	}
}

RelateConnection::RelateConnection(relate_database db, const char *name) {
	RelateOwnedString error;
	auto status = relate_connect_namespace(db, name, &conn, error.Out());
	if (status != RELATE_OK || !conn) {
		conn = nullptr;
		RelateThrowIO("cannot connect", error.Text());
	}
}

RelateConnection::~RelateConnection() {
	if (conn) {
		relate_disconnect(conn);
		conn = nullptr;
	}
}

RelateResult::~RelateResult() {
	if (res) {
		relate_destroy_result(res);
		res = nullptr;
	}
}

string RelateResult::ErrorText() const {
	if (!res) {
		return string();
	}
	auto error_json = relate_result_error_json(res);
	return RelateErrorText(error_json ? string(error_json) : string());
}

} // namespace duckdb
