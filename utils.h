// ============================================================================
// utils.h — Logger, StringUtils, EmojiTable
// ----------------------------------------------------------------------------
// Low-resource, thread-safe utilities shared by every module.
//   Logger   : leveled, thread-safe logging to file + console.
//   StringUtils: UTF-8 aware trimming / line splitting / CJK detection.
//   EmojiTable: QQ face-id -> Chinese text description (the communication
//               layer translates emoji-by-ID to text and NEVER passes image
//               bytes for emoji). Static table, zero runtime allocation.
// ============================================================================
#ifndef NAI_UTILS_H
#define NAI_UTILS_H

#include <string>
#include <vector>
#include <mutex>
#include <cstdio>
#include <cstdint>
#include <functional>

namespace nai {

// ---------------------------------------------------------------------------
// Logger
// ---------------------------------------------------------------------------
enum class LogLevel : int { Trace = 0, Debug, Info, Warn, Error };

class Logger {
public:
    // init once at startup; returns false on fatal open failure (non-fatal if file open fails).
    static bool init(const std::string& log_file, LogLevel min_level = LogLevel::Info);
    static void shutdown();
    static void set_min_level(LogLevel lv);

    static void log(LogLevel lv, const char* tag, const std::string& msg);
    static void trace(const char* tag, const std::string& m) { log(LogLevel::Trace, tag, m); }
    static void debug(const char* tag, const std::string& m) { log(LogLevel::Debug, tag, m); }
    static void info(const char* tag, const std::string& m)  { log(LogLevel::Info,  tag, m); }
    static void warn(const char* tag, const std::string& m)  { log(LogLevel::Warn,  tag, m); }
    static void error(const char* tag, const std::string& m) { log(LogLevel::Error, tag, m); }
private:
    static std::FILE* file_;
    static std::mutex mutex_;
    static LogLevel   min_level_;
    static std::string level_name(LogLevel lv);
};

// ---------------------------------------------------------------------------
// StringUtils — UTF-8 aware helpers
// ---------------------------------------------------------------------------
struct StringUtils {
    // Trim ASCII + common Unicode whitespace on both ends.
    static std::string trim(const std::string& s);
    // Split on '\n' (keeps '\r' trimming per line).
    static std::vector<std::string> split_lines(const std::string& s);
    // True if the byte at index i starts a 3-byte UTF-8 CJK codepoint.
    static bool is_cjk(const std::string& s, size_t i);
    // Count of CJK codepoints in the string.
    static size_t count_cjk(const std::string& s);
    // Count of ASCII words (runs of [A-Za-z0-9_]).
    static size_t count_words(const std::string& s);
    // Replace all occurrences of `from` with `to`.
    static std::string replace_all(std::string s, const std::string& from, const std::string& to);
    // Lower-case copy.
    static std::string to_lower(std::string s);
    // Returns true if the string starts with the given marker.
    static bool starts_with(const std::string& s, const std::string& prefix);
    // Simple stable hash (FNV-1a) used for vocab scoring / cache keys.
    static uint64_t fnv1a(const std::string& s);

    // Create a directory (and parents) if it does not exist. Returns true on
    // success or if it already exists.
    static bool ensure_dir(const std::string& dir);

    // Standard base64 encode (RFC 4648) used for inline image payloads when
    // submitting to a local OpenAI-compatible VLM server.
    static std::string base64_encode(const std::string& data);

    // Lowercase hex MD5 / SHA1 of the given bytes (QQ chunked upload needs
    // both to register the upload task, and MD5 per part).
    static std::string md5_hex(const std::string& data);
    static std::string sha1_hex(const std::string& data);

    // Run a helper executable synchronously with a hidden window and wait for
    // it to exit. Used to invoke the SILK encoder from the voice pipeline.
    // Returns true only when the child exited with code 0 inside the timeout.
    static bool run_process(const std::string& exe, const std::string& args,
                            int timeout_ms = 30000);

    // Remove inline tool-call markup that DeepSeek-family models leak into
    // visible text ("<｜｜ calls> … <｜｜ invoke name=…>"). Never let internal
    // protocol markers reach a chat user. Safe on ordinary text.
    static std::string strip_tool_markup(const std::string& s);
};

// ---------------------------------------------------------------------------
// EmojiTable — QQ face-id lookup (id -> Chinese description)
// ---------------------------------------------------------------------------
class EmojiTable {
public:
    // Return the text description for a QQ face id, or empty if unknown.
    static std::string lookup(const std::string& face_id);

    // Convert a raw message: translate "[face:id]" tokens into text.
    // Example: "hi [face:0]" -> "hi 微笑". Non-face tokens are preserved.
    // Returns (converted, true) if at least one emoji was translated.
    static bool convert_face_tokens(std::string& msg);
};

} // namespace nai
#endif // NAI_UTILS_H
