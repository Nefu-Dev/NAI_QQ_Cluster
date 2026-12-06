// ============================================================================
// browser.cpp — BrowserMCP implementation
// ============================================================================
#include "browser.h"
#include "http.h"
#include "json_min.h"
#include "utils.h"
#include "web.h"

#include <cctype>
#include <cstdio>
#include <fstream>
#include <sstream>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace nai {

using nlohmann::json;

static const char* kTag = "browser";
static const char* kVDir = "vdesktop";

// ---------------------------------------------------------------------------
// Argument helpers: the model passes a JSON object ({"url":...}), while
// `@browser` manual commands pass whitespace-separated tokens. Try JSON first,
// fall back to the whitespace token at 'idx'.
// ---------------------------------------------------------------------------
static int arg_int(const std::string& args, const char* key, int idx, int def) {
    try {
        json j = json::parse(args);
        if (j.is_object() && j.contains(key)) {
            if (j[key].is_number_integer()) return j[key].get<int>();
            if (j[key].is_number()) return static_cast<int>(j[key].get<double>());
            return def;
        }
    } catch (...) {}
    auto t = split_ws(args);
    return (static_cast<int>(t.size()) > idx) ? std::atoi(t[idx].c_str()) : def;
}

static std::string arg_str(const std::string& args, const char* key, int idx,
                           const std::string& def) {
    try {
        json j = json::parse(args);
        if (j.is_object() && j.contains(key)) {
            if (j[key].is_string()) return j[key].get<std::string>();
            return def;
        }
    } catch (...) {}
    auto t = split_ws(args);
    if (static_cast<int>(t.size()) > idx) return t[idx];
    return def;
}

static std::string trim_quotes(const std::string& s) {
    size_t b = s.find_first_not_of(" \t\r\n\"");
    size_t e = s.find_last_not_of(" \t\r\n\"");
    if (b == std::string::npos || e < b) return std::string();
    return s.substr(b, e - b + 1);
}

void BrowserMCP::configure(bool enabled, int fetch_timeout_ms, int max_chars, int search_max) {
    enabled_ = enabled;
    fetch_timeout_ms_ = fetch_timeout_ms > 0 ? fetch_timeout_ms : 10000;
    max_chars_ = max_chars > 0 ? max_chars : 3000;
    search_max_ = (search_max > 0 && search_max <= 10) ? search_max : 5;
}

bool BrowserMCP::owns(const std::string& name) {
    return name == "browser_help" ||
           name.rfind("browser_", 0) == 0;
}

std::vector<DesktopToolSpec> BrowserMCP::list_tools() const {
    return {
        {"browser_fetch", "Fetch a webpage and return its visible text (plus the page title), truncated to a bounded size. Use this to READ the content of a URL the user asked about, or to research a topic the user mentions.",
         R"({"type":"object","properties":{"url":{"type":"string"},"max_chars":{"type":"integer"}},"required":["url"]})"},
        {"browser_search", "Search the web for a query and return the top results (title + URL + snippet). Use this to look up news, facts, current events, prices or anything you do not know, instead of guessing.",
         R"({"type":"object","properties":{"query":{"type":"string"},"max":{"type":"integer"}},"required":["query"]})"},
        {"browser_links", "Fetch a webpage and list its outbound links (title + absolute URL), bounded. Use this to find where to click next or to enumerate navigation.",
         R"({"type":"object","properties":{"url":{"type":"string"},"max_links":{"type":"integer"}},"required":["url"]})"},
        {"browser_shot", "Render any website to a PNG screenshot using the headless Edge browser and return the saved file path. The screenshot is automatically sent to the user as a picture. Call this when the user wants to SEE a page (not just read about it).",
         R"({"type":"object","properties":{"url":{"type":"string"}},"required":["url"]})"},
        {"browser_download", "Download a URL (page or file) into the AI virtual desktop folder (vdesktop/ on local disk); returns saved file path and size. Use this to grab files the user asked for.",
         R"({"type":"object","properties":{"url":{"type":"string"}},"required":["url"]})"},
        {"browser_read", "Read a text file back from the AI virtual desktop folder (returns first 800 chars).",
         R"({"type":"object","properties":{"file":{"type":"string"}},"required":["file"]})"},
        {"browser_save", "Save text content as a file in the AI virtual desktop folder (local disk).",
         R"({"type":"object","properties":{"name":{"type":"string"},"content":{"type":"string"}},"required":["name","content"]})"},
        {"browser_help", "List all browser tools and their usage.", R"({"type":"object"})"}
    };
}

