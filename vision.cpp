// ============================================================================
// vision.cpp — VisionManager (cloud / local YOLO / SOLO local semantic)
// ============================================================================
#include "vision.h"
#include "http.h"
#include "json_min.h"
#include "solo.h"
#include "utils.h"

#include <chrono>
#include <cstdio>
#include <exception>
#include <fstream>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace nai {

static const char* kTag = "vision";

VisionManager::VisionManager() {
    running_.store(true);
    worker_ = std::thread(&VisionManager::worker_loop, this);
}

VisionManager::~VisionManager() {
    running_.store(false);
    if (worker_.joinable()) worker_.join();
}

void VisionManager::set_config(const VisionConfig& cfg) {
    std::lock_guard<std::mutex> lock(m_);
    cfg_ = cfg;
}

void VisionManager::process_image(std::string image_bytes, std::string target, bool is_private) {
    std::lock_guard<std::mutex> lock(m_);
    inbox_.push_back(Job{std::move(image_bytes), std::move(target), is_private});
}

// Synchronous recognition of a locally produced image (virtual-screen capture).
// Order: local SOLO/VLM understanding (no network, no quota) -> cloud service
// as a last resort. Returns empty text on failure and fills *err.
std::string VisionManager::describe_bytes(const std::string& image_bytes,
                                          std::string* err) {
    if (image_bytes.empty()) {
        if (err) *err = "empty image";
        return std::string();
    }
    std::string local_err;
    std::string desc = StringUtils::trim(solo_recognize(image_bytes, &local_err));
    if (!desc.empty()) {
        last_ok_.store(true);
        return desc;
    }
    std::string cloud_err;
    std::string cloud = StringUtils::trim(cloud_recognize(image_bytes, &cloud_err));
    if (!cloud.empty()) {
        last_ok_.store(true);
        return cloud;
    }
    last_ok_.store(false);
    if (err) *err = "local: " + local_err + " cloud: " + cloud_err;
    return std::string();
}

std::string VisionManager::cloud_recognize(const std::string& image_bytes, std::string* err) {
    // Submit the original image binary to the cloud vision service and get a
    // description. Endpoint is configurable; extend HttpOptions as needed.
    HttpOptions opt;
    opt.timeout_ms = cfg_.timeout_ms;
    HttpResponse resp;
    if (!HttpClient::post_bytes("https://vision.example.local/describe",
                                "application/octet-stream", image_bytes, opt, resp, err))
        return std::string();
    if (!resp.ok()) { if (err) *err = "vision http " + std::to_string(resp.status); return std::string(); }
    // Response body is expected to be plain text description here.
    return resp.body;
}

std::string VisionManager::yolo_recognize(const std::string& /*image_bytes*/, std::string* err) {
    // ---- LOCAL YOLO PLUG SEAM ---------------------------------------------
    // Load cfg_.yolo_model_path (e.g. yolov8n.onnx via ONNX Runtime, or NCNN)
    // and run detection on the image. The result is a comma-joined class list
    // like "person, dog". The stub returns a neutral description so the
    // pipeline stays functional; replace infer() with the real engine.
    // -----------------------------------------------------------------------
    if (err) *err = std::string();
    return "图片中识别到物体";
}

