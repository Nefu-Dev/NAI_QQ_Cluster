// ============================================================================
// core.cpp — BotCore
// ============================================================================
#include "core.h"
#include "gui.h"
#include "http.h"
#include "utils.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace nai {

static const char* kTag = "core";

// Temporary startup trace (file-backed, independent of Logger display).
static void dbg_start(const std::string& step) {
    std::ofstream f("logs/debug_start.txt", std::ios::app);
    if (f.is_open()) f << step << "\n";
}

BotCore::BotCore(std::string config_path) : config_path_(std::move(config_path)) {}

BotCore::~BotCore() { stop(); }

// Auto-start the local llama-server with the user's GGUF on bot startup so the
// offline model is genuinely usable. No-op if the server is already reachable
// on the configured port, or if the server/model files are absent.
void BotCore::try_autostart_local_server() {
    dbg_start("autostart: enter");
    Logger::info(kTag, "autostart: begin (enabled=" +
                       std::string(config_.autostart_local_server ? "1" : "0") + ")");
    if (!config_.autostart_local_server) { dbg_start("autostart: disabled"); return; }
    std::string port = config_.local_server_port.empty() ? "8080" : config_.local_server_port;
    std::string base = "http://127.0.0.1:" + port;

    // 1) Already running? Then nothing to do.
    try {
        HttpOptions opt; opt.timeout_ms = 1500;
        HttpResponse r; std::string e;
        if (HttpClient::get(base + "/health", opt, r, &e) && r.ok()) {
            Logger::info(kTag, "local llama-server already running on :" + port);
            dbg_start("autostart: already running");
            return;
        }
        dbg_start("autostart: health down");
    } catch (const std::exception& ex) {
        Logger::warn(kTag, std::string("autostart health probe exception: ") + ex.what());
        dbg_start("autostart: health exception");
    }
    if (config_.local_server_path.empty()) {
        Logger::warn(kTag, "autostart skipped: local_server_path empty");
        return;
    }
    if (!std::filesystem::exists(config_.local_server_path)) {
        Logger::warn(kTag, "autostart skipped: " + config_.local_server_path + " not found");
        return;
    }
    // 2) Pick a model: prefer the configured path if it exists, else the user's
    //    real NAI GGUF.
    std::string model = config_.local_model_path;
    if (!std::filesystem::exists(model)) model = "models/nai.gguf";
    if (!std::filesystem::exists(model)) {
        Logger::warn(kTag, "autostart skipped: no GGUF model found");
        return;
    }

    Logger::info(kTag, "autostart llama-server: " + config_.local_server_path +
                       " model=" + model + " port=" + port);
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa); sa.bInheritHandle = TRUE;
    STARTUPINFOA si{}; si.cb = sizeof(si); si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi{};
    std::string cmdline = "\"" + config_.local_server_path + "\" -m \"" + model +
                          "\" -c 2048 --port " + port + " -ngl 0";
    std::string cmd_buf = cmdline;
    if (!CreateProcessA(nullptr, cmd_buf.data(), nullptr, nullptr, TRUE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        Logger::warn(kTag, "autostart CreateProcess failed");
        return;
    }
    CloseHandle(pi.hThread);

    // 3) Wait for /health (model load can take several seconds).
    bool ready = false;
    for (int i = 0; i < 60; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        HttpOptions opt; opt.timeout_ms = 1500;
        HttpResponse r; std::string e;
        if (HttpClient::get(base + "/health", opt, r, &e) && r.ok()) { ready = true; break; }
        DWORD code = 0;
        if (GetExitCodeProcess(pi.hProcess, &code) && code != STILL_ACTIVE) break;
    }
    CloseHandle(pi.hProcess);
    if (ready) {
        Logger::info(kTag, "local llama-server ready on :" + port +
                           " (offline model usable: " + model + ")");
    } else {
        Logger::warn(kTag, "local llama-server did not become ready within timeout");
    }
}

bool BotCore::load_config(std::string* err) {
    if (!config_.load_from_json(config_path_, err)) return false;
    config_.set_paths(config_path_, config_.cache_file_path_);
    return true;
}