// Percent-encode a UTF-8 string for a URL query.
static std::string url_encode(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() * 3);
    for (unsigned char c : s) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 0x0F]);
        }
    }
    return out;
}

// Extract the <title> of an HTML page.
static std::string extract_title(const std::string& html) {
    size_t b = html.find("<title");
    if (b == std::string::npos) return std::string();
    size_t g = html.find('>', b + 6);
    if (g == std::string::npos) return std::string();
    size_t e = html.find("</title>", g + 1);
    if (e == std::string::npos) return std::string();
    return StringUtils::trim(WebReader::html_to_text(html.substr(g + 1, e - g - 1)));
}

// Resolve a possibly-relative href against a page URL into an absolute http(s)
// URL. Returns empty when it cannot be resolved or is not http(s).
static std::string absolutize(const std::string& href, const std::string& page_url) {
    std::string h = StringUtils::trim(href);
    if (h.empty()) return std::string();
    if (h.rfind("http://", 0) == 0 || h.rfind("https://", 0) == 0) return h;
    if (h.rfind("//", 0) == 0) return "https:" + h;      // protocol-relative
    // Base origin of the page.
    std::string base;
    if (page_url.rfind("https://", 0) == 0) base = page_url.substr(0, page_url.find('/', 8));
    else if (page_url.rfind("http://", 0) == 0) base = page_url.substr(0, page_url.find('/', 7));
    if (base.empty()) return std::string();
    if (h.rfind("/", 0) == 0) return base + h;            // root-relative
    return base + "/" + h;                                // relative
}

// One Bing search result.
struct BingHit { std::string title; std::string url; std::string snippet; };

// Parse Bing's RSS result feed (<item><title>/<link>/<description>). This is a
// deterministic XML surface — used as the fallback when the HTML page comes
// back in a markup shape the li.b_algo parser cannot read.
static std::vector<BingHit> parse_bing_rss(const std::string& xml, int max) {
    std::vector<BingHit> out;
    size_t pos = 0;
    while (static_cast<int>(out.size()) < max) {
        size_t it = xml.find("<item>", pos);
        if (it == std::string::npos) break;
        size_t end = xml.find("</item>", it);
        if (end == std::string::npos) break;
        std::string block = xml.substr(it, end - it);
        auto field = [&](const char* tag) {
            std::string open = std::string("<") + tag + ">";
            std::string close = std::string("</") + tag + ">";
            size_t b = block.find(open);
            if (b == std::string::npos) return std::string();
            size_t e = block.find(close, b);
            if (e == std::string::npos) return std::string();
            return StringUtils::trim(WebReader::html_to_text(
                block.substr(b + open.size(), e - b - open.size())));
        };
        BingHit h;
        h.title = field("title");
        h.url = field("link");
        h.snippet = field("description");
        if (h.snippet.size() > 400) h.snippet = h.snippet.substr(0, 400) + "...";
        if (!h.title.empty() && !h.url.empty() && h.url.find("bing.com") == std::string::npos)
            out.push_back(h);
        pos = end + 7;
    }
    return out;
}

