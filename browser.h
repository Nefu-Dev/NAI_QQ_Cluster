// ============================================================================
// browser.h — BrowserMCP (complete browser environment the AI can use itself)
// ----------------------------------------------------------------------------
// Gives the AI a full browsing toolset it can call on its own (function
// calling) or that a user can trigger directly with `@browser <tool> [args]`
// (zero LLM tokens):
//
//   browser_fetch(url, max_chars?)   -> visible page text + <title> (bounded)
//   browser_links(url, max_links?)   -> anchor list (title + absolute href)
//   browser_search(query, max?)      -> top web results via Bing (title+url+snippet)
//   browser_shot(url)                -> headless-Edge PNG screenshot of the page
//   browser_download(url)            -> save the page/file into vdesktop/
//   browser_read(file)               -> read a text file back from vdesktop/
//   browser_save(name, content)      -> save text into vdesktop/
//   browser_help                     -> tool catalog + usage
//
// Why a separate module from DesktopMCP: the desktop tools control the local
// machine; the browser tools operate on the web. Keeping them apart lets the
// message pipeline expose exactly one coherent "browse the internet" family to
// the model, teach the AI when to use it (system-prompt guide), and
// auto-forward browser_shot PNGs to the user.
//
// All fetches are time-boxed and bounded (WinHTTP timeouts + char caps) so a
// slow page never blocks the message queue. Headless Edge ships with Windows
// and needs no extra dependency.
// ============================================================================
#ifndef NAI_BROWSER_H
#define NAI_BROWSER_H

#include <string>
#include <vector>

#include "desktop.h"   // DesktopToolSpec (shared MCP-style tool descriptor)

namespace nai {

class BrowserMCP {
public:
    explicit BrowserMCP(bool enabled = true) : enabled_(enabled) {}

    bool enabled() const { return enabled_; }
    void set_enabled(bool e) { enabled_ = e; }

    // Live settings (from AppConfig; applied on pipeline construction).
    void configure(bool enabled, int fetch_timeout_ms, int max_chars, int search_max);

    // MCP-style tool catalog (the function-calling surface shown to the AI).
    std::vector<DesktopToolSpec> list_tools() const;

    // True if this tool belongs to the browser family.
    static bool owns(const std::string& name);

    // Execute a browser tool; returns a short result string ("ERR:" prefixed on
    // failure). Never throws.
    std::string call(const std::string& name, const std::string& args);

private:
    // Tool implementations.
    std::string tool_fetch(const std::string& args);
    std::string tool_links(const std::string& args);
    std::string tool_search(const std::string& args);
    std::string tool_shot(const std::string& args);
    std::string tool_download(const std::string& args);
    std::string tool_read(const std::string& args);
    std::string tool_save(const std::string& args);
    std::string tool_help();

    // Renders a URL with headless Edge into a PNG in cache/browser/.
    // Returns "saved:<path> ..." or "ERR:...".
    std::string browser_shot_png(const std::string& url);

    // Renders a URL with headless Edge and returns the POST-JavaScript DOM
    // (empty string on failure). Used as the fallback for SPA pages whose plain
    // HTTP body only says "requires Javascript".
    std::string edge_dump_dom(const std::string& url, int timeout_ms);

    bool enabled_ = true;
    int  fetch_timeout_ms_ = 10000;
    int  max_chars_ = 3000;
    int  search_max_ = 5;
};

} // namespace nai
#endif // NAI_BROWSER_H
