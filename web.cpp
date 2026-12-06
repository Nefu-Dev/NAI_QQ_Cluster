// ============================================================================
// web.cpp — WebReader implementation (WinHTTP fetch + HTML text extraction)
// ============================================================================
#include "web.h"
#include "http.h"
#include "utils.h"

#include <cctype>

namespace nai {

std::vector<std::string> WebReader::extract_urls(const std::string& text, int max_urls) {
    std::vector<std::string> out;
    static const char* kSchemes[] = {"http://", "https://"};
    for (int s = 0; s < 2 && static_cast<int>(out.size()) < max_urls; ++s) {
        const std::string sch = kSchemes[s];
        size_t pos = 0;
        while ((pos = text.find(sch, pos)) != std::string::npos &&
               static_cast<int>(out.size()) < max_urls) {
            // Consume the URL until whitespace / quote / ASCII punctuation.
            // CJK full-width delimiters (multi-byte) can never end an ASCII
            // URL, so only single-byte chars are tested here.
            size_t b = pos, e = pos;
            while (e < text.size()) {
                char c = text[e];
                if (c == ' ' || c == '\t' || c == '\r' || c == '\n' ||
                    c == '"' || c == '\'' || c == '<' || c == '>' || c == ')') break;
                ++e;
            }
            if (e > b) {
                std::string u = text.substr(b, e - b);
                // trim trailing punctuation that often glues to URLs
                while (!u.empty() && (u.back() == '.' || u.back() == ',' ||
                                      u.back() == ';' || u.back() == ':')) u.pop_back();
                if (!u.empty()) {
                    bool dup = false;
                    for (const auto& x : out) if (x == u) { dup = true; break; }
                    if (!dup) out.push_back(u);
                }
            }
            pos = e;
        }
    }
    return out;
}

std::string WebReader::html_to_text(const std::string& html) {
    std::string out;
    out.reserve(html.size());
    size_t i = 0;
    const size_t n = html.size();
    auto is_ws = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    auto collapse = [&out, &is_ws]() {
        while (!out.empty() && out.back() == ' ') out.pop_back();
    };
    while (i < n) {
        char c = html[i];
        if (c == '<') {
            // tag: skip to '>'
            size_t e = html.find('>', i + 1);
            if (e == std::string::npos) break;
            std::string tag = html.substr(i + 1, e - i - 1);
            // Lowercase prefix for script/style skip decision.
            std::string low;
            for (size_t k = 0; k < tag.size() && k < 16; ++k)
                low += static_cast<char>(::tolower(static_cast<unsigned char>(tag[k])));
            if (low.rfind("script", 0) == 0 || low.rfind("style", 0) == 0) {
                // find matching close tag, case-insensitive block
                std::string close = low.rfind("script", 0) == 0 ? "/script" : "/style";
                size_t ce = html.find(close, e + 1);
                if (ce != std::string::npos) {
                    size_t gt = html.find('>', ce + close.size());
                    if (gt != std::string::npos) { i = gt + 1; continue; }
                }
            }
            i = e + 1;
            continue;
        }
        if (c == '&') {
            // decode a few common entities
            static const struct { const char* e; char r; } kEnt[] = {
                {"amp;", '&'}, {"lt;", '<'}, {"gt;", '>'}, {"nbsp;", ' '},
                {"quot;", '"'}, {"#39;", '\''}, {"apos;", '\''}
            };
            bool handled = false;
            for (auto& en : kEnt) {
                if (html.compare(i + 1, std::char_traits<char>::length(en.e), en.e) == 0) {
                    out.push_back(en.r); i += 1 + std::char_traits<char>::length(en.e); handled = true; break;
                }
            }
            if (handled) continue;
        }
        if (is_ws(c)) {
            if (!out.empty() && out.back() != ' ') out.push_back(' ');
            ++i;
            continue;
        }
        out.push_back(c);
        ++i;
    }
    collapse();
    // Collapse runs of spaces produced by block-level tags.
    std::string final;
    final.reserve(out.size());
    bool prev_space = false;
    for (char c : out) {
        if (c == ' ') { if (!prev_space) final.push_back(' '); prev_space = true; }
        else { final.push_back(c); prev_space = false; }
    }
    return StringUtils::trim(final);
}

std::string WebReader::fetch_text(const std::string& url, int timeout_ms,
                                  int max_chars, std::string* err) {
    if (err) *err = std::string();
    HttpOptions opt;
    opt.timeout_ms = timeout_ms > 0 ? timeout_ms : 8000;
    opt.follow_redirect = true;
    HttpResponse resp;
    std::string e;
    if (!HttpClient::get(url, opt, resp, &e) || !resp.ok()) {
        if (err) *err = e.empty() ? "http " + std::to_string(resp.status) : e;
        return std::string();
    }
    // Only text/html (or missing content-type) pages are meaningful.
    std::string text = html_to_text(resp.body);
    if (max_chars > 0 && static_cast<int>(text.size()) > max_chars)
        text.resize(max_chars);
    return text;
}

} // namespace nai
