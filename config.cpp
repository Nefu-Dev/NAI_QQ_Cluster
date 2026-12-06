// ============================================================================
// config.cpp — AppConfig JSON (de)serialization
// ============================================================================
#include "config.hpp"
#include "json_min.h"
#include "utils.h"

#include <fstream>

namespace nai {
using nlohmann::json;

static std::string get_str(const json& j, const char* key, const std::string& dflt) {
    if (j.contains(key) && j.at(key).is_string()) return j.at(key).get<std::string>();
    return dflt;
}
static long long get_i64(const json& j, const char* key, long long dflt) {
    if (j.contains(key) && j.at(key).is_number_integer()) return j.at(key).get<long long>();
    return dflt;
}
static int get_int(const json& j, const char* key, int dflt) {
    if (j.contains(key) && j.at(key).is_number_integer()) return j.at(key).get<int>();
    return dflt;
}
static double get_dbl(const json& j, const char* key, double dflt) {
    if (j.contains(key) && j.at(key).is_number_float()) return j.at(key).get<double>();
    if (j.contains(key) && j.at(key).is_number_integer()) return j.at(key).get<double>();
    return dflt;
}
static bool get_bool(const json& j, const char* key, bool dflt) {
    if (j.contains(key) && j.at(key).is_boolean()) return j.at(key).get<bool>();
    return dflt;
}

bool AppConfig::load_from_json(const std::string& path, std::string* err) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) {
        if (err) *err = "cannot open config file: " + path;
        return false;
    }
    json j;
    try { ifs >> j; } catch (const std::exception& e) {
        if (err) *err = std::string("parse error: ") + e.what();
        return false;
    }

    persona            = get_str(j, "persona", persona);
    system_prompt_fixed= get_str(j, "system_prompt_fixed", system_prompt_fixed);
    qq_api_base        = get_str(j, "qq_api_base", qq_api_base);
    qq_app_id          = get_str(j, "qq_app_id", qq_app_id);
    qq_app_secret      = get_str(j, "qq_app_secret", qq_app_secret);
    qq_token           = get_str(j, "qq_token", qq_token);
    qq_moment_api      = get_str(j, "qq_moment_api", qq_moment_api);
    qq_moment_token    = get_str(j, "qq_moment_token", qq_moment_token);
    deepseek_api_key   = get_str(j, "deepseek_api_key", deepseek_api_key);
    deepseek_base      = get_str(j, "deepseek_base", deepseek_base);
    deepseek_model     = get_str(j, "deepseek_model", deepseek_model);
    deepseek_max_tokens= get_int(j, "deepseek_max_tokens", deepseek_max_tokens);
    llm_mode           = get_str(j, "llm_mode", llm_mode);
    local_model_path   = get_str(j, "local_model_path", local_model_path);
    local_llm_base     = get_str(j, "local_llm_base", local_llm_base);
    local_llm_model    = get_str(j, "local_llm_model", local_llm_model);
    desktop_mcp_enabled= get_bool(j, "desktop_mcp_enabled", desktop_mcp_enabled);
    desktop_capture_dir= get_str(j, "desktop_capture_dir", desktop_capture_dir);

    auto_reply_enabled    = get_bool(j, "auto_reply_enabled", auto_reply_enabled);
    timed_message_enabled = get_bool(j, "timed_message_enabled", timed_message_enabled);
    timed_min_interval_sec= get_int(j, "timed_min_interval_sec", timed_min_interval_sec);
    timed_max_interval_sec= get_int(j, "timed_max_interval_sec", timed_max_interval_sec);
    timed_holiday_min_interval_sec = get_int(j, "timed_holiday_min_interval_sec",
                                             timed_holiday_min_interval_sec);
    timed_holiday_max_interval_sec = get_int(j, "timed_holiday_max_interval_sec",
                                             timed_holiday_max_interval_sec);
    timed_holiday_enabled = get_bool(j, "timed_holiday_enabled", timed_holiday_enabled);
    timed_weekend_as_holiday = get_bool(j, "timed_weekend_as_holiday",
                                        timed_weekend_as_holiday);
    timed_monday_as_holiday = get_bool(j, "timed_monday_as_holiday",
                                       timed_monday_as_holiday);
    deepseek_peak_ranges = get_str(j, "deepseek_peak_ranges", deepseek_peak_ranges);
    deepseek_peak_weekdays_only = get_bool(j, "deepseek_peak_weekdays_only",
                                           deepseek_peak_weekdays_only);
    deepseek_peak_window_sec = get_int(j, "deepseek_peak_window_sec",
                                       deepseek_peak_window_sec);
    timed_silence_after_user_sec = get_int(j, "timed_silence_after_user_sec", timed_silence_after_user_sec);

    daily_reset_enabled  = get_bool(j, "daily_reset_enabled", daily_reset_enabled);
    daily_reset_hhmm     = get_str(j, "daily_reset_hhmm", daily_reset_hhmm);

    daily_compress_enabled = get_bool(j, "daily_compress_enabled", daily_compress_enabled);
    daily_compress_hhmm   = get_str(j, "daily_compress_hhmm", daily_compress_hhmm);

    web_fetch_enabled    = get_bool(j, "web_fetch_enabled", web_fetch_enabled);
    web_fetch_timeout_ms = get_int(j, "web_fetch_timeout_ms", web_fetch_timeout_ms);
    web_max_chars        = get_int(j, "web_max_chars", web_max_chars);

    browser_enabled          = get_bool(j, "browser_enabled", browser_enabled);
    browser_fetch_timeout_ms = get_int(j, "browser_fetch_timeout_ms", browser_fetch_timeout_ms);
    browser_max_chars        = get_int(j, "browser_max_chars", browser_max_chars);
    browser_search_max       = get_int(j, "browser_search_max", browser_search_max);
    browser_shot_auto_send   = get_bool(j, "browser_shot_auto_send", browser_shot_auto_send);

    random_voice_enabled     = get_bool(j, "random_voice_enabled", random_voice_enabled);
    random_voice_min_msgs    = get_int(j, "random_voice_min_msgs", random_voice_min_msgs);
    random_voice_max_msgs    = get_int(j, "random_voice_max_msgs", random_voice_max_msgs);

    dynamic_status_enabled   = get_bool(j, "dynamic_status_enabled", dynamic_status_enabled);
    dynamic_status_interval_min = get_int(j, "dynamic_status_interval_min", dynamic_status_interval_min);
    dynamic_moment_enabled   = get_bool(j, "dynamic_moment_enabled", dynamic_moment_enabled);

    bot_status           = get_str(j, "bot_status", bot_status);

    context_dump_enabled   = get_bool(j, "context_dump_enabled", context_dump_enabled);
    context_dump_file      = get_str(j, "context_dump_file", context_dump_file);
    context_history_file   = get_str(j, "context_history_file", context_history_file);

    timed_voice_enabled    = get_bool(j, "timed_voice_enabled", timed_voice_enabled);
    diary_enabled          = get_bool(j, "diary_enabled", diary_enabled);
    diary_hhmm             = get_str(j, "diary_hhmm", diary_hhmm);
    diary_file             = get_str(j, "diary_file", diary_file);

    ctx_token_threshold  = static_cast<size_t>(get_i64(j, "ctx_token_threshold", static_cast<long long>(ctx_token_threshold)));
    keep_recent_turns    = static_cast<size_t>(get_i64(j, "keep_recent_turns", static_cast<long long>(keep_recent_turns)));
    vocab_max_entries    = static_cast<size_t>(get_i64(j, "vocab_max_entries", static_cast<long long>(vocab_max_entries)));
    phrase_min_freq      = get_int(j, "phrase_min_freq", phrase_min_freq);
    phrase_min_len       = get_int(j, "phrase_min_len", phrase_min_len);
    phrase_max_len       = get_int(j, "phrase_max_len", phrase_max_len);
    phrase_mining_cooldown_sec = get_int(j, "phrase_mining_cooldown_sec", phrase_mining_cooldown_sec);

    tts.enabled          = get_bool(j, "tts_enabled", tts.enabled);
    tts.voice            = get_str(j, "tts_voice", tts.voice);
    tts.speed            = get_dbl(j, "tts_speed", tts.speed);
    tts.volume           = get_int(j, "tts_volume", tts.volume);
    tts.send_mode        = get_str(j, "tts_send_mode", tts.send_mode);
    tts.audio_cleanup_enabled = get_bool(j, "tts_audio_cleanup_enabled", tts.audio_cleanup_enabled);
    tts.audio_cleanup_hours   = get_int(j, "tts_audio_cleanup_hours", tts.audio_cleanup_hours);
    tts.backend          = get_str(j, "tts_backend", tts.backend);
    tts.engine           = get_str(j, "tts_engine", tts.engine);

    quota.token_limit      = get_i64(j, "quota_token_limit", quota.token_limit);
    quota.consumed_tokens  = get_i64(j, "quota_consumed_tokens", quota.consumed_tokens);

    vision.cloud_enabled       = get_bool(j, "vision_cloud_enabled", vision.cloud_enabled);
    vision.local_yolo_enabled  = get_bool(j, "vision_local_yolo_enabled", vision.local_yolo_enabled);
    vision.yolo_model_path     = get_str(j, "yolo_model_path", vision.yolo_model_path);
    vision.timeout_ms          = get_int(j, "vision_timeout_ms", vision.timeout_ms);
    vision.solo_semantic_enabled = get_bool(j, "solo_semantic_enabled", vision.solo_semantic_enabled);
    vision.solo_python         = get_str(j, "solo_python", vision.solo_python);
    vision.solo_yolo_model     = get_str(j, "solo_yolo_model", vision.solo_yolo_model);
    vision.solo_yolo_script    = get_str(j, "solo_yolo_script", vision.solo_yolo_script);
    vision.solo_use_yolo       = get_bool(j, "solo_use_yolo", vision.solo_use_yolo);
    vision.solo_vlm_base       = get_str(j, "solo_vlm_base", vision.solo_vlm_base);
    vision.solo_vlm_timeout_ms = get_int(j, "solo_vlm_timeout_ms", vision.solo_vlm_timeout_ms);
    vision.solo_proc_timeout_ms= get_int(j, "solo_proc_timeout_ms", vision.solo_proc_timeout_ms);
    vision.solo_yolo_port    = get_int(j, "solo_yolo_port", vision.solo_yolo_port);
    vision.cache_max         = get_int(j, "vision_cache_max", vision.cache_max);
    vision.solo_web_search_enabled    = get_bool(j, "solo_web_search_enabled", vision.solo_web_search_enabled);
    vision.solo_web_search_max_chars   = get_int(j, "solo_web_search_max_chars", vision.solo_web_search_max_chars);
    vision.solo_web_search_timeout_ms  = get_int(j, "solo_web_search_timeout_ms", vision.solo_web_search_timeout_ms);

    headless.auto_enabled      = get_bool(j, "headless_auto", headless.auto_enabled);
    headless.virtual_width     = get_int(j, "headless_virtual_width", headless.virtual_width);
    headless.virtual_height    = get_int(j, "headless_virtual_height", headless.virtual_height);

    rate.user_cooldown_ms      = get_int(j, "rate_limit_user_cooldown_ms", rate.user_cooldown_ms);
    rate.global_per_minute     = get_int(j, "rate_limit_global_per_minute", rate.global_per_minute);

    autostart_local_server     = get_bool(j, "autostart_local_server", autostart_local_server);
    local_server_path          = get_str(j, "local_server_path", local_server_path);
    local_server_port          = get_str(j, "local_server_port", local_server_port);

    media.enabled              = get_bool(j, "media_enabled", media.enabled);
    media.auto_reply           = get_bool(j, "media_auto_reply", media.auto_reply);
    media.process_op           = get_str(j, "media_process_op", media.process_op);
    media.resize_width         = get_int(j, "media_resize_width", media.resize_width);
    media.watermark_text       = get_str(j, "media_watermark_text", media.watermark_text);
    media.out_dir              = get_str(j, "media_out_dir", media.out_dir);
    media.temp_cleanup_enabled = get_bool(j, "media_temp_cleanup_enabled", media.temp_cleanup_enabled);

    return true;
}