// One-shot process capture: run `<cmd> <arg>` and read its stdout (used to
// shell out to the user's .venv python for YOLO object detection). Returns
// captured stdout (trimmed) or empty on failure/timeout.
std::string VisionManager::run_capture(const std::string& cmd, const std::string& arg,
                                       int timeout_ms) {
    if (cmd.empty()) return std::string();
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa); sa.bInheritHandle = TRUE;
    HANDLE r, w;
    if (!CreatePipe(&r, &w, &sa, 0)) return std::string();
    SetHandleInformation(r, HANDLE_FLAG_INHERIT, 0);
    std::string quoted = cmd;
    if (quoted.find(' ') != std::string::npos) quoted = "\"" + quoted + "\"";
    std::string cmdline = quoted + " " + arg;
    STARTUPINFOA si{}; si.cb = sizeof(si); si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = w; si.hStdError = w; si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi{};
    std::string cmdline_buf = cmdline;
    if (!CreateProcessA(nullptr, cmdline_buf.data(), nullptr, nullptr, TRUE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        CloseHandle(r); CloseHandle(w); return std::string();
    }
    CloseHandle(w);
    std::string out;
    DWORD deadline = GetTickCount() + static_cast<DWORD>(timeout_ms);
    char buf[4096];
    for (;;) {
        DWORD avail = 0;
        if (PeekNamedPipe(r, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
            DWORD rd = 0;
            if (ReadFile(r, buf, sizeof(buf) - 1, &rd, nullptr)) {
                buf[rd] = 0; out.append(buf, rd);
            }
        } else {
            // Check for child exit to avoid busy loop.
            if (WaitForSingleObject(pi.hProcess, 30) == WAIT_OBJECT_0) break;
            if (GetTickCount() >= deadline) break; // timeout
        }
    }
    WaitForSingleObject(pi.hProcess, 200);
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess); CloseHandle(r);
    // Trim.
    size_t b = out.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return std::string();
    size_t e = out.find_last_not_of(" \t\r\n");
    return out.substr(b, e - b + 1);
}

// ---------------------------------------------------------------------------
// SOLO web enrichment: Bing-search the recognized subject (YOLO classes etc.)
// and return the top hits as short text so the local description is informed
// by current web context (meme meaning, entity info...). Best-effort.
// ---------------------------------------------------------------------------
static std::string url_encode_q(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() * 3);
    for (unsigned char c : s) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%'); out.push_back(hex[c >> 4]); out.push_back(hex[c & 0x0F]);
        }
    }
    return out;
}

// Tiny HTML-text stripper for search snippets (same family as WebReader).
static std::string solo_html_to_text(const std::string& h) {
    std::string out;
    out.reserve(h.size());
    bool tag = false;
    for (char c : h) {
        if (c == '<') { tag = true; continue; }
        if (c == '>') { tag = false; continue; }
        if (!tag) out.push_back(c);
    }
    return out;
}

// Extract up to `max` Bing result snippets: title | url | snippet.
static std::string solo_extract_hits(const std::string& html, int max, int max_chars) {
    std::string out;
    size_t pos = 0;
    for (int n = 0; n < max; ++n) {
        size_t li = html.find("<li class=\"b_algo\"", pos);
        if (li == std::string::npos) break;
        size_t h2 = html.find("<h2", li);
        if (h2 == std::string::npos || h2 > li + 600) { pos = li + 4; continue; }
        size_t a = html.find("<a ", h2);
        if (a == std::string::npos || a > h2 + 400) { pos = li + 4; continue; }
        size_t aend = html.find('>', a);
        size_t tclose = html.find("</a>", aend);
        if (aend == std::string::npos || tclose == std::string::npos) { pos = li + 4; continue; }
        std::string title = StringUtils::trim(solo_html_to_text(html.substr(aend + 1, tclose - aend - 1)));
        if (title.empty()) { pos = tclose + 4; continue; }
        std::string snippet;
        size_t p = html.find("<p", tclose);
        if (p != std::string::npos && p < li + 3000) {
            size_t pg = html.find('>', p);
            size_t pe = html.find("</p>", pg);
            if (pg != std::string::npos && pe != std::string::npos)
                snippet = StringUtils::trim(solo_html_to_text(html.substr(pg + 1, pe - pg - 1)));
        }
        if (snippet.size() > 200) snippet = snippet.substr(0, 200) + "...";
        std::string piece = title;
        if (!snippet.empty()) piece += "：" + snippet;
        if (out.size() + piece.size() + 2 > static_cast<size_t>(max_chars)) break;
        if (!out.empty()) out += " | ";
        out += piece;
        pos = tclose + 4;
    }
    return out;
}

