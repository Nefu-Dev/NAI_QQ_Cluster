// ============================================================================
// web.h — WebReader (URL -> visible text into the two-line context)
// ----------------------------------------------------------------------------
// When a user message contains http(s):// links, WebReader fetches the page
// (via the shared HttpClient), strips <script>/<style>/tags/entities and
// collapses whitespace, then returns a bounded plain-text excerpt. The excerpt
// is appended to the message so the LLM can answer about the link content.
// Runs locally via WinHTTP; time-boxed so a slow page never blocks the queue.
// ============================================================================
#ifndef NAI_WEB_H
#define NAI_WEB_H

#include <string>
#include <vector>

namespace nai {

class WebReader {
public:
    // Collect every http(s):// URL found in text (up to max_urls).
    static std::vector<std::string> extract_urls(const std::string& text, int max_urls = 3);

    // Fetch one page and return its visible plain text, truncated to max_chars.
    // Empty string on any failure (timeout, HTTP error, non-200, parse error).
    static std::string fetch_text(const std::string& url, int timeout_ms,
                                  int max_chars, std::string* err = nullptr);

    // HTML -> visible text: strips script/style/tags, decodes common entities.
    static std::string html_to_text(const std::string& html);
};

} // namespace nai
#endif // NAI_WEB_H