// Parse Bing's search results page (li.b_algo blocks). Robust to markup churn:
// finds <h2><a href="..">title</a></h2> and the following <p> snippet.
static std::vector<BingHit> parse_bing(const std::string& html, int max) {
    std::vector<BingHit> out;
    size_t pos = 0;
    while (static_cast<int>(out.size()) < max) {
        size_t li = html.find("<li class=\"b_algo\"", pos);
        if (li == std::string::npos) break;
        size_t h2 = html.find("<h2", li);
        if (h2 == std::string::npos || h2 > li + 600) { pos = li + 4; continue; }
        size_t a = html.find("<a ", h2);
        if (a == std::string::npos || a > h2 + 400) { pos = li + 4; continue; }
        size_t href = html.find("href=\"", a);
        size_t aend = html.find('>', a);
        if (href == std::string::npos || href > aend || aend == std::string::npos) { pos = li + 4; continue; }
        href += 6;
        size_t he = html.find('"', href);
        if (he == std::string::npos || he > aend) { pos = li + 4; continue; }
        std::string url = html.substr(href, he - href);
        size_t tclose = html.find("</a>", aend);
        if (tclose == std::string::npos) { pos = li + 4; continue; }
        std::string title = StringUtils::trim(
            WebReader::html_to_text(html.substr(aend + 1, tclose - aend - 1)));
        // Skip Bing navigation / image links.
        if (url.find("/search?") != std::string::npos ||
            url.find("/images/") != std::string::npos ||
            url.find("bing.com") != std::string::npos) { pos = tclose + 4; continue; }
        if (title.empty()) { pos = tclose + 4; continue; }
        // Snippet: first <p ...> after the h2 block.
        std::string snippet;
        size_t p = html.find("<p", tclose);
        if (p != std::string::npos && p < li + 3000) {
            size_t pg = html.find('>', p);
            size_t pe = html.find("</p>", pg);
            if (pg != std::string::npos && pe != std::string::npos)
                snippet = StringUtils::trim(WebReader::html_to_text(html.substr(pg + 1, pe - pg - 1)));
        }
        if (snippet.size() > 400) snippet = snippet.substr(0, 400) + "...";
        out.push_back(BingHit{title, url, snippet});
        pos = tclose + 4;
    }
    return out;
}

std::string BrowserMCP::tool_fetch(const std::string& args) {
    std::string url = trim_quotes(arg_str(args, "url", 0, ""));
    int max_chars = arg_int(args, "max_chars", 1, max_chars_);
    if (url.empty()) return "ERR:usage browser_fetch <url>";
    if (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0) url = "https://" + url;
    // Single fetch: one HTTP GET gives both the <title> and the visible text.
    HttpOptions opt; opt.timeout_ms = fetch_timeout_ms_; opt.follow_redirect = true;
    HttpResponse resp; std::string e;
    if (!HttpClient::get(url, opt, resp, &e) || !resp.ok())
        return "ERR:browser_fetch failed: " + (e.empty() ? "http " + std::to_string(resp.status) : e);
    std::string html = resp.body;
    std::string title = extract_title(html);
    std::string text = StringUtils::trim(WebReader::html_to_text(html));
    // SPA fallback: a JavaScript-only page returns a stub ("This site requires
    // Javascript…"), which used to make the bot report the site as empty. Re-render
    // it in headless Edge and read the DOM AFTER scripts have run.
    auto js_stub = [](const std::string& t) {
        return t.size() < 80 ||
               t.find("requires Javascript") != std::string::npos ||
               t.find("requires JavaScript") != std::string::npos ||
               t.find("enable Javascript") != std::string::npos ||
               t.find("enable JavaScript") != std::string::npos ||
               t.find("请启用 JavaScript") != std::string::npos ||
               t.find("请启用JavaScript") != std::string::npos;
    };
    if (js_stub(text)) {
        std::string dom = edge_dump_dom(url, fetch_timeout_ms_ * 3 > 30000 ? fetch_timeout_ms_ * 3 : 30000);
        Logger::info("browser", "js-stub fetch -> dump-dom bytes=" + std::to_string(dom.size()));
        if (!dom.empty()) {
            std::string t2 = StringUtils::trim(WebReader::html_to_text(dom));
            if (!t2.empty() && t2.size() > text.size()) {
                text = t2;
                std::string t2title = extract_title(dom);
                if (title.empty()) title = t2title;
            }
        }
    }
    int cap = max_chars > 0 ? max_chars : max_chars_;
    if (static_cast<int>(text.size()) > cap) text = text.substr(0, cap) + "...(truncated)";
    std::ostringstream o;
    o << "URL: " << url << "\n";
    if (!title.empty()) o << "\xe6\xa0\x87\xe9\xa2\x98: " << title << "\n";   // "标题"
    o << "\xe6\xad\xa3\xe6\x96\x87: " << text;                                // "正文"
    return o.str();
}