std::string VisionManager::solo_web_enrich(const std::string& desc) {
    if (!cfg_.solo_web_search_enabled || desc.empty()) return std::string();
    // Subject: prefer the YOLO object list, else the first sentence of the
    // baseline description (skip trivial boilerplate).
    std::string subject;
    size_t ys = desc.find("图中包含：");
    if (ys != std::string::npos) {
        subject = desc.substr(ys + 6);
        if (subject.size() > 48) subject = subject.substr(0, 48);
    } else if (StringUtils::count_cjk(desc) >= 4 && desc.size() > 12) {
        subject = desc.substr(0, 48);
    }
    if (subject.empty()) return std::string();
    size_t cut = subject.find_first_of("。！？\n");
    if (cut != std::string::npos) subject = subject.substr(0, cut);
    subject = StringUtils::trim(subject);
    if (subject.empty() || subject.size() < 2) return std::string();
    if (subject.find("偏亮") != std::string::npos || subject.find("偏暗") != std::string::npos)
        return std::string(); // pure brightness baseline -> nothing to look up

    std::string url = "https://www.bing.com/search?q=" + url_encode_q(subject) + "&setlang=zh-CN";
    HttpOptions o; o.timeout_ms = cfg_.solo_web_search_timeout_ms > 0
                                      ? cfg_.solo_web_search_timeout_ms : 6000;
    o.follow_redirect = true;
    HttpResponse r; std::string e;
    if (!HttpClient::get(url, o, r, &e) || !r.ok()) {
        std::string url2 = "https://cn.bing.com/search?q=" + url_encode_q(subject);
        if (!HttpClient::get(url2, o, r, &e) || !r.ok()) return std::string();
    }
    std::string hits = solo_extract_hits(r.body, 2, cfg_.solo_web_search_max_chars > 0
                                                     ? cfg_.solo_web_search_max_chars : 500);
    if (hits.empty()) return std::string();
    return "（联网参考：" + hits + "）";
}

// SOLO local semantic understanding: a short Chinese description built from
// (1) GDI+ pixel statistics (baseline, always works), (2) YOLO object classes
// via the user's .venv (real local detection), (3) a VLM server description
// when a local OpenAI-compatible VLM is reachable. Fully local, low-resource.
std::string VisionManager::solo_recognize(const std::string& image_bytes, std::string* err) {
    // 0) Identical-image cache hit -> skip ALL recognition work (sticker spam,
    //    repeated memes are answered instantly).
    bool hit = false;
    std::string cached = cache_get(image_bytes, &hit);
    if (hit) { if (err) *err = std::string(); return cached; }

    std::string desc;
    // 1) Baseline from pixel statistics (SoloImage, zero external deps) plus
    //    the meme/sticker emotion tag.
    SoloImage img;
    std::string e;
    if (img.load(image_bytes, &e)) {
        desc = img.baseline_description();
        desc += img.meme_emotion();
    }
    // 2) YOLO object detection: prefer the resident HTTP worker (model loaded
    //    once, fast), fall back to the one-shot subprocess if unavailable.
    if (cfg_.solo_use_yolo && !cfg_.solo_python.empty() && !cfg_.solo_yolo_script.empty()) {
        // Persist image to a temp file for the python worker.
        StringUtils::ensure_dir("cache/solo");
        std::string tmp_img = "cache/solo/solo_in.png";
        {
            std::ofstream ofs(tmp_img, std::ios::binary | std::ios::trunc);
            if (ofs.is_open()) ofs.write(image_bytes.data(), static_cast<std::streamsize>(image_bytes.size()));
        }
        std::string cleaned;
        if (yolo_server_up_.load()) cleaned = yolo_http_describe(tmp_img, &e);
        if (cleaned.empty()) {
            // Fallback: one-shot subprocess (kept for robustness).
            std::string classes = run_capture(cfg_.solo_python, "\"" + cfg_.solo_yolo_script + "\" \"" + tmp_img + "\"",
                                              cfg_.solo_proc_timeout_ms);
            // run_capture merges stderr, so ultralytics log lines ("Loading ...",
            // "Using ONNX Runtime ...", "Ultralytics ...") precede the real result.
            // Keep only the last non-empty, non-log line (the class list).
            std::string last_nonlog;
            size_t pos = 0, nl = 0;
            while (pos <= classes.size() && nl != std::string::npos) {
                nl = classes.find('\n', pos);
                std::string line = classes.substr(pos, (nl == std::string::npos) ? std::string::npos : nl - pos);
                if (nl == std::string::npos) pos = classes.size() + 1;
                else pos = nl + 1;
                std::string t = StringUtils::trim(line);
                if (!t.empty() && t.find("Loading") == std::string::npos &&
                    t.find("Using") == std::string::npos && t.find("Ultralytics") == std::string::npos &&
                    t.find("WARNING") == std::string::npos) last_nonlog = t;
            }
            cleaned = last_nonlog;
        }
        if (!cleaned.empty()) {
            if (!desc.empty()) desc += "，";
            desc += "图中包含：" + cleaned;
        }
        std::remove(tmp_img.c_str());
    }
    if (err) *err = std::string();
    if (desc.empty()) desc = "图片";
    // SOLO upgrade: enrich with online context when a concrete subject exists.
    std::string extra = solo_web_enrich(desc);
    if (!extra.empty()) {
        if (desc.size() + extra.size() > 400) desc = desc.substr(0, 400);
        desc += extra;
    }
    cache_put(image_bytes, desc);
    return desc;
}

