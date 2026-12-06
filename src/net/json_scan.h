#pragma once
// Zero-allocation scanning of flat JSON fields, enough for the lichess formats
// (eval database lines, Bot API events). Values are returned as views into the
// input; string values are not unescaped (ids, FENs, moves and statuses never
// contain escapes).

#include <cstring>
#include <string_view>

namespace eng::json {

// Returns a pointer just past the colon of the first `"key":` in [b, e), or nullptr.
inline const char* find_key(const char* b, const char* e, std::string_view key) {
    std::string_view hay(b, std::size_t(e - b));
    for (std::size_t pos = 0;;) {
        pos = hay.find(key, pos);
        if (pos == std::string_view::npos) return nullptr;
        const std::size_t after = pos + key.size();
        if (pos > 0 && hay[pos - 1] == '"' && after + 1 < hay.size() && hay[after] == '"' && hay[after + 1] == ':')
            return b + after + 2;
        pos = after;
    }
}

inline const char* skip_ws(const char* p, const char* e) {
    while (p < e && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) ++p;
    return p;
}

inline bool parse_int(const char* p, const char* e, long& v) {
    p        = skip_ws(p, e);
    bool neg = false;
    if (p < e && *p == '-') neg = true, ++p;
    if (p >= e || *p < '0' || *p > '9') return false;
    long x = 0;
    while (p < e && *p >= '0' && *p <= '9') x = x * 10 + (*p++ - '0');
    v = neg ? -x : x;
    return true;
}

inline bool parse_int(const char* p, const char* e, int& v) {
    long x;
    if (!parse_int(p, e, x)) return false;
    v = int(x);
    return true;
}

// String value starting at p (just past the colon).
inline bool parse_string(const char* p, const char* e, std::string_view& out) {
    p = skip_ws(p, e);
    if (p >= e || *p != '"') return false;
    const char* q = static_cast<const char*>(std::memchr(p + 1, '"', std::size_t(e - p - 1)));
    if (!q) return false;
    out = std::string_view(p + 1, std::size_t(q - p - 1));
    return true;
}

inline std::string_view get_string(std::string_view s, std::string_view key) {
    const char*      e = s.data() + s.size();
    const char*      p = find_key(s.data(), e, key);
    std::string_view out;
    if (p && parse_string(p, e, out)) return out;
    return {};
}

inline long get_int(std::string_view s, std::string_view key, long def = 0) {
    const char* e = s.data() + s.size();
    const char* p = find_key(s.data(), e, key);
    long        v;
    return p && parse_int(p, e, v) ? v : def;
}

inline bool get_bool(std::string_view s, std::string_view key) {
    const char* e = s.data() + s.size();
    const char* p = find_key(s.data(), e, key);
    p             = p ? skip_ws(p, e) : nullptr;
    return p && e - p >= 4 && std::memcmp(p, "true", 4) == 0;
}

// The text following `"key":` (to the end of s), for scoping nested lookups.
inline std::string_view after_key(std::string_view s, std::string_view key) {
    const char* e = s.data() + s.size();
    const char* p = find_key(s.data(), e, key);
    return p ? std::string_view(p, std::size_t(e - p)) : std::string_view{};
}

}  // namespace eng::json