std::string BrowserMCP::tool_links(const std::string& args) {
    std::string url = trim_quotes(arg_str(args, "url", 0, ""));
    int max_links = arg_int(args, "max_links", 1, 10);
    if (url.empty()) return "ERR:usage browser_links <url>";
    if (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0) url = "https://" + url;
    HttpOptions opt; opt.timeout_ms = fetch_timeout_ms_; opt.follow_redirect = true;
    HttpResponse resp; std::string e;
    if (!HttpClient::get(url, opt, resp, &e) || !resp.ok())
        return "ERR:browser_links failed: " + (e.empty() ? "http " + std::to_string(resp.status) : e);
    std::string html = resp.body;
    // Collect <a href="...">text</a> pairs.
    std::vector<std::pair<std::string, std::string>> links;
    size_t pos = 0;
    while (links.size() < 60) {
        size_t a = html.find("<a ", pos);
        if (a == std::string::npos) break;
        size_t href = html.find("href=\"", a);
        size_t gt = html.find('>', a);
        if (href != std::string::npos && gt != std::string::npos && href < gt) {
            size_t he = html.find('"', href + 6);
            size_t close = html.find("</a>", gt);
            if (he != std::string::npos && close != std::string::npos) {
                std::string h = html.substr(href + 6, he - href - 6);
                std::string text = StringUtils::trim(
                    WebReader::html_to_text(html.substr(gt + 1, close - gt - 1)));
                if (!text.empty() && text.size() < 120) {
                    std::string abs = absolutize(h, url);
                    if (!abs.empty()) links.emplace_back(text, abs);
                }
            }
        }
        pos = a + 3;
    }
    if (links.empty()) return "browser_links: page has no usable links";
    std::ostringstream o;
    int n = 0;
    for (auto& l : links) {
        if (n >= (max_links > 0 ? max_links : 10)) break;
        if (n) o << "\n";
        o << (n + 1) << ". " << l.first << " -> " << l.second;
        ++n;
    }
    return o.str();
}

std::string BrowserMCP::tool_search(const std::string& args) {
    std::string q = trim_quotes(arg_str(args, "query", 0, ""));
    int max = arg_int(args, "max", 1, search_max_);
    if (q.empty()) return "ERR:usage browser_search <query>";
    std::string url = "https://www.bing.com/search?q=" + url_encode(q) +
                      "&setlang=zh-CN&count=" + std::to_string(max > 0 ? max : search_max_);
    HttpOptions opt; opt.timeout_ms = fetch_timeout_ms_; opt.follow_redirect = true;
    HttpResponse resp; std::string e;
    if (!HttpClient::get(url, opt, resp, &e) || !resp.ok()) {
        // One fallback attempt via cn.bing.com (China routing).
        std::string url2 = "https://cn.bing.com/search?q=" + url_encode(q);
        if (!HttpClient::get(url2, opt, resp, &e) || !resp.ok())
            return "ERR:browser_search failed: " + (e.empty() ? "http " + std::to_string(resp.status) : e);
    }
    auto hits = parse_bing(resp.body, max > 0 ? max : search_max_);
    if (hits.empty()) {
        // Both engines may answer a bot-style request with a markup shape the
        // HTML parser cannot read. Bing's RSS feed is deterministic XML, so use
        // it as the last resort instead of telling the AI "no results" while
        // results plainly exist.
        std::string rss_url = "https://www.bing.com/search?format=rss&q=" + url_encode(q);
        HttpResponse r2; std::string e2;
        if (HttpClient::get(rss_url, opt, r2, &e2) && r2.ok()) {
            hits = parse_bing_rss(r2.body, max > 0 ? max : search_max_);
        }
    }
    // Relevance gate: for an unknown term Bing sometimes answers with generic
    // "popular search" filler. Feeding that to the model makes it hallucinate,
    // so keep only hits that actually mention the query and report "no results"
    // otherwise.
    if (!hits.empty()) {
        std::vector<std::string> toks;
        std::string cur;
        for (char c : q) {
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == ',') {
                if (cur.size() >= 3) toks.push_back(StringUtils::to_lower(cur));
                cur.clear();
            } else {
                cur.push_back(c);
            }
        }
        if (cur.size() >= 3) toks.push_back(StringUtils::to_lower(cur));
        if (!toks.empty()) {
            std::vector<BingHit> keep;
            for (const auto& h : hits) {
                std::string blob = StringUtils::to_lower(h.title + " " + h.url + " " + h.snippet);
                bool rel = false;
                for (const auto& t : toks) {
                    if (blob.find(t) != std::string::npos) { rel = true; break; }
                }
                if (rel) keep.push_back(h);
            }
            hits.swap(keep);
        }
    }
    if (hits.empty()) return "browser_search: no results for \"" + q + "\"";
    std::ostringstream o;
    o << "search \"" << q << "\":";
    for (size_t i = 0; i < hits.size(); ++i) {
        o << "\n" << (i + 1) << ". " << hits[i].title << "\n    " << hits[i].url;
        if (!hits[i].snippet.empty()) o << "\n    " << hits[i].snippet;
    }
    return o.str();
}