// ---------------------------------------------------------------------------
// Image-description cache (FNV-1a hash -> text, FIFO eviction).
// ---------------------------------------------------------------------------
uint64_t VisionManager::hash_bytes(const std::string& b) {
    uint64_t h = 1469598103934665603ULL; // FNV offset basis
    for (unsigned char c : b) { h ^= c; h *= 1099511628211ULL; }
    return h;
}

std::string VisionManager::cache_get(const std::string& bytes, bool* hit) {
    std::lock_guard<std::mutex> lock(cache_m_);
    if (hit) *hit = false;
    auto it = cache_.find(hash_bytes(bytes));
    if (it == cache_.end()) return std::string();
    if (hit) *hit = true;
    return it->second;
}

void VisionManager::cache_put(const std::string& bytes, const std::string& desc) {
    std::lock_guard<std::mutex> lock(cache_m_);
    uint64_t h = hash_bytes(bytes);
    if (cache_.find(h) != cache_.end()) return;
    int max = cfg_.cache_max > 0 ? cfg_.cache_max : 256;
    cache_[h] = desc;
    cache_order_.push_back(h);
    while (static_cast<int>(cache_order_.size()) > max) {
        cache_.erase(cache_order_.front());
        cache_order_.erase(cache_order_.begin());
    }
}

// ---------------------------------------------------------------------------
// Persistent YOLO worker: spawn `python yolo_desc.py --serve <port>` hidden at
// startup; the ONNX model stays resident so per-image calls are HTTP-fast.
// ---------------------------------------------------------------------------
bool VisionManager::ensure_yolo_server() {
    if (!cfg_.solo_use_yolo || cfg_.solo_python.empty() || cfg_.solo_yolo_script.empty())
        return false;
    std::string health_url = "http://127.0.0.1:" + std::to_string(cfg_.solo_yolo_port) + "/health";
    HttpOptions o; o.timeout_ms = 600;
    HttpResponse r;
    if (HttpClient::get(health_url, o, r, nullptr) && r.ok()) {
        yolo_server_up_.store(true);
        Logger::info(kTag, "yolo worker already running on :" + std::to_string(cfg_.solo_yolo_port));
        return true;
    }
    // Spawn hidden: <python> "tools/yolo_desc.py" --serve <port>
    std::string exe = cfg_.solo_python;
    if (exe.find(' ') != std::string::npos) exe = "\"" + exe + "\"";
    std::string cmdline = exe + " \"" + cfg_.solo_yolo_script + "\" --serve " +
                          std::to_string(cfg_.solo_yolo_port);
    std::vector<char> buf(cmdline.begin(), cmdline.end());
    buf.push_back(0);
    STARTUPINFOA si{}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessA(nullptr, buf.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        Logger::warn(kTag, "yolo worker spawn failed");
        return false;
    }
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    // Poll health for up to ~5s (python + onnx load).
    for (int i = 0; i < 20; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        if (HttpClient::get(health_url, o, r, nullptr) && r.ok()) {
            yolo_server_up_.store(true);
            Logger::info(kTag, "yolo worker ready on :" + std::to_string(cfg_.solo_yolo_port));
            return true;
        }
    }
    Logger::warn(kTag, "yolo worker did not become ready (falling back to one-shot)");
    return false;
}

