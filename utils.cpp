// ============================================================================
// utils.cpp — Logger, StringUtils, EmojiTable
// ============================================================================
#include "utils.h"
#include <ctime>
#include <cstring>
#include <array>
#include <filesystem>
#ifdef _WIN32
#include <share.h>   // _SH_DENYNO for shared log access
#include <cstdio>
#include <windows.h>
#include <wincrypt.h>
#endif

namespace nai {

// ---------------------------------------------------------------------------
// Logger
// ---------------------------------------------------------------------------
std::FILE* Logger::file_ = nullptr;
std::mutex Logger::mutex_;
LogLevel   Logger::min_level_ = LogLevel::Info;

bool Logger::init(const std::string& log_file, LogLevel min_level) {
    std::lock_guard<std::mutex> lock(mutex_);
    min_level_ = min_level;
    if (file_) { std::fclose(file_); file_ = nullptr; }
    if (!log_file.empty()) {
        // Ensure the parent directory exists so the log opens on first run.
        auto slash = log_file.find_last_of("/\\");
        if (slash != std::string::npos) {
            StringUtils::ensure_dir(log_file.substr(0, slash));
        }
        // Share the log with other readers: a plain fopen can hold the file in
        // a way that blocks `Get-Content` / tail while the bot runs, which
        // makes live debugging impossible. _SH_DENYNO allows concurrent reads.
#ifdef _WIN32
        file_ = _fsopen(log_file.c_str(), "a", _SH_DENYNO);
#else
        file_ = std::fopen(log_file.c_str(), "a");
#endif
        if (!file_) {
            std::fprintf(stderr, "[Logger] cannot open log file: %s\n", log_file.c_str());
        }
    }
    return true;
}

void Logger::shutdown() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (file_) { std::fclose(file_); file_ = nullptr; }
}

void Logger::set_min_level(LogLevel lv) {
    std::lock_guard<std::mutex> lock(mutex_);
    min_level_ = lv;
}

std::string Logger::level_name(LogLevel lv) {
    switch (lv) {
        case LogLevel::Trace: return "TRACE";
        case LogLevel::Debug: return "DEBUG";
        case LogLevel::Info:  return "INFO ";
        case LogLevel::Warn:  return "WARN ";
        case LogLevel::Error: return "ERROR";
    }
    return "?????";
}

void Logger::log(LogLevel lv, const char* tag, const std::string& msg) {
    if (static_cast<int>(lv) < static_cast<int>(min_level_)) return;
    std::lock_guard<std::mutex> lock(mutex_);
    char ts[32];
    std::time_t now = std::time(nullptr);
    std::tm tm{};
#if defined(_WIN32)
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    std::strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tm);
    std::string line = std::string("[") + ts + "][" + level_name(lv) + "][" + tag + "] " + msg + "\n";
    if (file_) { std::fwrite(line.data(), 1, line.size(), file_); std::fflush(file_); }
    std::fprintf(stderr, "%s", line.c_str());
    std::fflush(stderr);
}