// Headless-Edge render of a URL into a PNG (no extra dependency; Edge ships
// with Windows). Same technique as DesktopMCP::tool_browser_shot.
namespace {

// Launch a command line inside a "kill on close" job object and harvest the
// output file. Waiting for the headless Chromium process to EXIT is unreliable
// in practice: it sometimes writes the whole payload and then lingers, and when
// launched through cmd.exe it may detach entirely. Both failure modes used to
// surface as "empty output / timeout". Poll the file instead, then kill the
// whole process tree via the job handle.
std::string harvest_child_output(const std::string& cmdline,
                                 const std::string& out_abs,
                                 int deadline_ms,
                                 bool want_html_end) {
    HANDLE job = CreateJobObjectA(nullptr, nullptr);
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jl{};
        jl.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jl, sizeof(jl));
    }
    STARTUPINFOA si{}; si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    std::vector<char> cb(cmdline.begin(), cmdline.end());
    cb.push_back('\0');
    if (!CreateProcessA(nullptr, cb.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        if (job) CloseHandle(job);
        return "";
    }
    if (job) AssignProcessToJobObject(job, pi.hProcess);

    ULONGLONG start = GetTickCount64();
    ULONGLONG last_change = start;
    size_t last_size = 0;
    while (GetTickCount64() - start < static_cast<ULONGLONG>(deadline_ms)) {
        Sleep(150);
        WIN32_FILE_ATTRIBUTE_DATA fa{};
        size_t sz = 0;
        if (GetFileAttributesExA(out_abs.c_str(), GetFileExInfoStandard, &fa))
            sz = static_cast<size_t>(fa.nFileSizeLow);
        if (sz != last_size) {
            last_size = sz;
            last_change = GetTickCount64();
        }
        bool done = sz > 200;
        if (done) {
            // A PNG is only usable once the IEND chunk is on disk: Edge streams
            // the image out, so an early "big enough" file is a truncated picture
            // that QQ will happily upload as a broken image.
            bool is_png = out_abs.size() > 4 &&
                          (out_abs.compare(out_abs.size() - 4, 4, ".png") == 0 ||
                           out_abs.compare(out_abs.size() - 4, 4, ".PNG") == 0);
            if (is_png) {
                std::ifstream f(out_abs, std::ios::binary);
                if (f.is_open()) {
                    std::size_t probe = sz < 96 ? sz : 96;
                    f.seekg(static_cast<std::streamoff>(sz - probe), std::ios::beg);
                    std::string tail(probe, '\0');
                    f.read(&tail[0], static_cast<std::streamsize>(probe));
                    if (tail.find("IEND") == std::string::npos) done = false;
                }
            }
        }
        if (done && want_html_end) {
            std::ifstream f(out_abs, std::ios::binary);
            if (f.is_open()) {
                std::size_t probe = sz < 4096 ? sz : 4096;
                f.seekg(static_cast<std::streamoff>(sz - probe), std::ios::beg);
                std::string tail(probe, '\0');
                f.read(&tail[0], static_cast<std::streamsize>(probe));
                if (tail.find("</html>") == std::string::npos &&
                    tail.find("</HTML>") == std::string::npos)
                    done = false;
            }
        }
        // Settled: the writer stopped growing and left something usable.
        if (done) break;
        if (sz > 200 && GetTickCount64() - last_change > 2500) break;
    }

    std::ostringstream ss;
    {
        std::ifstream ifs(out_abs, std::ios::in | std::ios::binary);
        if (ifs.is_open()) ss << ifs.rdbuf();
    }
    TerminateProcess(pi.hProcess, 0);
    if (job) CloseHandle(job);          // kills cmd.exe AND its Edge tree
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return ss.str();
}

}  // namespace

