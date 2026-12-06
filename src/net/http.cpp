#include "net/http.h"

#ifdef ENGINE_HAVE_CURL
#include <curl/curl.h>
#include <mutex>
#endif

namespace eng::http {

#ifdef ENGINE_HAVE_CURL

namespace {

void global_init() {
    static std::once_flag once;
    std::call_once(once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

struct StreamCtx {
    const std::function<bool(const char*, std::size_t)>* onData;
    bool                                                 aborted = false;
};

std::size_t stream_cb(char* ptr, std::size_t size, std::size_t n, void* user) {
    auto* ctx = static_cast<StreamCtx*>(user);
    if (!(*ctx->onData)(ptr, size * n)) {
        ctx->aborted = true;
        return 0;  // makes curl abort the transfer
    }
    return size * n;
}

std::size_t buffer_cb(char* ptr, std::size_t size, std::size_t n, void* user) {
    static_cast<std::string*>(user)->append(ptr, size * n);
    return size * n;
}

curl_slist* make_headers(const std::vector<std::string>& headers) {
    curl_slist* list = nullptr;
    for (const auto& h : headers) list = curl_slist_append(list, h.c_str());
    return list;
}

void common_opts(CURL* c, const std::string& url, curl_slist* hdrs) {
    curl_easy_setopt(c, CURLOPT_URL, url.c_str());
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "Halcyon-chess-engine");
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_TCP_KEEPALIVE, 1L);
}

}  // namespace

bool available() { return true; }

long get_stream(const std::string& url, const std::vector<std::string>& headers,
                const std::function<bool(const char*, std::size_t)>& onData, std::string* err) {
    global_init();
    CURL* c = curl_easy_init();
    if (!c) {
        if (err) *err = "curl_easy_init failed";
        return -1;
    }
    curl_slist* hdrs = make_headers(headers);
    StreamCtx   ctx{&onData};
    common_opts(c, url, hdrs);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, stream_cb);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &ctx);
    const CURLcode rc     = curl_easy_perform(c);
    long           status = -1;
    if (rc == CURLE_OK || (rc == CURLE_WRITE_ERROR && ctx.aborted))
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    else if (err)
        *err = curl_easy_strerror(rc);
    curl_slist_free_all(hdrs);
    curl_easy_cleanup(c);
    return status;
}

long request(const std::string& method, const std::string& url, const std::vector<std::string>& headers,
             const std::string& body, std::string* response, std::string* err) {
    global_init();
    CURL* c = curl_easy_init();
    if (!c) {
        if (err) *err = "curl_easy_init failed";
        return -1;
    }
    curl_slist* hdrs = make_headers(headers);
    std::string sink;
    common_opts(c, url, hdrs);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, buffer_cb);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, response ? response : &sink);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 30L);
    if (method == "POST") {
        curl_easy_setopt(c, CURLOPT_POST, 1L);
        curl_easy_setopt(c, CURLOPT_POSTFIELDS, body.c_str());
        curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE, long(body.size()));
    }
    const CURLcode rc     = curl_easy_perform(c);
    long           status = -1;
    if (rc == CURLE_OK) curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    else if (err) *err = curl_easy_strerror(rc);
    curl_slist_free_all(hdrs);
    curl_easy_cleanup(c);
    return status;
}

#else

bool available() { return false; }
long get_stream(const std::string&, const std::vector<std::string>&,
                const std::function<bool(const char*, std::size_t)>&, std::string* err) {
    if (err) *err = "built without libcurl (configure with -DENGINE_WITH_LICHESS=ON)";
    return -1;
}
long request(const std::string&, const std::string&, const std::vector<std::string>&, const std::string&,
             std::string*, std::string* err) {
    if (err) *err = "built without libcurl (configure with -DENGINE_WITH_LICHESS=ON)";
    return -1;
}

#endif

std::string url_escape(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string        out;
    for (unsigned char ch : s) {
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' ||
            ch == '_' || ch == '.' || ch == '~')
            out += char(ch);
        else {
            out += '%';
            out += hex[ch >> 4];
            out += hex[ch & 15];
        }
    }
    return out;
}

}  // namespace eng::http
