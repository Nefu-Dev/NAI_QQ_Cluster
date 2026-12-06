// ============================================================================
// config.hpp — AppConfig (single source of truth for all tunable parameters)
// ----------------------------------------------------------------------------
// Aggregates every GUI-configurable parameter of the bot:
//   * persona text        * auto-reply / timed-message switches
//   * daily reset time    * context token threshold / vocab / phrase mining
//   * TTS group           * quota-degradation group
//   * vision group        * headless group        * rate limiting
// Loaded from / persisted to a JSON file. The persona survives daily resets;
// only conversation history + dynamic phrase vocabulary are cleared by the
// scheduler's daily reset.
// ============================================================================
#ifndef NAI_CONFIG_H
#define NAI_CONFIG_H

#include <string>
#include <mutex>

namespace nai {

struct TTSConfig {
    bool   enabled                 = false;
    std::string voice              = "female"; // male|female|young|loli
    double speed                   = 1.0;      // 0.5 .. 2.0
    int    volume                  = 70;       // 0 .. 100
    std::string send_mode          = "text_voice"; // text|voice|text_voice
    bool   audio_cleanup_enabled   = true;
    int    audio_cleanup_hours     = 24;
    std::string backend            = "offline"; // offline|online
    // Which synthesis engine the offline backend should prefer:
    //   "edge"  = ONLINE neural voices (8 distinct zh-CN speakers, needs网络;
    //             falls back to local SAPI automatically when unreachable)
    //   "local" = only the installed System.Speech packs (Huihui / Zira)
    std::string engine             = "edge";
};

struct QuotaConfig {
    long long token_limit          = 1000000;   // user-defined global cap
    long long consumed_tokens      = 0;         // live counter (atomically updated)
};

struct VisionConfig {
    bool   cloud_enabled           = true;
    bool   local_yolo_enabled      = false;
    std::string yolo_model_path    = "models/yolov8n.onnx";
    int    timeout_ms              = 8000;
    // SOLO local image->text semantic understanding (runs fully locally).
    // Baseline (GDI+ pixel stats) always works; YOLO objects + optional VLM
    // server upgrade the description when available.
    bool   solo_semantic_enabled   = true;
    std::string solo_python        = "";  // e.g. "C:\\path\\to\\.venv\\Scripts\\python.exe" (empty = YOLO off)
    std::string solo_yolo_model    = "models/yolov8n.onnx";
    std::string solo_yolo_script   = "tools/yolo_desc.py";
    bool   solo_use_yolo           = true;
    std::string solo_vlm_base      = "http://127.0.0.1:8080";
    int    solo_vlm_timeout_ms     = 30000;
    int    solo_proc_timeout_ms    = 20000;
    // Persistent YOLO worker: yolo_desc.py --serve listens on this local port
    // and keeps the ONNX model loaded, so image understanding is a fast HTTP
    // call instead of spawning a python process per image.
    int    solo_yolo_port          = 9123;
    // Image-description LRU cache (hash -> description) to skip re-recognition
    // of identical images (sticker spam, repeated memes).
    int    cache_max               = 256;
    // SOLO web enrichment: when the local description has a concrete subject
    // (e.g. YOLO classes), Bing-search it and append top hits as online
    // context. Best-effort; recognition never fails when the network is down.
    bool   solo_web_search_enabled = true;
    int    solo_web_search_max_chars = 500;
    int    solo_web_search_timeout_ms = 6000;
};

struct HeadlessConfig {
    bool   auto_enabled            = true;
    int    virtual_width           = 1280;
    int    virtual_height          = 720;
};

struct RateLimitConfig {
    int user_cooldown_ms           = 800;
    int global_per_minute          = 60;
};

// Media message processing (stickers / animated gifs / photos from QQ users).
// The incoming image/gif binary is processed locally by the SOLO graphics
// library and may be re-sent. Source is always a QQ user's media message.
struct MediaConfig {
    bool   enabled                 = true;   // master switch
    bool   auto_reply              = false;  // auto process + re-send on receipt
    std::string process_op         = "resize"; // none|resize|grayscale|flip|watermark
    int    resize_width            = 320;
    std::string watermark_text     = "NAI-BOT";
    std::string out_dir            = "cache/media_out";
    bool   temp_cleanup_enabled    = true;
};

struct AppConfig {
    // --- persona / LLM -------------------------------------------------
    std::string persona            = "";
    // Multi-sentence guidance: the model may answer in several short sentences
    // (no "briefly" constraint that collapsed replies to one line).
    std::string system_prompt_fixed = "You are a helpful desktop assistant. Answer in 2-5 short natural sentences. When the user sends an image description, describe the image content in detail in several sentences.";