void BotCore::apply_config() {
    if (!pipeline_) return;
    // Push GUI/config values into the pipeline subsystems.
    AppConfig& c = config_;
    pipeline_->session().configure(c.ctx_token_threshold, c.keep_recent_turns,
                                   c.vocab_max_entries, c.phrase_min_freq,
                                   c.phrase_min_len, c.phrase_max_len,
                                   c.phrase_mining_cooldown_sec);
    pipeline_->session().set_persona(c.persona);
    pipeline_->quota().set_limit(c.quota.token_limit);
    pipeline_->tts().set_config(c.tts);
    pipeline_->vision().set_config(c.vision);
    pipeline_->media().set_config(c.media);
    pipeline_->update_llm_config();
    if (qq_) qq_->update_config(c);
    scheduler_.configure(c.daily_reset_enabled, c.daily_reset_hhmm,
                         c.timed_message_enabled, c.timed_min_interval_sec,
                         c.timed_max_interval_sec,
                         c.daily_compress_enabled, c.daily_compress_hhmm,
                         c.diary_enabled, c.diary_hhmm);
}

void BotCore::wire_scheduler() {
    scheduler_.set_callbacks(SchedulerCallbacks{
        // on_daily_reset: clear history+vocab, keep persona, zero quota.
        [this]() {
            pipeline_->session().daily_reset(pipeline_->quota());
            config_.quota.consumed_tokens = 0;
            persist_all();
            Logger::info(kTag, "daily reset executed");
        },
        // on_daily_compress: 00:00 emotion-preserving compression (not reset).
        [this]() { pipeline_->daily_compress(); },
        // on_daily_diary: daily auto-diary (reads dumped context snapshot).
        [this]() { pipeline_->write_diary(); },
        // on_timed_message: let the AI itself compose the check-in (falls back
        // to the local pool when the model is unavailable).
        [this]() { return pipeline_->compose_timed_reply(); },
        // timed_allowed: switch + auto-silence.
        [this]() { return pipeline_->timed_allowed(); },
        // on_send_timed: deliver as A:scheduled.
        [this](const std::string& t) { pipeline_->send_timed(t); },
        // timed_interval: 每排下一次前现算档位（节假日 3-8 分钟 / 平时 30 分钟-4 小时）。
        [this]() { return pipeline_->timed_interval_profile(); }
    });
}

