// ============================================================================
// tts.h — TTSBackend / TTSManager (voice synthesis module)
// ----------------------------------------------------------------------------
// Functional requirements (per architecture):
//   * after an AI text reply is produced, the text may be turned into audio
//     and sent; text and voice messages can be sent independently.
//   * backend: offline lightweight TTS first (ESP32-embedded friendly), with
//     an online TTS endpoint as fallback.
//   * all config is exposed on the GUI: master switch, voice (male/female/
//     young/loli), speed 0.5~2.0, volume 0~100, send mode (text|voice|
//     text+voice), audio auto-cleanup switch.
//   * filtering: system-config statements, daily-reset notices and parameter
//     settings text are NOT voiced; only normal chat content is converted.
//   * audio: produces lightweight wav/mp3, memory auto-recycled, temp files
//     periodically cleaned.
//   * runs on an independent async thread; does not block the message flow;
//     QQ push happens only after audio generation completes.
// ============================================================================
#ifndef NAI_TTS_H
#define NAI_TTS_H

#include <atomic>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "config.hpp"

namespace nai {

// ---------------------------------------------------------------------------
// TTSBackend — pluggable synthesis engine
// ---------------------------------------------------------------------------
struct SynthRequest {
    std::string text;
    std::string voice;   // male|female|young|loli
    double      speed;   // 0.5..2.0
    int         volume;  // 0..100
    // Concrete installed voice name ("" = engine default). Set by the tts_style
    // tool so the AI can pick a colour instead of the config's fixed one.
    // Prefix "edge:<short-name>" selects an ONLINE neural voice
    // (e.g. "edge:zh-CN-YunxiNeural"); anything else is a local SAPI pack.
    std::string voice_name;
    // Pitch shift in percent (-50..+50, SSML prosody). Negative = deeper.
    int         pitch_percent = 0;
    std::string out_path; // absolute temp wav path
    std::string target;    // conversation to deliver the voice to ("" = default)
    bool        is_private = true;
};

class TTSBackend {
public:
    virtual ~TTSBackend() = default;
    // Render the request into a wav file at out_path. Returns true on success.
    virtual bool synthesize(const SynthRequest& req, std::string* err) = 0;
};

// Offline lightweight TTS. Ships a minimal WAV renderer (PCM) so the pipeline
// and file handling are fully functional and low-resource. The marked plug-in
// seam is where you attach a real offline engine (espeak-ng / piper / a ROM
// sample table for ESP32). ESP32-friendly: mono 16-bit PCM 22050 Hz.
class OfflineTTS : public TTSBackend {
public:
    bool synthesize(const SynthRequest& req, std::string* err) override;
};

// Online TTS fallback (configurable endpoint). Stub: posts the text to an
// HTTP TTS service and stores the returned bytes as a wav.
class OnlineTTS : public TTSBackend {
public:
    explicit OnlineTTS(std::string endpoint) : endpoint_(std::move(endpoint)) {}
    bool synthesize(const SynthRequest& req, std::string* err) override;
private:
    std::string endpoint_;
};

// ---------------------------------------------------------------------------
// TTSManager — async queue + config + filtering + audio cleanup
// ---------------------------------------------------------------------------
class TTSManager {
public:
    TTSManager();
    ~TTSManager();

    void set_config(const TTSConfig& cfg);

    // Voice styling the AI adjusts on its own (exposed as the tts_style tool).
    // kind accepts either an ONLINE neural voice key (xiaoxiao / xiaoyi /
    // yunxi / yunyang / yunjian / yunxia / xiaobei / xiaoni, or the raw
    // "zh-CN-XxxNeural" name) or a LOCAL pack colour (huihui / female / male /
    // loli / young / zira). Online keys are real distinct speaker models;
    // local ones are the same pack with a pitch shift.
    // rate 0.6..1.6, pitch_percent -50..50, volume 0..100.
    // once=true: style applies to the NEXT clip only, then reverts.
    void set_style(const std::string& kind, double rate, int pitch_percent,
                   int volume, bool once);
    // Human-readable current style (fed back to the model as the tool result).
    std::string style_state() const;
    // Revert to the config's voice.
    void reset_style();

    // Classify a text: returns true if it should be voiced (only normal chat
    // content). System-config / reset / parameter texts are filtered out.
    static bool should_voice(const std::string& text);

    // Asynchronously synthesize `text`; on completion invokes on_audio_ready
    // with the temp wav path AND the delivery target, so the voice lands in
    // the SAME conversation that received the text reply (fix: voices used to
    // go to the global default target). Never blocks the message flow.
    void synthesize_async(const std::string& text,
                           const std::string& target = std::string(),
                           bool is_private = true);

    // Set callback invoked when an audio file is ready for push. Signature:
    // (audio_path, target_id, is_private).
    void set_on_audio_ready(std::function<void(const std::string&,
                                               const std::string&, bool)> cb) {
        on_audio_ready_ = std::move(cb);
    }

    // Which send mode is active.
    const TTSConfig& config() const { return cfg_; }

    // Temp audio directory management.
    void set_temp_dir(const std::string& dir) { temp_dir_ = dir; }

private:
    void worker_loop();
    void cleanup_old_audio();

    TTSConfig cfg_;
    // Live style override layered on top of cfg_ (see set_style). Guarded by m_.
    struct Style {
        bool        active = false;
        bool        once = false;
        std::string voice_name;
        // Online neural voice short name ("" = local pack path).
        std::string edge_voice;
        std::string kind;
        double      rate = 1.0;
        int         pitch = 0;
        int         volume = 100;
    } style_;
    mutable std::mutex m_;
    std::deque<SynthRequest> queue_;
    std::thread worker_;
    std::atomic<bool> running_{false};
    // (audio_path, target_id, is_private) — the voice is delivered to the SAME
    // conversation that received the text reply.
    std::function<void(const std::string&, const std::string&, bool)> on_audio_ready_;
    std::string temp_dir_ = "tts_cache";
};

} // namespace nai
#endif // NAI_TTS_H
