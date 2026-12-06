// ============================================================================
// qq.cpp — QQClient
// ============================================================================
#include "qq.h"
#include "http.h"
#include "json_min.h"
#include "utils.h"
#include "ws.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iterator>

namespace nai {

using nlohmann::json;

static const char* kTag = "qq";

QQClient::QQClient(const AppConfig& cfg) { update_config(cfg); }

void QQClient::update_config(const AppConfig& cfg) {
    api_base_   = cfg.qq_api_base;
    app_id_     = cfg.qq_app_id;
    app_secret_ = cfg.qq_app_secret;
    token_      = cfg.qq_token;
    moment_api_ = cfg.qq_moment_api;
    moment_token_ = cfg.qq_moment_token;
}

// Official QQ bot apps authenticate with AppID + AppSecret (no static token).
// We exchange them for a short-lived access_token once per ~2h via the current
// official endpoint on https://api.bot.qq.com.
bool QQClient::ensure_access_token() {
    int64_t now = static_cast<int64_t>(std::chrono::duration_cast<std::chrono::seconds>(
                    std::chrono::system_clock::now().time_since_epoch()).count());
    if (!token_.empty() && now < token_expire_ts_) return true;   // cached & valid
    if (app_id_.empty() || app_secret_.empty()) {
        Logger::warn(kTag, "ensure_access_token: AppID/AppSecret missing");
        return false;
    }
    json body;
    body["appId"] = app_id_;
    body["clientSecret"] = app_secret_;
    HttpOptions opt; opt.timeout_ms = 10000;
    HttpResponse resp; std::string e;
    // Official endpoint: https://api.bot.qq.com/app/getAppAccessToken
    std::string url = "https://api.bot.qq.com/app/getAppAccessToken";
    if (!HttpClient::post_json(url, body.dump(), opt, resp, &e) || !resp.ok()) {
        Logger::warn(kTag, "token request failed: " + e + " (http " + std::to_string(resp.status) + ")");
        return false;
    }
    try {
        json r = json::parse(resp.body);
        std::string at = r.value("access_token", std::string());
        if (at.empty()) {
            // Surface the platform's own verdict (e.g. code 100016 "appid or
            // secret invalid") so credential problems are diagnosable from the
            // log instead of looking like a silent empty response.
            Logger::warn(kTag, "no access_token in response: " + resp.body.substr(0, 200));
            return false;
        }
        token_ = at;
        token_expire_ts_ = now + r.value("expires_in", 7200LL) - 60;  // 60s safety margin
        Logger::info(kTag, "access_token acquired via AppID+AppSecret");
        return true;
    } catch (const std::exception& ex) {
        Logger::warn(kTag, std::string("token parse: ") + ex.what());
        return false;
    }
}

bool QQClient::authed_post(const std::string& path, const std::string& body_json,
                           HttpResponse& out, std::string* err) {
    std::string last_err;
    for (int attempt = 0; attempt < 2; attempt++) {
        if (!ensure_access_token()) {
            if (err) *err = "QQ client not authorized (set AppID/AppSecret)";
            return false;
        }
        HttpOptions opt;
        opt.bearer_token = token_;
        opt.auth_scheme = "QQBot";
        opt.timeout_ms = 15000;
        std::string e;
        bool got = HttpClient::post_json(api_base_ + path, body_json, opt, out, &e);
        if (got && out.ok()) return true;

        // A cached token can be invalidated at any time (the platform also
        // revokes it when another process asks for a fresh one). Retry exactly
        // once with a new token instead of dropping the message on the floor —
        // this is what made the bot look "stuck": every send returned 401 and
        // nothing was ever delivered.
        bool auth_fail = out.status == 401 ||
                         out.body.find("11244") != std::string::npos ||
                         out.body.find("40011027") != std::string::npos;
        last_err = e + " (http " + std::to_string(out.status) + ")";
        if (attempt == 0 && auth_fail) {
            Logger::warn(kTag, "access token rejected on " + path + ", refreshing");
            token_.clear();
            token_expire_ts_ = 0;
            continue;
        }
        break;
    }
    if (err) *err = "QQ request failed: " + last_err + " " + out.body.substr(0, 160);
    return false;
}

bool QQClient::send_text(const std::string& target_id, bool is_private,
                         const std::string& text, std::string* err) {
    // Emoji already converted upstream; we send the plain text content.
    json body;
    body["msg_type"] = 0;             // text
    body["content"] = text;
    body["msg_seq"] = 1;

    std::string path = is_private
        ? "/v2/users/" + target_id + "/messages"
        : "/v2/groups/" + target_id + "/messages";
    HttpResponse resp;
    std::string e;
    if (!authed_post(path, body.dump(), resp, &e)) {
        if (err) *err = e;
        Logger::warn(kTag, "send_text failed: " + e);
        return false;
    }
    return true;
}

// file_type for the official media upload: 1=image 2=video 3=voice 4=file.
static std::string qq_file_type(const std::string& mime) {
    if (mime.find("image") != std::string::npos) return "1";
    if (mime.find("video") != std::string::npos) return "2";
    if (mime.find("audio") != std::string::npos || mime.find("wav") != std::string::npos ||
        mime.find("mp3") != std::string::npos || mime.find("silk") != std::string::npos)
        return "3";
    return "4";
}

// 1) Official media upload (素材上传): JSON with file_type + srv_send_msg +
//    file_data (base64). The platform does NOT accept a multipart upload here —
//    it answers `{"code":40093007,"message":"富媒体文件下载失败"}` because with no
//    `url`/`file_data` it has nothing to fetch. Returns file_info.
bool QQClient::upload_media(const std::string& target_id, bool is_private,
                            const std::string& file_type, const std::string& file_name,
                            const std::string& mime, const std::string& bytes,
                            std::string* file_info, std::string* err, bool srv_send_msg) {
    if (bytes.empty()) {
        if (err) *err = "QQ upload: empty payload";
        return false;
    }
    std::string path = is_private
        ? "/v2/users/" + target_id + "/files"
        : "/v2/groups/" + target_id + "/files";
    HttpResponse resp;
    std::string e;
    json body;
    int ft = 4;
    try { ft = std::stoi(file_type); } catch (...) { ft = 4; }
    body["file_type"] = ft;
    body["srv_send_msg"] = srv_send_msg;
    body["file_data"] = StringUtils::base64_encode(bytes);
    if (ft == 4 && !file_name.empty()) body["file_name"] = file_name;
    (void)mime;   // not part of the official payload
    if (!authed_post(path, body.dump(), resp, &e)) {
        if (err) *err = "QQ upload failed: " + e;
        Logger::warn(kTag, "media upload failed: " + e);
        return false;
    }
    try {
        json r = json::parse(resp.body);
        std::string fi = r.value("file_info", std::string());
        if (fi.empty()) {
            if (err) *err = "QQ upload: empty file_info in response";
            Logger::warn(kTag, "media upload: empty file_info; body=" + resp.body.substr(0, 200));
            return false;
        }
        *file_info = fi;
        return true;
    } catch (const std::exception& ex) {
        if (err) *err = std::string("QQ upload parse: ") + ex.what();
        return false;
    }
}

// 2) Official media message send (msg_type=7) with the uploaded file_info.
bool QQClient::send_media_msg(const std::string& target_id, bool is_private,
                              const std::string& file_info, std::string* err) {
    json body;
    body["msg_type"] = 7;          // media
    body["content"] = "";
    // msg_seq must keep moving: the platform de-duplicates repeated sends that
    // carry the same (target, msg_seq), and a frozen value made every later
    // media push replay the very first successful one.
    static std::atomic<int> seq_counter{1};
    body["msg_seq"] = seq_counter.fetch_add(1);
    // The platform wants an OBJECT here (`"media": {"file_info": "..."}`); a bare
    // string makes the request fail with http 500 and an empty body.
    body["media"] = json::object();
    body["media"]["file_info"] = file_info;
    std::string path = is_private
        ? "/v2/users/" + target_id + "/messages"
        : "/v2/groups/" + target_id + "/messages";
    HttpResponse resp;
    std::string e;
    if (!authed_post(path, body.dump(), resp, &e)) {
        if (err) *err = e;
        Logger::warn(kTag, "media message send failed: " + e);
        return false;
    }
    // Success used to be silent, which made "uploaded but then nothing" look
    // exactly like a wedged send. Always leave a receipt.
    Logger::info(kTag, "media message sent (msg_type=7, seq=" +
                           std::to_string(body["msg_seq"].get<int>()) + ", http=" +
                           std::to_string(resp.status) + ") -> " + target_id);
    return true;
}

// Chunked ("presigned part") upload — the flow the platform itself calls
// RECOMMENDED. Whole-file upload with `file_data` is what we used before and
// what the client kept replacing with a canned audio clip, so voice now goes
// through this path: upload_prepare -> PUT each part -> upload_part_finish ->
// merge via /files with upload_id.
bool QQClient::upload_media_chunked(const std::string& target_id, bool is_private,
                                    int file_type, const std::string& file_name,
                                    const std::string& bytes,
                                    std::string* file_info, std::string* err) {
    std::string base = is_private ? "/v2/users/" + target_id
                                  : "/v2/groups/" + target_id;
    HttpOptions opt;          // presigned PUTs carry no bot token
    opt.auth_scheme = "QQBot";
    opt.timeout_ms = 30000;

    // 1) prepare ---------------------------------------------------------
    json body;
    body["file_type"] = file_type;
    body["file_size"] = static_cast<long long>(bytes.size());
    body["file_name"] = file_name;
    body["md5"] = StringUtils::md5_hex(bytes);
    body["sha1"] = StringUtils::sha1_hex(bytes);
    const size_t kHead = 10002432;
    body["md5_10m"] = StringUtils::md5_hex(
        bytes.size() > kHead ? bytes.substr(0, kHead) : bytes);
    HttpResponse resp;
    std::string e;
    if (!authed_post(base + "/upload_prepare", body.dump(), resp, &e)) {
        if (err) *err = "upload_prepare failed: " + e;
        Logger::warn(kTag, "upload_prepare failed: " + e);
        return false;
    }
    json prep;
    try { prep = json::parse(resp.body); } catch (...) {
        if (err) *err = "upload_prepare bad json: " + resp.body.substr(0, 200);
        return false;
    }
    std::string upload_id = prep.value("upload_id", std::string());
    if (upload_id.empty()) {
        if (err) *err = "upload_prepare returned no upload_id: " + resp.body.substr(0, 200);
        return false;
    }
    // `block_size` arrives as a string ("15428"), and each part carries its own
    // 1-based `index` plus `presigned_url`.
    long long block_size = prep.value("block_size", static_cast<long long>(0));
    if (block_size <= 0) {
        try { block_size = std::stoll(prep.value("block_size", std::string("0"))); } catch (...) {}
    }

    // 2) collect parts ----------------------------------------------------
    struct PartRef { long long index; std::string url; };
    std::vector<PartRef> parts;
    for (const char* key : {"parts", "urls", "part_urls", "upload_urls",
                            "presigned_urls", "upload_parts"}) {
        if (!prep.contains(key) || !prep[key].is_array()) continue;
        const json& arr = prep[key];
        parts.clear();
        for (size_t i = 0; i < arr.size(); i++) {
            const json& item = arr[i];
            std::string u;
            long long idx = static_cast<long long>(i + 1);
            if (item.is_object()) {
                u = item.value("presigned_url", std::string());
                if (u.empty()) u = item.value("url", std::string());
                long long raw = item.value("index", static_cast<long long>(0));
                if (raw > 0) idx = raw;
                else {
                    try { idx = std::stoll(item.value("index", std::string("0"))); } catch (...) { idx = static_cast<long long>(i + 1); }
                }
            } else {
                u = item.get<std::string>();
            }
            if (!u.empty()) parts.push_back(PartRef{idx, u});
        }
        if (!parts.empty()) break;
    }
    if (parts.empty()) {
        if (err) *err = "upload_prepare returned no part urls: " + resp.body.substr(0, 240);
        Logger::warn(kTag, "upload_prepare part urls missing: " + resp.body.substr(0, 240));
        return false;
    }
    if (block_size <= 0)
        block_size = static_cast<long long>((bytes.size() + parts.size() - 1) / parts.size());

    // 3) PUT each part, then announce it ---------------------------------
    for (size_t i = 0; i < parts.size(); i++) {
        size_t off = static_cast<size_t>(block_size) * i;
        if (off >= bytes.size()) break;
        size_t len = static_cast<size_t>(block_size);
        if (off + len > bytes.size()) len = bytes.size() - off;
        std::string part = bytes.substr(off, len);
        HttpResponse put;
        std::string pe;
        if (!HttpClient::put_bytes(parts[i].url, "application/octet-stream", part, opt, put, &pe)
            || !put.ok()) {
            if (err) *err = "part " + std::to_string(i) + " PUT failed: " + pe +
                            " (http " + std::to_string(put.status) + ")";
            Logger::warn(kTag, *err);
            return false;
        }
        // The service may count parts from either 1 (as upload_prepare reports)
        // or 0 (as the SDKs document); try the reported index, then the other.
        bool finished = false;
        std::string last_body;
        for (int attempt = 0; attempt < 2 && !finished; attempt++) {
            json fin;
            fin["upload_id"] = upload_id;
            fin["part_index"] = attempt == 0 ? parts[i].index
                                             : (parts[i].index - 1);
            fin["block_size"] = static_cast<long long>(len);
            fin["md5"] = StringUtils::md5_hex(part);
            HttpResponse fresp;
            if (authed_post(base + "/upload_part_finish", fin.dump(), fresp, &pe)) {
                finished = true;
            } else {
                last_body = pe;
            }
        }
        if (!finished) {
            if (err) *err = "upload_part_finish " + std::to_string(i) + " failed: " + last_body;
            Logger::warn(kTag, "upload_part_finish failed: " + last_body);
            return false;
        }
    }
    Logger::info(kTag, "chunked upload parts ok (" + std::to_string(parts.size()) +
                           " x " + std::to_string(block_size) + ")");

    // 4) merge -> file_info ----------------------------------------------
    json merge;
    merge["file_type"] = file_type;
    merge["file_name"] = file_name;
    merge["upload_id"] = upload_id;
    merge["srv_send_msg"] = false;
    HttpResponse mresp;
    if (!authed_post(base + "/files", merge.dump(), mresp, &e)) {
        if (err) *err = "chunked merge failed: " + e;
        Logger::warn(kTag, "chunked merge failed: " + e);
        return false;
    }
    std::string fi;
    try { fi = json::parse(mresp.body).value("file_info", std::string()); } catch (...) {}
    if (fi.empty()) {
        if (err) *err = "chunked merge returned no file_info: " + mresp.body.substr(0, 200);
        return false;
    }
    if (file_info) *file_info = fi;
    return true;
}

// The SILK encoder is told "the input is 16 kHz", and the platform plays the
// encoded frames back at that timebase. System.Speech writes 22.05 kHz WAVs by
// default, and SAPI can write anything the voice declares — feeding a 22.05 kHz
// PCM stream to a 16 kHz encoder makes playback 1.38x slow and detuned, which is
// heard as slurred gibberish instead of speech. Normalise every WAV to
// 16 kHz / 16-bit / mono before encoding.
static std::string normalize_wav_16k(const std::string& in_path) {
    std::ifstream ifs(in_path, std::ios::binary);
    if (!ifs.is_open()) return std::string();
    std::string b((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    if (b.size() < 44 || b.compare(0, 4, "RIFF") != 0) return std::string();

    uint16_t ch = 0, bits = 0;
    uint32_t rate = 0;
    size_t data_off = 0, data_len = 0;
    size_t p = 12;
    while (p + 8 <= b.size()) {
        std::string id = b.substr(p, 4);
        uint32_t sz = 0;
        std::memcpy(&sz, b.data() + p + 4, 4);
        size_t body = p + 8;
        if (id == "fmt " && body + 16 <= b.size()) {
            std::memcpy(&ch, b.data() + body + 2, 2);
            std::memcpy(&rate, b.data() + body + 4, 4);
            std::memcpy(&bits, b.data() + body + 14, 2);
        } else if (id == "data") {
            data_off = body;
            data_len = std::min<size_t>(sz, b.size() - body);
        }
        p = body + sz + (sz & 1);
    }
    if (!data_off || !ch || bits != 16 || !rate) return std::string();

    // Mix to mono first (average channels) so the rate change is one dimension.
    size_t frames = data_len / (2 * ch);
    std::string mono;
    mono.resize(frames * 2);
    const int16_t* src = reinterpret_cast<const int16_t*>(b.data() + data_off);
    for (size_t i = 0; i < frames; ++i) {
        int acc = 0;
        for (uint16_t c = 0; c < ch; ++c) acc += src[i * ch + c];
        int16_t s = static_cast<int16_t>(acc / static_cast<int>(ch));
        std::memcpy(&mono[i * 2], &s, 2);
    }
    if (rate == 16000 && ch == 1) {
        // Already the encoder's native format: no copy, no resampling artefact.
        return std::string();
    }

    double step = static_cast<double>(rate) / 16000.0;
    size_t out_frames = static_cast<size_t>(frames / step);
    if (out_frames < 8) return std::string();
    std::string out;
    out.resize(out_frames * 2);
    for (size_t i = 0; i < out_frames; ++i) {
        double sp = i * step;
        size_t i0 = static_cast<size_t>(sp);
        size_t i1 = std::min(i0 + 1, frames - 1);
        double f = sp - static_cast<double>(i0);
        int16_t s0 = 0, s1 = 0;
        std::memcpy(&s0, mono.data() + i0 * 2, 2);
        std::memcpy(&s1, mono.data() + i1 * 2, 2);
        int16_t s = static_cast<int16_t>(s0 + (s1 - s0) * f);
        std::memcpy(&out[i * 2], &s, 2);
    }

    std::string out_path = in_path + ".16k.wav";
    std::ofstream ofs(out_path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return std::string();
    uint32_t data_size = static_cast<uint32_t>(out.size());
    uint32_t riff_size = 36 + data_size;
    uint16_t fmt = 1, nch = 1, block = 2, align_bits = 16;
    uint32_t sr = 16000;
    uint32_t byte_rate = sr * 2;
    ofs.write("RIFF", 4);
    ofs.write(reinterpret_cast<const char*>(&riff_size), 4);
    ofs.write("WAVEfmt ", 8);
    uint32_t fmt_size = 16;
    ofs.write(reinterpret_cast<const char*>(&fmt_size), 4);
    ofs.write(reinterpret_cast<const char*>(&fmt), 2);
    ofs.write(reinterpret_cast<const char*>(&nch), 2);
    ofs.write(reinterpret_cast<const char*>(&sr), 4);
    ofs.write(reinterpret_cast<const char*>(&byte_rate), 4);
    ofs.write(reinterpret_cast<const char*>(&block), 2);
    ofs.write(reinterpret_cast<const char*>(&align_bits), 2);
    ofs.write("data", 4);
    ofs.write(reinterpret_cast<const char*>(&data_size), 4);
    ofs.write(out.data(), static_cast<std::streamsize>(out.size()));
    ofs.close();
    Logger::info(kTag, "voice wav normalised to 16k mono (" + std::to_string(rate) + "Hz/" +
                           std::to_string(ch) + "ch -> 16000Hz/1ch) from " + in_path);
    return out_path;
}

bool QQClient::send_voice(const std::string& target_id, bool is_private,
                          const std::string& audio_file, std::string* err) {
    // Read the audio file as bytes and run the official two-step media flow.
    std::ifstream ifs(audio_file, std::ios::binary);
    if (!ifs.is_open()) { if (err) *err = "cannot open audio file: " + audio_file; return false; }
    std::string bytes((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    if (bytes.empty()) { if (err) *err = "empty audio file: " + audio_file; return false; }

    std::string name = audio_file;
    size_t sl = name.find_last_of("/\\");
    if (sl != std::string::npos) name = name.substr(sl + 1);
    if (name.empty()) name = "voice.silk";
    std::string lower = name;
    for (auto& c : lower) c = static_cast<char>(::tolower(c));

    // The platform plays raw WAV voice bubbles back as garbled audio. Only a
    // 16 kHz Tencent-warpped SILK renders as real speech, so transcode first.
    // Any failure below falls back to the original file so the voice is never
    // silently dropped.
    if (lower.size() > 4 && lower.compare(lower.size() - 4, 4, ".wav") == 0) {
        std::string enc = "logs\\silk_enc.exe";
        auto file_exists = [](const std::string& p) {
            std::ifstream probe(p, std::ios::binary);
            return probe.good();
        };
        if (!file_exists(enc)) enc = "silk_enc.exe";
        if (file_exists(enc)) {
            // 16 kHz mono input is a hard requirement of the encoder contract
            // (see normalize_wav_16k). Feed it a normalised copy, never the
            // raw TTS output.
            std::string feed = normalize_wav_16k(audio_file);
            if (feed.empty()) feed = audio_file;
            std::string silk = audio_file.substr(0, audio_file.size() - 4) + ".16k.silk";
            std::string args = "\"" + feed + "\" \"" + silk + "\" 1 16000";
            if (StringUtils::run_process(enc, args, 30000)) {
                std::ifstream sf(silk, std::ios::binary);
                std::string sbytes((std::istreambuf_iterator<char>(sf)),
                                   std::istreambuf_iterator<char>());
                if (!sbytes.empty() && sbytes.size() > 100) {
                    bytes.swap(sbytes);
                    name = name.substr(0, name.size() - 4) + ".silk";
                    lower = name;
                    Logger::info(kTag, "voice transcoded to 16k silk (" +
                                           std::to_string(bytes.size()) + " bytes) from " +
                                           audio_file);
                }
            } else {
                Logger::warn(kTag, "silk transcode failed, sending wav as-is: " + audio_file);
            }
        }
    }

    std::string mime = "audio/silk";
    if (lower.size() > 4 && lower.compare(lower.size() - 4, 4, ".wav") == 0) mime = "audio/wav";
    else if (lower.size() > 4 && lower.compare(lower.size() - 4, 4, ".mp3") == 0) mime = "audio/mpeg";
    else if (lower.size() > 4 && lower.compare(lower.size() - 4, 4, ".flac") == 0) mime = "audio/flac";

    std::string file_info;
    std::string chunk_err;
    bool ok = upload_media_chunked(target_id, is_private, 3, name, bytes, &file_info, &chunk_err);
    if (ok) {
        Logger::info(kTag, "voice upload ok via chunked path (" +
                               std::to_string(bytes.size()) + " bytes) -> " + target_id +
                               "; sending msg_type=7");
    } else {
        // Fall back to the whole-file endpoint so a prepare/finish mismatch on
        // the platform side never silently swallows the voice.
        Logger::warn(kTag, "chunked voice upload failed (" + chunk_err +
                               "), falling back to whole-file upload");
        if (!upload_media(target_id, is_private, "3", name, mime, bytes, &file_info, err, false))
            return false;
        Logger::info(kTag, "voice upload ok (" + std::to_string(bytes.size()) + " bytes) -> " +
                               target_id + "; sending msg_type=7");
    }
    return send_media_msg(target_id, is_private, file_info, err);
}

bool QQClient::send_media(const std::string& target_id, bool is_private,
                          const std::string& media_file, const std::string& mime,
                          std::string* err) {
    std::ifstream ifs(media_file, std::ios::binary);
    if (!ifs.is_open()) { if (err) *err = "cannot open media file: " + media_file; return false; }
    std::string bytes((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    if (bytes.empty()) { if (err) *err = "empty media file: " + media_file; return false; }
    std::string name = media_file;
    size_t sl = name.find_last_of("/\\");
    if (sl != std::string::npos) name = name.substr(sl + 1);
    if (name.empty()) name = "media.bin";
    std::string ct = mime.empty() ? "application/octet-stream" : mime;
    int ft = 4;
    try { ft = std::stoi(qq_file_type(ct)); } catch (...) { ft = 4; }
    // Screenshots and generated pictures routinely exceed the size the whole-
    // file (base64 `file_data`) endpoint accepts, and the platform itself
    // documents chunked upload as the recommended path — use it first, then
    // fall back to the single-shot upload so a picture is never dropped.
    std::string file_info;
    std::string chunk_err;
    bool ok = upload_media_chunked(target_id, is_private, ft, name, bytes, &file_info,
                                   &chunk_err);
    if (ok) {
        Logger::info(kTag, "media upload ok via chunked path (" +
                               std::to_string(bytes.size()) + " bytes, type " +
                               std::to_string(ft) + ", " + name + ")");
    } else {
        Logger::warn(kTag, "chunked media upload failed (" + chunk_err +
                               "), falling back to whole-file upload");
        if (!upload_media(target_id, is_private, qq_file_type(ct), name, ct,
                          bytes, &file_info, err))
            return false;
        Logger::info(kTag, "media upload ok via whole-file path (" +
                               std::to_string(bytes.size()) + " bytes, " + name + ")");
    }
    return send_media_msg(target_id, is_private, file_info, err);
}

bool QQClient::send_file(const std::string& target_id, bool is_private,
                         const std::string& path, std::string* err) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) { if (err) *err = "cannot open file: " + path; return false; }
    std::string bytes((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    if (bytes.empty()) { if (err) *err = "empty file: " + path; return false; }
    std::string name = path;
    size_t sl = name.find_last_of("/\\");
    if (sl != std::string::npos) name = name.substr(sl + 1);
    if (name.empty()) name = "voice.wav";
    std::string file_info;
    if (!upload_media(target_id, is_private, "4", name, "application/octet-stream",
                      bytes, &file_info, err, false))
        return false;
    Logger::info(kTag, "file upload ok (" + std::to_string(bytes.size()) + " bytes) name=" +
                       name + " -> " + target_id);
    return send_media_msg(target_id, is_private, file_info, err);
}

bool QQClient::send_moment(const std::string& content, std::string* err) {
    if (moment_api_.empty()) {
        if (err) *err = "未配置动态发布接口 (config: qq_moment_api)";
        Logger::warn(kTag, "send_moment skipped: qq_moment_api not configured");
        return false;
    }
    json body;
    body["content"] = content;
    HttpOptions opt;
    if (!moment_token_.empty()) {
        opt.bearer_token = moment_token_;
        opt.auth_scheme = "Bearer";
    }
    opt.timeout_ms = 15000;
    HttpResponse resp;
    std::string e;
    if (!HttpClient::post_json(moment_api_, body.dump(), opt, resp, &e) ||
        !resp.ok()) {
        if (err) *err = "动态发布失败: " + e + " (http " +
                        std::to_string(resp.status) + ") " + resp.body.substr(0, 200);
        Logger::warn(kTag, "send_moment failed: " + (err ? *err : e));
        return false;
    }
    Logger::info(kTag, "moment posted: " + content.substr(0, 60));
    return true;
}

size_t QQClient::poll_once(std::string* err) {
    // Pull pending inbound messages. In a real deployment this is replaced by
    // the official WebSocket gateway push; here we poll a cursor endpoint.
    if (!ensure_access_token()) return 0;
    std::string url = api_base_ + "/v2/messages?cursor=" + std::to_string(last_cursor_.load());
    HttpOptions opt;
    opt.bearer_token = token_;
    opt.auth_scheme = "QQBot";
    opt.timeout_ms = 10000;
    HttpResponse resp;
    std::string e;
    if (!HttpClient::get(url, opt, resp, &e)) {
        if (err) *err = e;
        return 0;
    }
    if (!resp.ok()) {
        if (err) *err = "poll http " + std::to_string(resp.status);
        return 0;
    }
    try {
        json r = json::parse(resp.body);
        size_t handled = 0;
        if (r.contains("data") && r["data"].is_array()) {
            for (auto& item : r["data"]) {
                IncomingMessage m;
                m.sender_id = item.value("sender_id", std::string());
                m.group_id  = item.value("group_id", std::string());
                m.is_private = m.group_id.empty();
                m.timestamp = item.value("timestamp", 0LL);
                // Content: translate any [face:id] tokens to text here.
                m.content = item.value("content", std::string());
                EmojiTable::convert_face_tokens(m.content);
                // Image fields (cloud mode keeps raw bytes for the vision module).
                if (item.contains("image")) {
                    m.has_image = true;
                    m.image_bytes = item.value("image", std::string());
                }
                last_cursor_.store(item.value("id", last_cursor_.load()));
                if (on_message_) { on_message_(m); ++handled; }
            }
        }
        return handled;
    } catch (const std::exception& ex) {
        if (err) *err = std::string("parse: ") + ex.what();
        return 0;
    }
}

void QQClient::start_receive() {
    if (running_.exchange(true)) return;
    recv_thread_ = std::thread([this]() {
        Logger::info(kTag, "receive (websocket gateway) loop started");
        long backoff_ms = 1000;
        while (running_.load()) {
            if (run_ws_gateway()) {
                backoff_ms = 1000;
            } else {
                Logger::info(kTag, "gateway disconnected; reconnect in " + std::to_string(backoff_ms) + "ms");
                for (long i = 0; i < backoff_ms / 100 && running_.load(); ++i)
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                if (backoff_ms < 10000) backoff_ms *= 2;
            }
        }
        Logger::info(kTag, "receive loop stopped");
    });
}

// One full official WebSocket Gateway cycle: resolve /gateway -> wss, connect,
// Hello(op10) -> Identify(op2), independent heartbeat thread, then dispatch
// Dispatch(op0) message events until the connection closes. Returns true on a
// clean healthy handoff, false when the connection dropped (triggers reconnect).
bool QQClient::run_ws_gateway() {
    if (!ensure_access_token()) { Logger::warn(kTag, "gateway: no access token"); return false; }
    // 1) Resolve the WebSocket endpoint.
    HttpOptions opt; opt.bearer_token = token_; opt.auth_scheme = "QQBot"; opt.timeout_ms = 10000;
    HttpResponse resp; std::string e;
    if (!HttpClient::get("https://api.bot.qq.com/gateway", opt, resp, &e) || !resp.ok()) {
        Logger::warn(kTag, "gateway resolve failed: " + e + " http=" + std::to_string(resp.status));
        // HTTP 401 = the platform rejected the cached access_token (regenerated
        // AppSecret / app suspended / token revoked early). Invalidate the
        // cache so the next loop iteration re-acquires a fresh token instead of
        // retrying the stale one forever.
        if (resp.status == 401) { token_.clear(); token_expire_ts_ = 0; }
        return false;
    }
    std::string wss;
    try { json g = json::parse(resp.body); wss = g.value("url", std::string()); }
    catch (...) {}
    if (wss.empty()) { Logger::warn(kTag, "gateway: no wss url in response"); return false; }
    Logger::info(kTag, "gateway wss: " + wss);

    // Official gateway handshake requires these headers or the server closes
    // the socket immediately after the WebSocket upgrade.
    std::vector<std::string> hs;
    hs.push_back("Authorization: QQBot " + token_);
    if (!app_id_.empty()) hs.push_back("X-Union-Appid: " + app_id_);
    WsClient ws;
    if (!ws.connect(wss, hs, &e)) { Logger::warn(kTag, "ws connect: " + e); return false; }
    Logger::info(kTag, "ws connected");

    // 2) Hello (op10) carries heartbeat_interval.
    std::string frame;
    if (!ws.recv(frame, &e)) { Logger::warn(kTag, "hello recv: " + e); ws.close(); return false; }
    long interval_ms = 45000;
    try {
        json h = json::parse(frame);
        if (h.value("op", -1) == 10) interval_ms = h["d"].value("heartbeat_interval", 45000L);
    } catch (...) {}
    if (interval_ms < 1000) interval_ms = 45000;

    // 3) Identify (op2); intents = GROUP_AND_C2C_EVENT (1<<25) covers both
    //    C2C_MESSAGE_CREATE and GROUP_AT_MESSAGE_CREATE.
    json id; id["op"] = 2;
    id["d"]["token"] = "QQBot " + token_;
    id["d"]["intents"] = (1 << 25);   // GROUP_AND_C2C_EVENT (verified READY)
    id["d"]["shard"] = json::array({0, 1});  // shard=[shard_id, shard_count]; [0,0] => "shard count error"
    id["d"]["properties"]["$os"] = "windows";
    id["d"]["properties"]["$browser"] = "NAI";
    id["d"]["properties"]["$device"] = "NAI";
    if (!ws.send_text(id.dump(), &e)) { ws.close(); return false; }

    // 4) Heartbeat thread: independent of recv so the timer keeps firing even
    //    while recv is blocked on the socket (gateway pings also wake recv).
    std::atomic<bool> hb_run{true};
    std::atomic<int64_t> last_s{0};
    std::thread hb([&]() {
        while (hb_run.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(interval_ms));
            if (!hb_run.load()) break;
            json p; p["op"] = 1; p["d"] = last_s.load();
            ws.send_text(p.dump(), nullptr);
        }
    });

    // 5) Event loop.
    while (running_.load()) {
        if (!ws.recv(frame, &e)) { Logger::warn(kTag, "recv: " + e); break; }
        try {
            json p = json::parse(frame);
            long op = p.value("op", -1);
            if (op == 0) {
                long s = p.value("s", last_s.load()); last_s.store(s);
                std::string t = p.value("t", std::string());
                if (t == "READY") { Logger::info(kTag, "gateway READY (session open)"); }
                else if (!t.empty() && p.contains("d")) dispatch_event(t, p["d"].dump());
            } else if (op == 9) {
                // INVALID_SESSION: the identify/token was rejected mid-session.
                // Force a fresh token and reconnect instead of looping.
                Logger::warn(kTag, "gateway INVALID_SESSION (op9) — refreshing token");
                token_.clear(); token_expire_ts_ = 0;
                break;
            }
            // op==11 heartbeat ack — nothing to do.
        } catch (const std::exception& ex) {
            Logger::debug(kTag, std::string("gateway frame: ") + ex.what());
        }
    }

    hb_run.store(false);
    if (hb.joinable()) hb.join();
    ws.close();
    return false;
}

// Map a gateway Dispatch event payload to our IncomingMessage. Images arrive
// as platform URLs; we download the first image's bytes for the SOLO/vision
// pipeline. sender uses platform openids (user_openid / member_openid).
void QQClient::dispatch_event(const std::string& t, const std::string& d_raw) {
    try {
        json d = json::parse(d_raw);
        IncomingMessage m;
        m.timestamp = static_cast<int64_t>(std::time(nullptr));
        if (t == "C2C_MESSAGE_CREATE") {              // single chat
            m.is_private = true;
            m.sender_id = d["author"].value("user_openid", std::string());
            m.content = d.value("content", std::string());
        } else if (t == "GROUP_AT_MESSAGE_CREATE") {  // group @bot
            m.is_private = false;
            m.sender_id = d["author"].value("member_openid", std::string());
            m.group_id = d.value("group_openid", std::string());
            m.content = d.value("content", std::string());
        } else {
            return;   // ignore other event types
        }
        EmojiTable::convert_face_tokens(m.content);
        // Visible breadcrumb: confirms the gateway event reached the dispatcher.
        Logger::info(kTag, "dispatch " + t + " sender=" + (m.sender_id.empty() ? "?" : m.sender_id) +
                           " content=\"" + m.content.substr(0, 60) + "\"");
        if (d.contains("attachments") && d["attachments"].is_array()) {
            for (auto& a : d["attachments"]) {
                std::string ct = a.value("content_type", std::string());
                std::string u = a.value("url", std::string());
                bool is_img = ct.find("image") != std::string::npos || ct.find("jpeg") != std::string::npos ||
                              ct.find("png") != std::string::npos || ct.find("gif") != std::string::npos;
                if (is_img && !u.empty()) {
                    m.has_image = true;
                    HttpOptions o; o.timeout_ms = 10000;
                    HttpResponse ir; std::string ie;
                    if (HttpClient::get(u, o, ir, &ie) && ir.ok()) m.image_bytes = ir.body;
                    break;
                }
            }
        }
        m.raw = d.dump();
        if (on_message_) on_message_(m);
    } catch (const std::exception& ex) {
        Logger::debug(kTag, std::string("dispatch: ") + ex.what());
    }
}

void QQClient::stop_receive() {
    if (!running_.exchange(false)) return;
    if (recv_thread_.joinable()) recv_thread_.join();
}

} // namespace nai