bool BotCore::start(std::string* err) {
    dbg_start("start: enter");
    // 0) Ensure runtime directories exist (logs, cache, tts temp).
    StringUtils::ensure_dir("cache");
    StringUtils::ensure_dir("tts_cache");
    dbg_start("start: dirs done");

    // 0b) Auto-start the local llama-server with the user's GGUF so the
    //     offline model is genuinely usable (no-op if already running).
    try_autostart_local_server();
    dbg_start("start: autostart done");

    // 1) Headless pre-init (no visible window).
    headless_.init(config_.headless, err);
    dbg_start("start: headless done");

    // 2) Create the pipeline and wire outbound seams.
    pipeline_ = std::make_unique<MessagePipeline>(config_);
    dbg_start("start: pipeline ctor done");
    apply_config();
    // AI 改了自己的作息（例如日记时间）之后，把新配置重新推给 scheduler。
    pipeline_->set_on_config_changed([this]() {
        apply_config();
        persist_all();
        Logger::info(kTag, "config changed by AI; scheduler re-applied");
    });
    dbg_start("start: apply_config done");

    // 3) QQ communication layer.
    qq_ = std::make_unique<QQClient>(config_);
    dbg_start("start: qq ctor done");
    qq_->update_config(config_);
    qq_->set_on_message([this](const IncomingMessage& m) {
        // Remember the conversation target so timed messages / random voice
        // always have somewhere to go (fix: default_target was never set).
        pipeline_->set_default_target(m.is_private ? m.sender_id : m.group_id,
                                      m.is_private);
        pipeline_->handle(m);
    });
    pipeline_->set_on_send_text([this](const std::string& target, bool priv, const std::string& t) {
        if (!qq_) return;
        std::string err;
        // A failed push must be visible in the log, otherwise a dead network path
        // looks exactly like a hang (the "reply(text)" line was the last one).
        if (!qq_->send_text(target, priv, t, &err))
            Logger::warn("core", "text send failed: " + err);
        else
            Logger::info("core", "text sent: " + target);
    });
    // Outbound picture seam. It was declared but NEVER wired, which is why every
    // "screenshot taken" reply reached the user with no image attached: the
    // auto-forward branches silently saw an empty std::function.
    pipeline_->set_on_send_media([this](const std::string& target, bool priv,
                                        const std::string& file, const std::string& mime) {
        if (!qq_) return;
        std::string err;
        if (!qq_->send_media(target, priv, file, mime, &err))
            Logger::warn("core", "auto picture send failed: " + err);
        else
            Logger::info("core", "auto picture sent: " + file);
    });
    // Media processed (SOLO) -> QQ media push (sticker / gif / photo re-send).
    pipeline_->media().set_on_media_ready([this](const std::string& target, bool priv,
                                                 const std::string& file, const std::string& mime) {
        if (qq_) qq_->send_media(target, priv, file, mime);
    });
    // TTS audio ready -> QQ voice push (after synthesis completes). The voice
    // goes to the SAME conversation that received the text reply (req.target),
    // falling back to the default target only when the request carried none.
    pipeline_->tts().set_on_audio_ready([this](const std::string& audio,
                                               const std::string& target,
                                               bool priv) {
        if (!qq_) return;
        Logger::info("core", "voice ready -> " + (target.empty() ? pipeline_->default_target()
                                                               : target) + " file=" + audio);
        if (!target.empty()) {
            qq_->send_voice(target, priv, audio);
        } else if (!pipeline_->default_target().empty()) {
            qq_->send_voice(pipeline_->default_target(), pipeline_->default_private(), audio);
        }
    });
    // QQ moment (空间动态) posting seam -> QQClient::send_moment (bridge API).
    pipeline_->set_on_send_moment([this](const std::string& content) {
        std::string err;
        if (!qq_ || !qq_->send_moment(content, &err)) return std::string("ERR:") + err;
        return std::string("动态已发布：") + content.substr(0, 50);
    });

    // 4) Restore session from the binary token cache.
    if (!pipeline_->session().restore(config_.cache_file_path())) {
        Logger::info(kTag, "no cached session to restore; starting fresh");
    }
    dbg_start("start: session restore done");
    pipeline_->session().set_persona(config_.persona);

    // 5) Scheduler (independent thread) + QQ receive loop.
    wire_scheduler();
    scheduler_.configure(config_.daily_reset_enabled, config_.daily_reset_hhmm,
                         config_.timed_message_enabled, config_.timed_min_interval_sec,
                         config_.timed_max_interval_sec,
                         config_.daily_compress_enabled, config_.daily_compress_hhmm,
                         config_.diary_enabled, config_.diary_hhmm);
    scheduler_.start();
    dbg_start("start: scheduler started");
    if (qq_->authorized()) qq_->start_receive();
    else Logger::warn(kTag, "QQ not authorized (set token in config) — receive disabled");
    dbg_start("start: receive started");

    Logger::info(kTag, "bot started");
    return true;
}

void BotCore::run_gui() {
    // GUI callbacks apply live changes back into the running subsystems.
    ControlPanel panel;
    panel.set_config(&config_);
    panel.set_on_config_changed([this]() {
        if (!pipeline_) return;   // not started yet
        apply_config();
        persist_all();
    });
    panel.set_on_manual_reset([this]() {
        if (pipeline_) pipeline_->manual_reset();
        persist_all();
    });
    // Start/Stop the bot from the panel's buttons.
    panel.set_on_start([this](std::string* err) { return start(err); });
    panel.set_on_stop([this]() { stop(); });
    panel.run();
}

void BotCore::persist_all() {
    if (pipeline_) pipeline_->session().persist(config_.cache_file_path());
    config_.save_to_json(config_path_);
}

void BotCore::stop() {
    scheduler_.stop();
    if (qq_) qq_->stop_receive();
    if (pipeline_) {
        pipeline_->session().persist(config_.cache_file_path());
    }
    config_.save_to_json(config_path_);
    headless_.shutdown();
    Logger::info(kTag, "bot stopped");
}

} // namespace nai
