// ============================================================================
// vision.h — VisionManager (image-recognition shunt module)
// ----------------------------------------------------------------------------
// Image messages are shunted as follows:
//   * remote/cloud mode : the raw image binary is submitted to the cloud
//                         vision service; the returned description is used.
//   * local degraded mode: a lightweight offline YOLO inference converts the
//                          image into a text description, which REPLACES the
//                          image and discards the original image binary.
//   * emoji are ALWAYS resolved through the emoji-ID lookup table (EmojiTable)
//     and NEVER go through YOLO inference.
//   * YOLO inference runs on an independent async thread so it never blocks
//     the main message queue.
// ============================================================================
#ifndef NAI_VISION_H
#define NAI_VISION_H

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "config.hpp"

namespace nai {

struct VisionResult {
    std::string description; // text replacing the image
};

class VisionManager {
public:
    VisionManager();
    ~VisionManager();

    void set_config(const VisionConfig& cfg);

    // Shunt an image message (raw binary). Picks cloud or local YOLO mode,
    // runs on an async worker, and invokes on_result with the description.
    // The worker discards the image binary after producing text.
    // target = reply channel (user openid for C2C, group_openid for groups).
    void process_image(std::string image_bytes, std::string target, bool is_private);

    // Emoji never reach here — handled by EmojiTable upstream. This is the
    // only image entry point (normal photos only).
    // Callback: (description, reply_target, is_private).
    void set_on_result(std::function<void(const std::string&, const std::string&, bool)> cb) {
        on_result_ = std::move(cb);
    }

    // Synchronous description for images the bot itself produced (e.g. its own
    // virtual screen capture): reuses the same solo/cloud pipeline, but returns
    // the text directly instead of shunting it into the chat queue.
    std::string describe_bytes(const std::string& image_bytes, std::string* err);

    // Status for the GUI indicator.
    bool last_ok() const { return last_ok_.load(); }
    bool local_yolo_active() const { return local_active_.load(); }

private:
    void worker_loop();
    std::string cloud_recognize(const std::string& image_bytes, std::string* err);
    std::string yolo_recognize(const std::string& image_bytes, std::string* err);
    // SOLO local semantic understanding: baseline (GDI+ stats) + optional YOLO
    // object detection + meme emotion tag.
    std::string solo_recognize(const std::string& image_bytes, std::string* err);
    // SOLO web enrichment: Bing-search the recognized subject and append top
    // hits as online context (best-effort; empty on any failure).
    std::string solo_web_enrich(const std::string& desc);
    // One-shot process capture (run a command and read its stdout).
    static std::string run_capture(const std::string& cmd, const std::string& arg,
                                   int timeout_ms);

    // --- image-description cache (hash -> text) to skip re-recognition ----
    static uint64_t hash_bytes(const std::string& b);
    std::string cache_get(const std::string& bytes, bool* hit);
    void cache_put(const std::string& bytes, const std::string& desc);

    // --- persistent YOLO worker (yolo_desc.py --serve) ---------------------
    // Spawns the python worker hidden at startup (model resident), and POSTs
    // image paths to its local HTTP endpoint. Falls back to one-shot
    // run_capture if the worker is unavailable.
    bool ensure_yolo_server();
    std::string yolo_http_describe(const std::string& tmp_img, std::string* err);

    VisionConfig cfg_;
    std::thread worker_;
    std::atomic<bool> running_{false};
    std::atomic<bool> last_ok_{false};
    std::atomic<bool> local_active_{false};
    // Async result callback: (description, reply_target, is_private).
    std::function<void(const std::string&, const std::string&, bool)> on_result_;

    // Simple inbox guarded by a mutex (image bytes + reply target + private).
    std::mutex m_;
    struct Job { std::string bytes; std::string target; bool is_private; };
    std::vector<Job> inbox_;

    // Cache state (guarded by cache_m_).
    std::mutex cache_m_;
    std::unordered_map<uint64_t, std::string> cache_;
    std::vector<uint64_t> cache_order_;   // FIFO eviction order
    std::atomic<bool> yolo_server_up_{false};
};

} // namespace nai
#endif // NAI_VISION_H
