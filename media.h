// ============================================================================
// media.h — MediaManager (sticker / animated-gif / photo handling)
// ----------------------------------------------------------------------------
// Receives QQ users' image/gif media, processes it locally with the SOLO
// graphics library (resize / grayscale / flip / watermark / passthrough), and
// emits the result file so the pipeline can re-send it. Processing runs on an
// independent async worker so it never blocks the main message queue. If the
// image cannot be decoded the job is skipped and logged (no crash).
// The source is ALWAYS a QQ user's media message (per requirement).
// ============================================================================
#ifndef NAI_MEDIA_H
#define NAI_MEDIA_H

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "config.hpp"

namespace nai {

class MediaManager {
public:
    MediaManager();
    ~MediaManager();

    void set_config(const MediaConfig& cfg);

    // A user media message arrived: remember it as the "last media" (so later
    // commands can process it). If auto_reply is on, it is also queued for
    // local processing + re-send.
    void receive(const std::string& image_bytes, const std::string& target,
                 bool is_private);

    // Command-driven: process the most recently received media with an explicit
    // operation ("resize"/"grayscale"/"flip"/"watermark"/"none"). No-op if no
    // media has been received yet.
    void process_command(const std::string& op, const std::string& target,
                         bool is_private);

    // True once a user media message has been received (for command feedback).
    bool has_last() const { return has_last_.load(); }

    // Copy of the most recently received image binary (empty when none). Used
    // by the `@识图` command to re-run recognition on demand.
    std::string last_bytes_copy();

    // Emitted after local processing: (target, is_private, output_file, mime).
    using OnMediaReady = std::function<void(const std::string&, bool,
                                            const std::string&, const std::string&)>;
    void set_on_media_ready(OnMediaReady cb) { on_media_ready_ = std::move(cb); }

    bool last_ok() const { return last_ok_.load(); }

private:
    struct Job {
        std::string bytes;
        std::string target;
        bool is_private = true;
        std::string op;
    };
    void worker_loop();

    MediaConfig cfg_;
    std::thread worker_;
    std::atomic<bool> running_{false};
    std::atomic<bool> last_ok_{false};
    std::atomic<bool> has_last_{false};
    std::mutex m_;
    std::vector<Job> inbox_;
    std::string last_bytes_;
    std::string last_target_;
    bool last_private_ = true;
    OnMediaReady on_media_ready_;
};

} // namespace nai
#endif // NAI_MEDIA_H