std::string BrowserMCP::browser_shot_png(const std::string& url) {
    const char* edge_cands[] = {
        "C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe",
        "C:\\Program Files\\Microsoft\\Edge\\Application\\msedge.exe"
    };
    std::string exe;
    for (auto c : edge_cands) {
        if (GetFileAttributesA(c) != INVALID_FILE_ATTRIBUTES) { exe = c; break; }
    }
    if (exe.empty()) return "ERR:msedge not found (browser_shot unavailable)";

    StringUtils::ensure_dir("cache/browser");
    // Absolute output path: Edge resolves a relative --screenshot path against
    // ITS OWN working directory, so a relative name silently produced nothing.
    char cwd[MAX_PATH] = {0};
    GetCurrentDirectoryA(MAX_PATH, cwd);
    std::string base = std::string(cwd), rel = "cache\\browser";
    std::string out_rel = "shot_" + std::to_string(GetTickCount64()) + ".png";
    std::string out_abs = base + "\\" + rel + "\\" + out_rel;
    // Unique profile per invocation: a SHARED profile dir is locked by whatever
    // headless Edge ran last, and the next render then exits without a picture.
    std::string prof_name = "_prof_" + std::to_string(GetTickCount64());
    std::string prof = base + "\\" + rel + "\\" + prof_name;
    StringUtils::ensure_dir(prof);

    // A cold Edge start occasionally renders nothing at all (the same failure
    // `dump-dom` already retries): retry once with a fresh profile and a fresh
    // output path instead of handing the model a dead end.
    for (int attempt = 0; attempt < 2; ++attempt) {
        std::string cmd = "\"" + exe + "\" --headless=new --disable-gpu --hide-scrollbars "
                          "--no-first-run --no-default-browser-check --disable-extensions "
                          "--run-all-compositor-stages-before-draw "
                          "--virtual-time-budget=8000 --window-size=1280,900 "
                          "--user-data-dir=\"" + prof + "\" "
                          "--screenshot=\"" + out_abs + "\" \"" + url + "\"";

        // Wait on the FILE, not on the process (a lingering Edge used to make every
        // render look like a timeout even though the PNG was already written).
        harvest_child_output(cmd, out_abs, 45000, false);

        WIN32_FILE_ATTRIBUTE_DATA fa{};
        if (GetFileAttributesExA(out_abs.c_str(), GetFileExInfoStandard, &fa) &&
            (fa.nFileSizeHigh * 4096LL + fa.nFileSizeLow) > 200) {
            std::ostringstream o;
            o << "saved:" << rel << "\\" << out_rel
              << " size:" << (fa.nFileSizeHigh * 4096LL + fa.nFileSizeLow) << " bytes";
            return o.str();
        }
        Logger::warn("browser", "screenshot attempt " + std::to_string(attempt + 1) +
                                    " produced nothing: " + out_abs);
        DeleteFileA(out_abs.c_str());
        // Fresh profile + output path for the retry.
        prof = base + "\\" + rel + "\\_prof_" + std::to_string(GetTickCount64()) + "_r";
        StringUtils::ensure_dir(prof);
        out_rel = "shot_" + std::to_string(GetTickCount64()) + "_r.png";
        out_abs = base + "\\" + rel + "\\" + out_rel;
    }
    return "ERR:browser produced no image after 2 attempts (page may be unreachable)";
}