    std::string qq_api_base        = "https://api.bot.qq.com";
    std::string qq_app_id;
    std::string qq_app_secret;
    std::string qq_token;
    // QQ moment (空间动态/说说) posting bridge. The official QQ bot API has no
    // Moments endpoint, so the bot POSTs {"content":...} to this endpoint (a
    // local bridge such as a personal-QQ protocol client) to publish moments.
    // Leave empty to disable the feature (the tool then reports it clearly).
    std::string qq_moment_api;
    std::string qq_moment_token;

    std::string deepseek_api_key;
    std::string deepseek_base      = "https://api.deepseek.com/v1/chat/completions";
    std::string deepseek_model     = "deepseek-chat";
    int         deepseek_max_tokens= 800;
    // Startup backend selector ("api" = remote DeepSeek, "local" = local LLM).
    // Quota degradation still overrides to local automatically.
    std::string llm_mode           = "api";
    std::string local_model_path   = "models/llama2-chat-1b.Q4_K_M.gguf";
    // Local AI runtime: an OpenAI-compatible local inference server
    // (llama.cpp `llama-server`, Ollama, etc.) speaking /chat/completions.
    std::string local_llm_base     = "http://127.0.0.1:8080/v1/chat/completions";
    std::string local_llm_model    = "local-model";
    // Auto-start the local llama-server with the user's GGUF on bot startup so
    // the offline model is truly usable (detects a running server first).
    bool        autostart_local_server = true;
    std::string local_server_path  = "";  // e.g. "C:\\path\\to\\llama.cpp\\llama-server.exe" (empty = no autostart)
    std::string local_server_port  = "8080";

    // Desktop MCP: let the AI screenshot/control the local desktop.
    bool        desktop_mcp_enabled = true;
    std::string desktop_capture_dir = "cache";

    // --- auto / scheduled ---------------------------------------------
    bool auto_reply_enabled        = true;
    bool timed_message_enabled     = true;
    // Random timed messages: 10 minutes .. 30 minutes (user spec). GUI adjustable.
    // 这是“平时/API 高峰”档：30 分钟 - 4 小时（默认值在 config/app_config.json 里）。
    int  timed_min_interval_sec    = 600;
    int  timed_max_interval_sec    = 1800;
    // 节假日档：3 分钟 - 8 分钟（更想说话）。是否放假由 HolidayCalendar 自动判断。
    int  timed_holiday_min_interval_sec = 180;
    int  timed_holiday_max_interval_sec = 480;
    bool timed_holiday_enabled     = true;   // 关掉就永远用平时档
    bool timed_weekend_as_holiday  = true;   // 普通周六日也按节假日档（false=只认法定节假日）
    bool timed_monday_as_holiday   = true;   // 周一也按节假日档（调休补班除外；高峰窗内仍走慢档）
    // DeepSeek 官方峰谷定价（2026-08 起）：北京时间周一至周五、
    // 且不是中国法定节假日的 9:00-12:00 与 14:00-18:00 为高峰，其余全为
    // 空闲（含周末与节假日全天）。高峰期间定时消息一律走慢档 30 分钟-4 小时。
    std::string deepseek_peak_ranges = "09:00-12:00,14:00-18:00";
    bool deepseek_peak_weekdays_only = true;  // true=只有周一到周五才可能算高峰
    // 远端调用失败后的降级窗口（模型换本地，不再影响定时档位）。
    int  deepseek_peak_window_sec  = 900;
    int  timed_silence_after_user_sec = 30;

    // --- daily reset ----------------------------------------------------
    bool daily_reset_enabled       = true;
    std::string daily_reset_hhmm   = "03:00";

    // --- daily emotion-preserving compression ---------------------------
    // At 00:00 the conversation is COMPRESSED (not reset): older turns are
    // rolled into an [S:] summary that keeps the emotional state, and the most
    // recent turns stay raw. Persona is always preserved.
    bool daily_compress_enabled    = true;
    std::string daily_compress_hhmm = "00:00";

