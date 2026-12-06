// ============================================================================
// http.cpp — minimal HTTP client implementation
// ============================================================================
#include "http.h"
#include "utils.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <winhttp.h>
#include <cstring>
#include <atomic>
#endif

namespace nai {

static const char* kTag = "http";

#if defined(_WIN32)

// Parse a URL into scheme/host/path/port.
struct ParsedUrl {
    bool https = true;
    std::string host;
    std::string path;
    int port = 443;
    bool ok = false;
};

static ParsedUrl parse_url(const std::string& url) {
    ParsedUrl p;
    std::string rest = url;
    if (StringUtils::starts_with(rest, "https://")) { p.https = true; rest = rest.substr(8); }
    else if (StringUtils::starts_with(rest, "http://")) { p.https = false; p.port = 80; rest = rest.substr(7); }
    else return p;
    auto slash = rest.find('/');
    std::string hostport = (slash == std::string::npos) ? rest : rest.substr(0, slash);
    p.path = (slash == std::string::npos) ? "/" : rest.substr(slash);
    auto colon = hostport.rfind(':');
    if (colon != std::string::npos && hostport.find(':') == colon) {
        p.host = hostport.substr(0, colon);
        try { p.port = std::stoi(hostport.substr(colon + 1)); }
        catch (...) { return p; }
    } else {
        p.host = hostport;
    }
    p.ok = !p.host.empty();
    return p;
}

static bool winhttp_request(const std::string& url, const std::string& method,
                             const std::string& content_type, const std::string& body,
                             const HttpOptions& opt, HttpResponse& out, std::string* err) {
    ParsedUrl p = parse_url(url);
    if (!p.ok) { if (err) *err = "bad url"; return false; }

    HINTERNET hSession = WinHttpOpen(L"NAI_QQ_Cluster/1.0",
                                     WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                     WINHTTP_NO_PROXY_NAME,
                                     WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) { if (err) *err = "WinHttpOpen failed"; return false; }

    // Timeouts must be set on the SESSION before WinHttpConnect: the resolve and
    // connect phases happen there, and neither respects the per-request timeouts
    // set later. Without this, a stalled DNS lookup / TCP handshake blocked the
    // caller FOREVER — that is what froze the scheduler thread (the bot stayed
    // alive, sent nothing, and logged nothing).
    DWORD to = opt.timeout_ms > 0 ? static_cast<DWORD>(opt.timeout_ms) : 60000;
    WinHttpSetTimeouts(hSession, to, to, to, to);

    std::wstring whost(p.host.begin(), p.host.end());
    HINTERNET hConn = WinHttpConnect(hSession, whost.c_str(),
                                     static_cast<INTERNET_PORT>(p.port), 0);
    if (!hConn) { if (err) *err = "WinHttpConnect failed"; WinHttpCloseHandle(hSession); return false; }

    std::wstring wpath(p.path.begin(), p.path.end());
    std::wstring wmethod(method.begin(), method.end());
    HINTERNET hReq = WinHttpOpenRequest(hConn, wmethod.c_str(), wpath.c_str(),
                                        nullptr, WINHTTP_NO_REFERER,
                                        WINHTTP_DEFAULT_ACCEPT_TYPES, p.https ? WINHTTP_FLAG_SECURE : 0);
    if (!hReq) { if (err) *err = "WinHttpOpenRequest failed"; WinHttpCloseHandle(hConn); WinHttpCloseHandle(hSession); return false; }

    // CRITICAL: without explicit timeouts WinHTTP blocks FOREVER on a slow or
    // stuck peer (ReceiveResponse/ReadData have no default deadline). This was
    // the root cause of the "对话卡死" symptom when the remote LLM answered
    // slowly. Apply resolve/connect/send/receive timeouts from HttpOptions.
    // Belt-and-braces: keep the per-request timeouts too (they also govern the
    // body read loop, where a peer can stall mid-response).
    WinHttpSetTimeouts(hReq, to, to, to, to);

    // Browser-identity headers. WinHTTP sends none of its own, and search
    // engines / many sites answer a bare WinHTTP request with a JS-challenge or
    // degraded page (this is why browser_search kept returning "no results"
    // while the same URL worked fine from a normal client).
    {
        const char* ua = "User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
                         "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/120.0 Safari/537.36";
        std::wstring wua(ua, ua + std::strlen(ua));
        WinHttpAddRequestHeaders(hReq, wua.c_str(), static_cast<DWORD>(wua.size()),
                                 WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
        const char* lang = "Accept-Language: zh-CN,zh;q=0.9,en;q=0.8";
        std::wstring wl(lang, lang + std::strlen(lang));
        WinHttpAddRequestHeaders(hReq, wl.c_str(), static_cast<DWORD>(wl.size()),
                                 WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
        const char* acc = "Accept: text/html,application/xhtml+xml,application/json;q=0.9,*/*;q=0.8";
        std::wstring wa(acc, acc + std::strlen(acc));
        WinHttpAddRequestHeaders(hReq, wa.c_str(), static_cast<DWORD>(wa.size()),
                                 WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }

    // Authorization header.
    if (!opt.bearer_token.empty()) {
        std::string auth = "Authorization: " + opt.auth_scheme + " " + opt.bearer_token;
        std::wstring wauth(auth.begin(), auth.end());
        WinHttpAddRequestHeaders(hReq, wauth.c_str(), static_cast<DWORD>(wauth.size()), WINHTTP_ADDREQ_FLAG_ADD);
    }
    if (!content_type.empty()) {
        std::wstring wct(content_type.begin(), content_type.end());
        WinHttpAddRequestHeaders(hReq, wct.c_str(), static_cast<DWORD>(wct.size()), WINHTTP_ADDREQ_FLAG_ADD);
    }

    BOOL sent = WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                   const_cast<char*>(body.data()),
                                   static_cast<DWORD>(body.size()),
                                   static_cast<DWORD>(body.size()), 0);
    if (!sent) {
        if (err) *err = "WinHttpSendRequest failed";
        WinHttpCloseHandle(hReq); WinHttpCloseHandle(hConn); WinHttpCloseHandle(hSession);
        return false;
    }
    if (!WinHttpReceiveResponse(hReq, nullptr)) {
        if (err) *err = "WinHttpReceiveResponse failed";
        WinHttpCloseHandle(hReq); WinHttpCloseHandle(hConn); WinHttpCloseHandle(hSession);
        return false;
    }

    // Status code.
    DWORD status = 0;
    DWORD sz = sizeof(status);
    WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);
    out.status = static_cast<long>(status);

    // Body.
    std::string body_out;
    char buf[8192];
    DWORD read = 0;
    while (WinHttpReadData(hReq, buf, sizeof(buf), &read) && read > 0) {
        body_out.append(buf, read);
    }
    out.body = std::move(body_out);

    WinHttpCloseHandle(hReq); WinHttpCloseHandle(hConn); WinHttpCloseHandle(hSession);
    return true;
}

bool HttpClient::post_json(const std::string& url, const std::string& json_body,
                           const HttpOptions& opt, HttpResponse& out, std::string* err) {
    return winhttp_request(url, "POST", "Content-Type: application/json", json_body, opt, out, err);
}
bool HttpClient::post_bytes(const std::string& url, const std::string& content_type,
                            const std::string& body, const HttpOptions& opt,
                            HttpResponse& out, std::string* err) {
    std::string ct = "Content-Type: " + content_type;
    return winhttp_request(url, "POST", ct, body, opt, out, err);
}
bool HttpClient::put_bytes(const std::string& url, const std::string& content_type,
                           const std::string& body, const HttpOptions& opt,
                           HttpResponse& out, std::string* err) {
    std::string ct = "Content-Type: " + content_type;
    return winhttp_request(url, "PUT", ct, body, opt, out, err);
}

// Unique multipart boundary (binary-safe; body may contain arbitrary bytes).
static std::string multipart_boundary() {
    static std::atomic<unsigned> seq{0};
    return "NAIQQ_" + std::to_string(GetTickCount64()) + "_" +
           std::to_string(seq.fetch_add(1));
}

bool HttpClient::post_multipart(const std::string& url,
                                const std::vector<std::pair<std::string, std::string>>& fields,
                                const std::string& file_field,
                                const std::string& file_name,
                                const std::string& file_content_type,
                                const std::string& file_bytes,
                                const HttpOptions& opt, HttpResponse& out,
                                std::string* err) {
    std::string b = multipart_boundary();
    std::string body;
    for (const auto& f : fields) {
        body += "--" + b + "\r\n";
        body += "Content-Disposition: form-data; name=\"" + f.first + "\"\r\n\r\n";
        body += f.second + "\r\n";
    }
    body += "--" + b + "\r\n";
    body += "Content-Disposition: form-data; name=\"" + file_field + "\"; filename=\"" +
            file_name + "\"\r\n";
    body += "Content-Type: " + file_content_type + "\r\n\r\n";
    body.append(file_bytes.data(), file_bytes.size());
    body += "\r\n--" + b + "--\r\n";
    return winhttp_request(url, "POST",
                           "Content-Type: multipart/form-data; boundary=" + b,
                           body, opt, out, err);
}

bool HttpClient::get(const std::string& url, const HttpOptions& opt,
                     HttpResponse& out, std::string* err) {
    return winhttp_request(url, "GET", "", std::string(), opt, out, err);
}

#else // !_WIN32 — libcurl

#include <curl/curl.h>
#include <vector>

static size_t write_cb(char* ptr, size_t size, size_t nmemb, void* udata) {
    std::string* s = static_cast<std::string*>(udata);
    s->append(ptr, size * nmemb);
    return size * nmemb;
}

static bool curl_request(const std::string& url, const std::string& method,
                         const std::string& content_type, const std::string& body,
                         const HttpOptions& opt, HttpResponse& out, std::string* err) {
    CURL* c = curl_easy_init();
    if (!c) { if (err) *err = "curl_easy_init failed"; return false; }
    std::vector<std::string> headers;
    if (!opt.bearer_token.empty()) headers.push_back("Authorization: " + opt.auth_scheme + " " + opt.bearer_token);
    if (!content_type.empty()) headers.push_back("Content-Type: " + content_type);
    struct curl_slist* slist = nullptr;
    for (auto& h : headers) slist = curl_slist_append(slist, h.c_str());

    curl_easy_setopt(c, CURLOPT_URL, url.c_str());
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, slist);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &out.body);
    curl_easy_setopt(c, CURLOPT_TIMEOUT_MS, opt.timeout_ms);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, opt.follow_redirect ? 1L : 0L);
    if (method == "POST") {
        curl_easy_setopt(c, CURLOPT_POST, 1L);
        curl_easy_setopt(c, CURLOPT_POSTFIELDS, body.data());
        curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE, static_cast<long>(body.size()));
    }
    CURLcode rc = curl_easy_perform(c);
    if (rc != CURLE_OK) { if (err) *err = std::string("curl: ") + curl_easy_strerror(rc); }
    else {
        long code = 0;
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
        out.status = code;
    }
    curl_slist_free_all(slist);
    curl_easy_cleanup(c);
    return rc == CURLE_OK;
}