// Render a URL with headless Edge and return the DOM AFTER JavaScript runs.
// Plain HTTP fetches only see the pre-JS stub ("requires Javascript") that SPA
// sites serve; this is the only way to actually read them.
std::string BrowserMCP::edge_dump_dom(const std::string& url, int timeout_ms) {
    const char* edge_cands[] = {
        "C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe",
        "C:\\Program Files\\Microsoft\\Edge\\Application\\msedge.exe"
    };
    std::string exe;
    for (auto c : edge_cands) {
        if (GetFileAttributesA(c) != INVALID_FILE_ATTRIBUTES) { exe = c; break; }
    }
    if (exe.empty()) return "";
    StringUtils::ensure_dir("cache/browser");
    char cwd[MAX_PATH] = {0};
    GetCurrentDirectoryA(MAX_PATH, cwd);
    std::string base = std::string(cwd);
    std::string prof_name = "_domprof_" + std::to_string(GetTickCount64());
    std::string prof = base + "\\cache\\browser\\" + prof_name;
    StringUtils::ensure_dir(prof);
    std::string out_abs = base + "\\cache\\browser\\dom_" +
                          std::to_string(GetTickCount64()) + ".html";
    // --dump-dom writes to stdout; route it through cmd's redirection so no
    // pipe plumbing is needed.
    auto build_inner = [&](const std::string& pdir, const std::string& ofile) {
        return "\"" + exe + "\" --headless=new --disable-gpu --no-first-run "
               "--no-default-browser-check --disable-extensions "
               "--virtual-time-budget=8000 --user-data-dir=\"" + pdir + "\" "
               "--dump-dom \"" + url + "\" > \"" + ofile + "\" 2>nul";
    };
    // `cmd.exe /s /c ""<exe>" … > "<file>""` is the shape that actually works:
    // the outer pair of quotes keeps cmd from mangling the inner exe path.
    // A cold first launch occasionally renders nothing at all, so make one
    // bounded retry with a fresh profile before giving up.
    std::string dom;
    int budget = timeout_ms > 0 ? timeout_ms : 30000;
    int per_try = budget >= 30000 ? 20000 : (budget / 2 > 0 ? budget / 2 : 10000);
    for (int attempt = 0; attempt < 2 && dom.empty(); ++attempt) {
        std::string inner = build_inner(prof, out_abs);
        std::string cmdline = "cmd.exe /s /c \"" + inner + "\"";
        dom = harvest_child_output(cmdline, out_abs, per_try, true);
        DeleteFileA(out_abs.c_str());
        if (dom.empty()) {
            // Fresh profile + output path for the second attempt.
            prof = base + "\\cache\\browser\\_domprof_" +
                   std::to_string(GetTickCount64()) + "_r";
            StringUtils::ensure_dir(prof);
            out_abs = base + "\\cache\\browser\\dom_" +
                      std::to_string(GetTickCount64()) + "_r.html";
            Logger::warn("browser", "dump-dom empty, retrying (attempt 2)");
        }
    }
    Logger::info("browser", "edge_dump_dom bytes=" + std::to_string(dom.size()) +
                              " url=" + url);
    // Drop <style>/<script> blocks: their text is not page content and would
    // otherwise be dumped into the model context as CSS soup.
    auto strip_block = [&](const std::string& open, const std::string& close) {
        size_t p = 0;
        while ((p = dom.find(open, p)) != std::string::npos) {
            size_t e = dom.find(close, p);
            if (e == std::string::npos) break;
            dom.erase(p, e + close.size() - p);
        }
    };
    strip_block("<style", "</style>");
    strip_block("<script", "</script>");
    return dom;
}

std::string BrowserMCP::tool_shot(const std::string& args) {
    std::string url = trim_quotes(arg_str(args, "url", 0, ""));
    if (url.empty()) return "ERR:usage browser_shot <url>";
    if (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0) url = "https://" + url;
    return browser_shot_png(url);
}