// ---------------------------------------------------------------------------
// StringUtils
// ---------------------------------------------------------------------------
static bool is_ws(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

std::string StringUtils::trim(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && is_ws(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && is_ws(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

std::vector<std::string> StringUtils::split_lines(const std::string& s) {
    std::vector<std::string> out;
    std::string cur;
    cur.reserve(64);
    for (char c : s) {
        if (c == '\n') {
            out.push_back(trim(cur));
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    if (!trim(cur).empty() || !out.empty()) {
        out.push_back(trim(cur));
    }
    return out;
}

bool StringUtils::is_cjk(const std::string& s, size_t i) {
    // 3-byte UTF-8: lead 0xE4..0xE9 covers the CJK Unified block.
    if (i + 2 >= s.size()) return false;
    unsigned char c = static_cast<unsigned char>(s[i]);
    return (c >= 0xE4 && c <= 0xE9);
}

size_t StringUtils::count_cjk(const std::string& s) {
    size_t n = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        if (is_cjk(s, i)) { ++n; i += 2; }
    }
    return n;
}

size_t StringUtils::count_words(const std::string& s) {
    size_t n = 0;
    bool in_word = false;
    for (char c : s) {
        bool w = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                 (c >= '0' && c <= '9') || c == '_';
        if (w && !in_word) { ++n; in_word = true; }
        else if (!w) in_word = false;
    }
    return n;
}

std::string StringUtils::replace_all(std::string s, const std::string& from, const std::string& to) {
    if (from.empty()) return s;
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
    return s;
}

std::string StringUtils::to_lower(std::string s) {
    for (char& c : s) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}

bool StringUtils::starts_with(const std::string& s, const std::string& prefix) {
    return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
}

uint64_t StringUtils::fnv1a(const std::string& s) {
    uint64_t h = 1469598103934665603ULL;
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    return h;
}

bool StringUtils::ensure_dir(const std::string& dir) {
    if (dir.empty()) return false;
    std::error_code ec;
    if (std::filesystem::exists(dir, ec)) return !ec || true;
    std::filesystem::create_directories(dir, ec);
    return !ec;
}

bool StringUtils::run_process(const std::string& exe, const std::string& args,
                              int timeout_ms) {
    // Build the command line as UTF-16; CreateProcessW does not accept UTF-8.
    std::string cmd = "\"" + exe + "\"";
    if (!args.empty()) cmd += " " + args;
    std::wstring wcmd;
    wcmd.resize(cmd.size() + 2);
    {
        int n = MultiByteToWideChar(CP_UTF8, 0, cmd.c_str(), (int)cmd.size(),
                                    wcmd.data(), (int)wcmd.size());
        if (n <= 0) return false;
        wcmd.resize((size_t)n);
    }

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    std::memset(&si, 0, sizeof(si));
    std::memset(&pi, 0, sizeof(pi));
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    if (!CreateProcessW(nullptr, wcmd.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        return false;
    }
    bool ok = false;
    if (WaitForSingleObject(pi.hProcess, (DWORD)timeout_ms) == WAIT_OBJECT_0) {
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        ok = (code == 0);
    } else {
        TerminateProcess(pi.hProcess, 1);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return ok;
}

std::string StringUtils::strip_tool_markup(const std::string& in) {
    std::string s;
    s.reserve(in.size());
    size_t i = 0, n = in.size();
    while (i < n) {
        if (in[i] == '<') {
            size_t j = i + 1;
            bool is_bar = false;
            if (j + 2 < n && static_cast<unsigned char>(in[j]) == 0xEF &&
                static_cast<unsigned char>(in[j + 1]) == 0xBC &&
                static_cast<unsigned char>(in[j + 2]) == 0xBC) {
                is_bar = true;                        // fullwidth '｜' (U+FF5C)
            } else if (j < n && (in[j] == '|' || in[j] == 0xA3)) {
                is_bar = true;                        // ASCII '|' / '£'
            }
            if (is_bar) {
                size_t gt = in.find('>', j);
                if (gt != std::string::npos) {
                    std::string tag = in.substr(i, gt - i);
                    if (tag.find("calls") != std::string::npos) {
                        size_t close = in.find("calls>", gt);
                        if (close != std::string::npos) { i = close + 6; continue; }
                    }
                    i = gt + 1;                       // drop just the marker token
                    continue;
                }
            }
        }
        s.push_back(in[i]);
        ++i;
    }
    // Collapse the blank runs left behind by the removals, then trim.
    std::string out;
    out.reserve(s.size());
    int blank_run = 0;
    for (char c : s) {
        if (c == '\n') {
            if (++blank_run <= 2) out.push_back(c);
        } else {
            blank_run = 0;
            out.push_back(c);
        }
    }
    size_t b = out.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return std::string();
    size_t e = out.find_last_not_of(" \t\r\n");
    return out.substr(b, e - b + 1);
}

std::string StringUtils::base64_encode(const std::string& data) {
    static const char* tbl =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((data.size() + 2) / 3) * 4);
    size_t i = 0;
    while (i + 2 < data.size()) {
        uint32_t n = (static_cast<unsigned char>(data[i]) << 16) |
                     (static_cast<unsigned char>(data[i + 1]) << 8) |
                     static_cast<unsigned char>(data[i + 2]);
        out.push_back(tbl[(n >> 18) & 63]);
        out.push_back(tbl[(n >> 12) & 63]);
        out.push_back(tbl[(n >> 6) & 63]);
        out.push_back(tbl[n & 63]);
        i += 3;
    }
    size_t left = data.size() - i;
    if (left == 1) {
        uint32_t n = static_cast<unsigned char>(data[i]) << 16;
        out.push_back(tbl[(n >> 18) & 63]);
        out.push_back(tbl[(n >> 12) & 63]);
        out.push_back('=');
        out.push_back('=');
    } else if (left == 2) {
        uint32_t n = (static_cast<unsigned char>(data[i]) << 16) |
                     (static_cast<unsigned char>(data[i + 1]) << 8);
        out.push_back(tbl[(n >> 18) & 63]);
        out.push_back(tbl[(n >> 12) & 63]);
        out.push_back(tbl[(n >> 6) & 63]);
        out.push_back('=');
    }
    return out;
}

// CryptoAPI-backed MD5/SHA1: the QQ chunked-upload endpoints register the task
// with the whole-file md5+sha1 and require the md5 of every part.
namespace {
#ifdef _WIN32
std::string hash_hex(const std::string& data, ALG_ID alg, DWORD digest_len) {
    HCRYPTPROV prov = 0;
    HCRYPTHASH hash = 0;
    std::string out;
    if (!CryptAcquireContext(&prov, nullptr, nullptr, PROV_RSA_FULL,
                             CRYPT_VERIFYCONTEXT)) return out;
    if (!CryptCreateHash(prov, alg, 0, 0, &hash)) {
        CryptReleaseContext(prov, 0);
        return out;
    }
    if (!data.empty()) {
        CryptHashData(hash, reinterpret_cast<const BYTE*>(data.data()),
                      static_cast<DWORD>(data.size()), 0);
    }
    BYTE buf[64];
    DWORD n = digest_len;
    if (CryptGetHashParam(hash, HP_HASHVAL, buf, &n, 0)) {
        out.reserve(n * 2);
        char hex[3];
        for (DWORD i = 0; i < n; i++) {
            std::snprintf(hex, sizeof(hex), "%02x", buf[i]);
            out.append(hex, 2);
        }
    }
    CryptDestroyHash(hash);
    CryptReleaseContext(prov, 0);
    return out;
}
#endif
}  // namespace

std::string StringUtils::md5_hex(const std::string& data) {
#ifdef _WIN32
    return hash_hex(data, CALG_MD5, 16);
#else
    return std::string();
#endif
}

std::string StringUtils::sha1_hex(const std::string& data) {
#ifdef _WIN32
    return hash_hex(data, CALG_SHA1, 20);
#else
    return std::string();
#endif
}
// ---------------------------------------------------------------------------
// QQ official face ids -> Chinese descriptions (common subset). The table is
// intentionally static to keep zero allocation; unknown ids return "".
static const std::array<const char*, 260> kFaceNames = {
    "微笑","伤心","大笑","大哭","尴尬","发怒","调皮","呲牙","惊讶","难过",
    "酷","冷汗","抓狂","吐","偷笑","愉快","白眼","傲慢","困","惊恐",
    "流汗","憨笑","悠闲","奋斗","咒骂","疑问","嘘","晕","折磨","衰",
    "骷髅","敲打","再见","擦汗","抠鼻","鼓掌","糗大了","坏笑","左哼哼","右哼哼",
    "哈欠","鄙视","委屈","快哭了","阴险","亲亲","吓","可怜","菜刀","西瓜",
    "啤酒","篮球","乒乓","咖啡","饭","猪头","玫瑰","凋谢","嘴唇","爱心",
    "心碎","蛋糕","闪电","炸弹","刀","足球","瓢虫","便便","月亮","太阳",
    "礼物","拥抱","强","弱","握手","胜利","抱拳","勾引","拳头","差劲",
    "爱你","NO","OK","爱情","飞吻","跳跳","发抖","怄火","转圈","磕头",
    "回头","跳绳","挥手","激动","街舞","献吻","左太极","右太极","双喜","灯",
    "开心","恶心","狂汗","流鼻血","三","超级开心","捂脸","勉强","加好友","马上",
    "语音","等待","目瞪口呆","发烧","挤眼","晕","怒","打哈欠","惊讶","哼哼",
    "抱抱","顶","拜拜","没问题","666","生气","撒娇","冷汗","扛","蛋糕2",
    "鸡蛋","青椒","西红柿","洋葱","大蒜","胡萝卜","香菇","大闸蟹","火锅","披萨",
    "薯条","拉面","咖啡杯","雪糕","冰淇淋","爆米花","棒棒糖","棉花糖","巧克力","啤酒杯",
    "红酒","干杯","奶茶","清茶","甜品","糖葫芦","冰棍","汉堡","意面","寿司",
    "饭团","苹果","香蕉","橙子","葡萄","草莓","樱桃","桃","西瓜2","菠萝",
    "哈密瓜","芒果","椰","榴莲","荔枝","山竹","蓝莓","柠檬","柚子","甘蔗",
    "蘑菇","坚果","面包","饼干","月饼","粽子","汤圆","水饺","包子","油条",
    "豆浆","煎蛋","烤肉","烤鱼","麻辣烫","关东煮","串串","烧烤","小龙虾","生蚝",
    // 220+ — extended common QQ faces (meme-ish descriptions as fallback)
    "色","调皮2","吐舌","笑哭","捂脸2","得意","稳","赞","加油","冲",
    "干杯2","寿司2","面条","包子2","玉米","花生","核桃","板栗","冰棒","麻花",
    "甜甜圈","纸杯蛋糕","慕斯","提拉米苏","芝士","酸奶","布丁","果冻","蛋挞","披萨2",
    "爆笑","笑哭3","猫头","狗头","兔子","熊猫","狐狸","老虎","恐龙","青蛙",
    "睡","困2","发烧2","感冒","头疼","牙疼","腰疼","肩膀酸","眼睛疼","心情好"
};

std::string EmojiTable::lookup(const std::string& face_id) {
    if (face_id.empty()) return std::string();
    // Fast path: numeric ids only.
    long id = 0;
    for (char c : face_id) {
        if (c < '0' || c > '9') return std::string(); // non-numeric -> unknown
        id = id * 10 + (c - '0');
        if (id > 259) return std::string();
    }
    if (id < 0 || static_cast<size_t>(id) >= kFaceNames.size()) return std::string();
    return std::string(kFaceNames[static_cast<size_t>(id)]);
}

bool EmojiTable::convert_face_tokens(std::string& msg) {
    // Replace every "[face:ID]" token with its text description.
    bool changed = false;
    const std::string open = "[face:";
    const std::string close = "]";
    std::string out;
    out.reserve(msg.size());
    size_t pos = 0;
    while (pos < msg.size()) {
        size_t s = msg.find(open, pos);
        if (s == std::string::npos) { out.append(msg, pos, std::string::npos); break; }
        out.append(msg, pos, s - pos);
        size_t e = msg.find(close, s + open.size());
        if (e == std::string::npos) { out.append(msg, s, std::string::npos); break; }
        std::string id = msg.substr(s + open.size(), e - (s + open.size()));
        std::string desc = lookup(id);
        if (!desc.empty()) { out.append(desc); changed = true; }
        else { out.append("[face:").append(id).append("]"); } // preserve unknown token
        pos = e + 1;
    }
    msg = std::move(out);
    return changed;
}

} // namespace nai