    // --- web reading (URL -> text into context) --------------------------
    // When a user message contains http(s):// links, the page is fetched and
    // its visible text is appended to the message so the LLM can answer about
    // the link content.
    bool web_fetch_enabled         = true;
    int  web_fetch_timeout_ms      = 8000;
    int  web_max_chars             = 1200;

    // --- browser environment (the AI can browse the web itself) ------------
    // Exposes browser_search / browser_fetch / browser_links / browser_shot /
    // browser_download / browser_read / browser_save to the AI as function-
    // calling tools, plus the zero-token `@browser <tool>` manual commands.
    // browser_shot PNGs are auto-forwarded to the user when the flag is on.
    bool browser_enabled           = true;
    int  browser_fetch_timeout_ms  = 10000;
    int  browser_max_chars         = 3000;
    int  browser_search_max        = 5;
    bool browser_shot_auto_send    = true;

    // --- random voice (every 5-10 replies, one voice clip) -----------------
    // When enabled, the bot delivers ONE synthesized voice clip per random
    // 5..10 normal AI replies (regardless of tts_send_mode; "voice" mode still
    // voices every reply). The voice goes to the SAME conversation that got
    // the text reply.
    bool random_voice_enabled      = true;
    int  random_voice_min_msgs     = 5;
    int  random_voice_max_msgs     = 10;

    // --- dynamic life -------------------------------------------------------
    // Dynamic status: the bot's declared state rotates among a small pool and
    // is injected into the system prompt, so the model reflects it.
    // Dynamic moments: timed autonomous messages draw from a varied template
    // pool instead of one fixed line (persona-conforming, zero LLM tokens).
    bool dynamic_status_enabled    = true;
    int  dynamic_status_interval_min = 20;
    bool dynamic_moment_enabled    = true;

    // --- status (GUI-configurable, injected into the system prompt) ------
    std::string bot_status         = "";

    // --- context persistence to file (feeds the compression pipeline) -----
    // The packed two-line context is dumped to a plain-text file each round,
    // and compressed snapshots (rolled summaries + emotional state) are
    // appended to a history file. This gives the offline compression step a
    // readable snapshot to consume.
    bool   context_dump_enabled    = true;
    std::string context_dump_file  = "cache/context.txt";
    std::string context_history_file = "cache/context_history.txt";

    // --- random voice messages (default ON) -------------------------------
    // Timed random messages are additionally delivered as a synthesized voice
    // clip (local offline TTS backend). Text still goes out per send_mode.
    bool   timed_voice_enabled     = true;

    // --- auto diary (default ON) ------------------------------------------
    // Each day at diary_hhmm the bot reads the dumped context snapshot and
    // writes a daily diary entry (local, zero LLM tokens).
    bool   diary_enabled           = true;
    std::string diary_hhmm         = "23:59";
    std::string diary_file         = "cache/diary.md";

    // --- context compression chain -------------------------------------
    size_t ctx_token_threshold     = 3200;
    size_t keep_recent_turns       = 8;
    size_t vocab_max_entries       = 512;
    int    phrase_min_freq         = 3;
    int    phrase_min_len          = 2;
    int    phrase_max_len          = 5;
    int    phrase_mining_cooldown_sec = 120;

    // --- groups ---------------------------------------------------------
    TTSConfig     tts;
    QuotaConfig   quota;
    VisionConfig  vision;
    HeadlessConfig headless;
    RateLimitConfig rate;
    MediaConfig   media;

    // --- runtime paths -------------------------------------------------------
    std::string cache_file_path_  = "cache/session.bin";
    std::string config_file_path_ = "config/app_config.json";
    const std::string& cache_file_path() const { return cache_file_path_; }
    const std::string& config_file_path() const { return config_file_path_; }
    void set_paths(const std::string& cfg_path, const std::string& cache_path) {
        config_file_path_ = cfg_path; cache_file_path_ = cache_path;
    }

    // --- persistence -----------------------------------------------------
    bool load_from_json(const std::string& path, std::string* err = nullptr);
    bool save_to_json(const std::string& path, std::string* err = nullptr) const;
};

} // namespace nai
#endif // NAI_CONFIG_H