std::string BrowserMCP::tool_download(const std::string& args) {
    std::string u = trim_quotes(arg_str(args, "url", 0, ""));
    if (u.empty() || (u.rfind("http://", 0) != 0 && u.rfind("https://", 0) != 0))
        return "ERR:usage browser_download <http(s)://url>";
    StringUtils::ensure_dir(kVDir);
    HttpOptions opt; opt.timeout_ms = 45000; opt.follow_redirect = true;
    HttpResponse resp; std::string err;
    if (!HttpClient::get(u, opt, resp, &err)) return "ERR:download failed: " + err;
    if (!resp.ok()) return "ERR:download HTTP " + std::to_string(resp.status);
    std::string name = u;
    size_t q = name.find('?'); if (q != std::string::npos) name.erase(q);
    size_t sl = name.find_last_of('/');
    if (sl != std::string::npos) name = name.substr(sl + 1);
    if (name.empty()) name = "download_" + std::to_string(GetTickCount64()) + ".bin";
    std::string file = std::string(kVDir) + "/" + name;
    std::ofstream ofs(file, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return "ERR:write " + file + " failed";
    ofs.write(resp.body.data(), static_cast<std::streamsize>(resp.body.size()));
    ofs.close();
    std::ostringstream o;
    o << "saved:" << file << " size:" << resp.body.size() << " bytes";
    return o.str();
}

std::string BrowserMCP::tool_read(const std::string& args) {
    std::string file = trim_quotes(arg_str(args, "file", 0, ""));
    if (file.empty()) return "ERR:usage browser_read <file>";
    if (file.find("..") != std::string::npos) return "ERR:invalid path";
    std::string full = std::string(kVDir) + "/" + file;
    std::ifstream ifs(full, std::ios::in | std::ios::binary);
    if (!ifs.is_open()) return "ERR:no such file in vdesktop: " + file;
    std::ostringstream ss; ss << ifs.rdbuf();
    std::string txt = ss.str();
    if (txt.size() > 800) txt = txt.substr(0, 800) + "...(truncated)";
    return "content:" + txt;
}

std::string BrowserMCP::tool_save(const std::string& args) {
    // JSON {"name":..., "content":...} (AI path) or "name content" (manual path).
    std::string name, content;
    try {
        json j = json::parse(args);
        if (j.is_object() && j.contains("name") && j.contains("content")) {
            name = j["name"].get<std::string>();
            content = j["content"].get<std::string>();
        }
    } catch (...) {}
    if (name.empty()) {
        std::string raw = args;
        size_t sp = raw.find(' ');
        if (sp == std::string::npos) return "ERR:usage browser_save <name> <content>";
        name = raw.substr(0, sp);
        content = raw.substr(sp + 1);
    }
    name = trim_quotes(name);
    if (name.empty()) return "ERR:usage browser_save <name> <content>";
    if (name.find("..") != std::string::npos) return "ERR:invalid path";
    StringUtils::ensure_dir(kVDir);
    std::string full = std::string(kVDir) + "/" + name;
    std::ofstream ofs(full, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return "ERR:write " + full + " failed";
    ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
    ofs.close();
    return "saved:" + full + " size:" + std::to_string(content.size()) + " bytes";
}

std::string BrowserMCP::tool_help() {
    std::string out;
    for (const auto& s : list_tools()) out += s.name + " ";
    return "browser tools: " + out;
}

std::string BrowserMCP::call(const std::string& name, const std::string& args) {
    if (!enabled_) return "ERR:browser disabled";
    if (name == "browser_fetch") return tool_fetch(args);
    if (name == "browser_links") return tool_links(args);
    if (name == "browser_search") return tool_search(args);
    if (name == "browser_shot") return tool_shot(args);
    if (name == "browser_download") return tool_download(args);
    if (name == "browser_read") return tool_read(args);
    if (name == "browser_save") return tool_save(args);
    if (name == "browser_help") return tool_help();
    return "ERR:unknown tool " + name;
}

} // namespace nai
