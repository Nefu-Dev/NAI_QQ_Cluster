// ============================================================================
// http.h — minimal cross-platform HTTP client (WinHTTP / libcurl)
// ----------------------------------------------------------------------------
// Used by the QQ communication layer and the DeepSeek LLM client. On Windows
// it uses WinHTTP (no external dependency); elsewhere it uses libcurl.
// Supports HTTPS POST with a JSON body and GET with a bearer token.
// ============================================================================
#ifndef NAI_HTTP_H
#define NAI_HTTP_H

#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace nai {

struct HttpResponse {
    long status = 0;
    std::string body;
    std::map<std::string, std::string> headers;
    bool ok() const { return status >= 200 && status < 300; }
};

struct HttpOptions {
    std::string bearer_token;      // token value
    std::string auth_scheme = "Bearer";  // "Authorization: <scheme> <token>"
    long        timeout_ms = 15000;
    bool        follow_redirect = false;
};

class HttpClient {
public:
    static bool post_json(const std::string& url, const std::string& json_body,
                          const HttpOptions& opt, HttpResponse& out, std::string* err);
    static bool get(const std::string& url, const HttpOptions& opt,
                    HttpResponse& out, std::string* err);
    // Convenience for image upload (binary body) with content-type override.
    static bool post_bytes(const std::string& url, const std::string& content_type,
                           const std::string& body, const HttpOptions& opt,
                           HttpResponse& out, std::string* err);
    // Raw binary PUT (presigned-URL chunk uploads).
    static bool put_bytes(const std::string& url, const std::string& content_type,
                          const std::string& body, const HttpOptions& opt,
                          HttpResponse& out, std::string* err);
    // multipart/form-data POST: `fields` are text fields, and one file part
    // (file_field -> file_name / file_content_type / file_bytes). Used by the
    // official QQ media upload endpoint (素材上传), which requires multipart
    // form-data (raw byte POSTs are rejected -> "send_voice failed").
    static bool post_multipart(const std::string& url,
                               const std::vector<std::pair<std::string, std::string>>& fields,
                               const std::string& file_field,
                               const std::string& file_name,
                               const std::string& file_content_type,
                               const std::string& file_bytes,
                               const HttpOptions& opt, HttpResponse& out,
                               std::string* err);
};

} // namespace nai
#endif // NAI_HTTP_H