bool HttpClient::post_json(const std::string& url, const std::string& json_body,
                           const HttpOptions& opt, HttpResponse& out, std::string* err) {
    return curl_request(url, "POST", "application/json", json_body, opt, out, err);
}
bool HttpClient::post_bytes(const std::string& url, const std::string& content_type,
                            const std::string& body, const HttpOptions& opt,
                            HttpResponse& out, std::string* err) {
    return curl_request(url, "POST", content_type, body, opt, out, err);
}
bool HttpClient::put_bytes(const std::string& url, const std::string& content_type,
                           const std::string& body, const HttpOptions& opt,
                           HttpResponse& out, std::string* err) {
    return curl_request(url, "PUT", content_type, body, opt, out, err);
}
bool HttpClient::post_multipart(const std::string& url,
                                const std::vector<std::pair<std::string, std::string>>& fields,
                                const std::string& file_field,
                                const std::string& file_name,
                                const std::string& file_content_type,
                                const std::string& file_bytes,
                                const HttpOptions& opt, HttpResponse& out,
                                std::string* err) {
    std::string b = "NAIQQ" + std::to_string(reinterpret_cast<uintptr_t>(&url));
    std::string body;
    for (const auto& f : fields) {
        body += "--" + b + "\r\n";
        body += "Content-Disposition: form-data; name=\"" + f.first + "\"\r\n\r\n";
        body += f.second + "\r\n";
    }
    body += "--" + b + "\r\n";
    body += "Content-Disposition: form-data; name=\"" + file_field + "\"; filename=\"" +
            file_name + "\"\r\n";
    body += "Content-Type: " + file_content_type + "\r\n\r\n";
    body.append(file_bytes.data(), file_bytes.size());
    body += "\r\n--" + b + "--\r\n";
    return curl_request(url, "POST", "multipart/form-data; boundary=" + b, body, opt, out, err);
}
bool HttpClient::get(const std::string& url, const HttpOptions& opt,
                     HttpResponse& out, std::string* err) {
    return curl_request(url, "GET", "", std::string(), opt, out, err);
}

#endif // platform

} // namespace nai
