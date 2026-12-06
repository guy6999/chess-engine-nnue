#pragma once
// Minimal HTTP(S) client over libcurl, used by lichess-ingest (streaming downloads)
// and lichess-bot (Bot API). Compiled to stubs when libcurl is unavailable, so the
// core engine never depends on it.

#include <functional>
#include <string>
#include <vector>

namespace eng::http {

bool available();

// Streams the response body to onData (return false to abort). Returns the HTTP
// status code, or -1 on a transport error (described in *err).
long get_stream(const std::string& url, const std::vector<std::string>& headers,
                const std::function<bool(const char*, std::size_t)>& onData, std::string* err);

// Buffered request (GET / POST); form-encoded or empty body.
long request(const std::string& method, const std::string& url, const std::vector<std::string>& headers,
             const std::string& body, std::string* response, std::string* err);

// application/x-www-form-urlencoded escaping.
std::string url_escape(const std::string& s);

}  // namespace eng::http
