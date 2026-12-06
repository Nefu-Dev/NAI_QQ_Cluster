// ============================================================================
// media.cpp — MediaManager
// ============================================================================
#include "media.h"
#include "solo.h"
#include "utils.h"

#include <ctime>
#include <fstream>

namespace nai {

static const char* kTag = "media";

// Best-effort MIME sniff from a byte prefix.
static std::string sniff_mime(const std::string& b) {
    if (b.size() >= 6 && b.compare(0, 6, "GIF89a") == 0) return "image/gif";
    if (b.size() >= 6 && b.compare(0, 6, "GIF87a") == 0) return "image/gif";
    if (b.size() >= 4 && b[0] == static_cast<char>(0x89) && b[1] == 'P' &&
        b[2] == 'N' && b[3] == 'G') return "image/png";
    if (b.size() >= 3 && static_cast<unsigned char>(b[0]) == 0xFF &&
        static_cast<unsigned char>(b[1]) == 0xD8) return "image/jpeg";
    return "application/octet-stream";
}

static bool write_file(const std::string& path, const std::string& data) {
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return false;
    ofs.write(data.data(), static_cast<std::streamsize>(data.size()));
    return ofs.good();
}

MediaManager::MediaManager() {
    running_.store(true);
    worker_ = std::thread(&MediaManager::worker_loop, this);
}
MediaManager::~MediaManager() {
    running_.store(false);
    if (worker_.joinable()) worker_.join();
}

void MediaManager::set_config(const MediaConfig& cfg) {
    cfg_ = cfg;
}

void MediaManager::receive(const std::string& image_bytes, const std::string& target,
                           bool is_private) {
    // Remember the last image even when media processing is disabled: the
    // `@识图` / re-recognition commands need the bytes, and vision runs on its
    // own path. Only the auto-process + re-send step is gated by config.
    std::lock_guard<std::mutex> lock(m_);
    last_bytes_ = image_bytes;
    last_target_ = target;
    last_private_ = is_private;
    has_last_.store(true);
    if (!cfg_.enabled || !cfg_.auto_reply) return;
    Job j; j.bytes = image_bytes; j.target = target; j.is_private = is_private;
    j.op = cfg_.process_op;
    inbox_.push_back(std::move(j));
}

std::string MediaManager::last_bytes_copy() {
    std::lock_guard<std::mutex> lock(m_);
    return last_bytes_;
}

void MediaManager::process_command(const std::string& op, const std::string& target,
                                   bool is_private) {
    if (!cfg_.enabled || !has_last()) return;
    std::lock_guard<std::mutex> lock(m_);
    Job j; j.bytes = last_bytes_; j.target = target; j.is_private = is_private;
    j.op = op;
    inbox_.push_back(std::move(j));
}

// Apply one operation via the SOLO library. Returns false on failure.
static bool apply_op(SoloImage& img, const std::string& op, const MediaConfig& cfg) {
    std::string e;
    if (op == "resize" || op == "scale") {
        return img.resize(cfg.resize_width, 0, &e);
    }
    if (op == "grayscale" || op == "gray") return img.grayscale(&e);
    if (op == "flip" || op == "fliph") return img.flip_horizontal(&e);
    if (op == "watermark" || op == "wm") {
        return img.watermark(cfg.watermark_text, 4, 4, 14, &e);
    }
    // "none" / unknown -> passthrough (no transformation).
    return true;
}

void MediaManager::worker_loop() {
    Logger::info(kTag, "media worker started");
    while (running_.load()) {
        Job j;
        {
            std::lock_guard<std::mutex> lock(m_);
            if (inbox_.empty()) { j.bytes.clear(); }
            else { j = std::move(inbox_.front()); inbox_.erase(inbox_.begin()); }
        }
        if (j.bytes.empty()) {
            // Low resource: modest poll interval, no busy loop.
            std::this_thread::sleep_for(std::chrono::milliseconds(120));
            continue;
        }
        bool ok = false;
        std::string out_file, mime, err;
        SoloImage img;
        bool decoded = img.load(j.bytes, &err);
        bool transformed = decoded && apply_op(img, j.op, cfg_);
        std::string encoded = transformed ? img.encode(&err) : std::string();
        if (!encoded.empty()) {
            // Persist the processed result (png for static, gif for animated).
            StringUtils::ensure_dir(cfg_.out_dir);
            std::time_t t = std::time(nullptr);
            std::string ext = img.is_animated() ? "gif" : "png";
            mime = img.is_animated() ? "image/gif" : "image/png";
            out_file = cfg_.out_dir + "/media_" + std::to_string(t) + "_" +
                       std::to_string(static_cast<unsigned>(reinterpret_cast<size_t>(&img) & 0xFF)) +
                       "." + ext;
            if (write_file(out_file, encoded)) ok = true;
            else out_file.clear();
        } else if (j.op == "none" || j.op.empty()) {
            // Passthrough: re-send the original bytes as-is (e.g. @media 回发).
            StringUtils::ensure_dir(cfg_.out_dir);
            std::time_t t = std::time(nullptr);
            mime = sniff_mime(j.bytes);
            out_file = cfg_.out_dir + "/media_" + std::to_string(t) + "_pass";
            if (mime == "image/png") out_file += ".png";
            else if (mime == "image/gif") out_file += ".gif";
            else if (mime == "image/jpeg") out_file += ".jpg";
            else out_file += ".bin";
            if (write_file(out_file, j.bytes)) ok = true;
            else out_file.clear();
        }
        last_ok_.store(ok);
        if (ok && on_media_ready_) {
            Logger::info(kTag, "media processed -> " + out_file + " (" + mime + ")");
            on_media_ready_(j.target, j.is_private, out_file, mime);
        } else if (!ok) {
            Logger::warn(kTag, "media processing failed: " + err);
        }
    }
    Logger::info(kTag, "media worker stopped");
}

} // namespace nai