bool AppConfig::save_to_json(const std::string& path, std::string* err) const {
    json j;
    j["persona"] = persona;
    j["system_prompt_fixed"] = system_prompt_fixed;
    j["qq_api_base"] = qq_api_base;
    j["qq_app_id"] = qq_app_id;
    j["qq_app_secret"] = qq_app_secret;
    j["qq_token"] = qq_token;
    j["qq_moment_api"] = qq_moment_api;
    j["qq_moment_token"] = qq_moment_token;
    j["deepseek_api_key"] = deepseek_api_key;
    j["deepseek_base"] = deepseek_base;
    j["deepseek_model"] = deepseek_model;
    j["deepseek_max_tokens"] = deepseek_max_tokens;
    j["llm_mode"] = llm_mode;
    j["local_model_path"] = local_model_path;
    j["local_llm_base"] = local_llm_base;
    j["local_llm_model"] = local_llm_model;
    j["desktop_mcp_enabled"] = desktop_mcp_enabled;
    j["desktop_capture_dir"] = desktop_capture_dir;

    j["auto_reply_enabled"] = auto_reply_enabled;
    j["timed_message_enabled"] = timed_message_enabled;
    j["timed_min_interval_sec"] = timed_min_interval_sec;
    j["timed_max_interval_sec"] = timed_max_interval_sec;
    j["timed_holiday_min_interval_sec"] = timed_holiday_min_interval_sec;
    j["timed_holiday_max_interval_sec"] = timed_holiday_max_interval_sec;
    j["timed_holiday_enabled"] = timed_holiday_enabled;
    j["timed_weekend_as_holiday"] = timed_weekend_as_holiday;
    j["timed_monday_as_holiday"] = timed_monday_as_holiday;
    j["deepseek_peak_ranges"] = deepseek_peak_ranges;
    j["deepseek_peak_weekdays_only"] = deepseek_peak_weekdays_only;
    j["deepseek_peak_window_sec"] = deepseek_peak_window_sec;
    j["timed_silence_after_user_sec"] = timed_silence_after_user_sec;

    j["daily_reset_enabled"] = daily_reset_enabled;
    j["daily_reset_hhmm"] = daily_reset_hhmm;

    j["daily_compress_enabled"] = daily_compress_enabled;
    j["daily_compress_hhmm"] = daily_compress_hhmm;

    j["web_fetch_enabled"] = web_fetch_enabled;
    j["web_fetch_timeout_ms"] = web_fetch_timeout_ms;
    j["web_max_chars"] = web_max_chars;

    j["browser_enabled"] = browser_enabled;
    j["browser_fetch_timeout_ms"] = browser_fetch_timeout_ms;
    j["browser_max_chars"] = browser_max_chars;
    j["browser_search_max"] = browser_search_max;
    j["browser_shot_auto_send"] = browser_shot_auto_send;

    j["random_voice_enabled"] = random_voice_enabled;
    j["random_voice_min_msgs"] = random_voice_min_msgs;
    j["random_voice_max_msgs"] = random_voice_max_msgs;

    j["dynamic_status_enabled"] = dynamic_status_enabled;
    j["dynamic_status_interval_min"] = dynamic_status_interval_min;
    j["dynamic_moment_enabled"] = dynamic_moment_enabled;

    j["bot_status"] = bot_status;

    j["context_dump_enabled"] = context_dump_enabled;
    j["context_dump_file"] = context_dump_file;
    j["context_history_file"] = context_history_file;

    j["timed_voice_enabled"] = timed_voice_enabled;
    j["diary_enabled"] = diary_enabled;
    j["diary_hhmm"] = diary_hhmm;
    j["diary_file"] = diary_file;

    j["ctx_token_threshold"] = static_cast<long long>(ctx_token_threshold);
    j["keep_recent_turns"] = static_cast<long long>(keep_recent_turns);
    j["vocab_max_entries"] = static_cast<long long>(vocab_max_entries);
    j["phrase_min_freq"] = phrase_min_freq;
    j["phrase_min_len"] = phrase_min_len;
    j["phrase_max_len"] = phrase_max_len;
    j["phrase_mining_cooldown_sec"] = phrase_mining_cooldown_sec;

    j["tts_enabled"] = tts.enabled;
    j["tts_voice"] = tts.voice;
    j["tts_speed"] = tts.speed;
    j["tts_volume"] = tts.volume;
    j["tts_send_mode"] = tts.send_mode;
    j["tts_audio_cleanup_enabled"] = tts.audio_cleanup_enabled;
    j["tts_audio_cleanup_hours"] = tts.audio_cleanup_hours;
    j["tts_backend"] = tts.backend;
    j["tts_engine"] = tts.engine;

    j["quota_token_limit"] = quota.token_limit;
    j["quota_consumed_tokens"] = quota.consumed_tokens;

    j["vision_cloud_enabled"] = vision.cloud_enabled;
    j["vision_local_yolo_enabled"] = vision.local_yolo_enabled;
    j["yolo_model_path"] = vision.yolo_model_path;
    j["vision_timeout_ms"] = vision.timeout_ms;
    j["solo_semantic_enabled"] = vision.solo_semantic_enabled;
    j["solo_python"] = vision.solo_python;
    j["solo_yolo_model"] = vision.solo_yolo_model;
    j["solo_yolo_script"] = vision.solo_yolo_script;
    j["solo_use_yolo"] = vision.solo_use_yolo;
    j["solo_vlm_base"] = vision.solo_vlm_base;
    j["solo_vlm_timeout_ms"] = vision.solo_vlm_timeout_ms;
    j["solo_proc_timeout_ms"] = vision.solo_proc_timeout_ms;
    j["solo_yolo_port"] = vision.solo_yolo_port;
    j["vision_cache_max"] = vision.cache_max;
    j["solo_web_search_enabled"] = vision.solo_web_search_enabled;
    j["solo_web_search_max_chars"] = vision.solo_web_search_max_chars;
    j["solo_web_search_timeout_ms"] = vision.solo_web_search_timeout_ms;

    j["headless_auto"] = headless.auto_enabled;
    j["headless_virtual_width"] = headless.virtual_width;
    j["headless_virtual_height"] = headless.virtual_height;

    j["rate_limit_user_cooldown_ms"] = rate.user_cooldown_ms;
    j["rate_limit_global_per_minute"] = rate.global_per_minute;

    j["autostart_local_server"] = autostart_local_server;
    j["local_server_path"] = local_server_path;
    j["local_server_port"] = local_server_port;

    j["media_enabled"] = media.enabled;
    j["media_auto_reply"] = media.auto_reply;
    j["media_process_op"] = media.process_op;
    j["media_resize_width"] = media.resize_width;
    j["media_watermark_text"] = media.watermark_text;
    j["media_out_dir"] = media.out_dir;
    j["media_temp_cleanup_enabled"] = media.temp_cleanup_enabled;

    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) { if (err) *err = "cannot write config: " + path; return false; }
    ofs << j.dump(2);
    return true;
}

} // namespace nai