std::string VisionManager::yolo_http_describe(const std::string& tmp_img, std::string* err) {
    using nlohmann::json;
    json j; j["path"] = tmp_img;
    HttpOptions o; o.timeout_ms = cfg_.solo_proc_timeout_ms;
    HttpResponse r; std::string e;
    std::string url = "http://127.0.0.1:" + std::to_string(cfg_.solo_yolo_port) + "/describe";
    if (!HttpClient::post_json(url, j.dump(), o, r, &e) || !r.ok()) {
        if (err) *err = e.empty() ? "yolo http " + std::to_string(r.status) : e;
        return std::string();
    }
    try {
        json resp = json::parse(r.body);
        return resp.value("desc", std::string());
    } catch (...) { return std::string(); }
}

void VisionManager::worker_loop() {
    Logger::info(kTag, "vision worker started");
    // Spin up the resident YOLO worker (model loaded once; per-image calls are
    // then fast HTTP). Runs inside this worker thread, never blocks the queue.
    ensure_yolo_server();
    while (running_.load()) {
        Job job;
        bool has_job = false;
        {
            std::lock_guard<std::mutex> lock(m_);
            if (!inbox_.empty()) { job = std::move(inbox_.front()); inbox_.erase(inbox_.begin()); has_job = true; }
        }
        if (has_job) {
            // Guards: an empty or absurdly large payload must not take the
            // worker (and every later image) down with it.
            if (job.bytes.empty()) {
                Logger::warn(kTag, "vision skipped: empty image payload");
            } else if (job.bytes.size() > (8ull << 20)) {
                Logger::warn(kTag, "vision skipped: image too large (" +
                                   std::to_string(job.bytes.size()) + " bytes)");
                if (on_result_) on_result_("这张图太大啦，压缩一下再发我？", job.target, job.is_private);
            } else {
                std::string desc;
                std::string err;
                // Per-image exception isolation: a malformed image must never
                // kill the worker thread and silently break all later images.
                try {
                    if (cfg_.solo_semantic_enabled) {
                        // SOLO local semantic understanding (baseline + YOLO objects).
                        local_active_.store(true);
                        desc = solo_recognize(job.bytes, &err);
                        local_active_.store(false);
                    } else if (cfg_.local_yolo_enabled) {
                        local_active_.store(true);
                        desc = yolo_recognize(job.bytes, &err);
                        local_active_.store(false);
                    } else {
                        desc = cloud_recognize(job.bytes, &err);
                    }
                } catch (const std::exception& ex) {
                    local_active_.store(false);
                    desc.clear();
                    err = std::string("exception: ") + ex.what();
                } catch (...) {
                    local_active_.store(false);
                    desc.clear();
                    err = "unknown exception";
                }
                bool ok = !desc.empty();
                last_ok_.store(ok);
                // Replace image with text; the original binary is now dropped.
                job.bytes.clear();   // discard image bytes (low-resource)
                job.bytes.shrink_to_fit();
                if (ok) {
                    if (on_result_) on_result_(desc, job.target, job.is_private);
                } else {
                    // Never leave the user without an answer when recognition
                    // fails: reply with a short fallback instead of silence.
                    Logger::warn(kTag, "vision failed: " + err);
                    if (on_result_) on_result_("这张图我没看清，换个角度或再发一次？",
                                               job.target, job.is_private);
                }
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    Logger::info(kTag, "vision worker stopped");
}

} // namespace nai
