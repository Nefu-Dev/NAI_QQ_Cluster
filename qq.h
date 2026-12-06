// ============================================================================
// qq.h — QQClient (official QQ API communication layer)
// ----------------------------------------------------------------------------
// Receives private & group messages through the official QQ bot API and sends
// text / voice replies. Emoji arriving as face-IDs are converted to text via
// EmojiTable (NEVER passed as image bytes). The client supports:
//   * a poll loop that delivers IncomingMessage to the pipeline callback
//   * send_text / send_voice (the TTS module finishes audio before pushing)
// A production deployment should plug the exact official gateway endpoint
// (WebSocket or HTTP webhook) into poll_once()/receive path; the transport
// plumbing (auth, HTTPS, JSON) is complete here.
// ============================================================================
#ifndef NAI_QQ_H
#define NAI_QQ_H

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

#include "config.hpp"
#include "http.h"

namespace nai {

struct IncomingMessage {
    std::string sender_id;   // user/group-member id
    std::string group_id;    // empty for private chat
    bool        is_private  = true;
    std::string content;     // text (face tokens already translated to text)
    bool        has_image   = false;
    std::string image_bytes; // raw binary of the image (cloud mode)
    int64_t     timestamp   = 0;
    std::string raw;         // original payload (for debugging / extended fields)
};

class QQClient {
public:
    explicit QQClient(const AppConfig& cfg);

    void update_config(const AppConfig& cfg);

    // Message delivery callback: called from the receive loop.
    using OnMessage = std::function<void(const IncomingMessage&)>;
    void set_on_message(OnMessage cb) { on_message_ = std::move(cb); }

    // Send text (or a text+voice combined push after TTS finishes).
    bool send_text(const std::string& target_id, bool is_private,
                   const std::string& text, std::string* err = nullptr);
    // Send a pre-rendered voice file (wav/mp3) to the target.
    bool send_voice(const std::string& target_id, bool is_private,
                    const std::string& audio_file, std::string* err = nullptr);
    // Send an image / animated-gif / sticker / video / file file via the
    // official two-step flow: multipart upload (素材上传) -> file_info ->
    // media message (msg_type=7). Returns true on success.
    bool send_media(const std::string& target_id, bool is_private,
                    const std::string& media_file, const std::string& mime,
                    std::string* err = nullptr);
    // Send the file as a plain FILE bubble (file_type=4) instead of a voice
    // bubble — used when the platform's voice conversion mangles the audio.
    bool send_file(const std::string& target_id, bool is_private,
                   const std::string& path, std::string* err = nullptr);

    // Post a QQ moment (空间动态 / 说说) through the configured bridge endpoint
    // (qq_moment_api). The official QQ bot API exposes no Moments endpoint, so
    // this posts {"content":...} to a local bridge (e.g. a personal-QQ protocol
    // client). Returns false (with err) when the endpoint is not configured or
    // the POST fails.
    bool send_moment(const std::string& content, std::string* err = nullptr);

    // Simple poll loop: runs until stop(). Pulls pending messages from the
    // official API and dispatches them (emoji conversion applied here).
    void start_receive();
    void stop_receive();

    // Ready to operate: AppID present and (AppSecret for auto-token, or an
    // already-obtained access token). The static `qq_token` field is optional —
    // official QQ bot apps authenticate with AppID + AppSecret only.
    bool authorized() const {
        return !app_id_.empty() && (!app_secret_.empty() || !token_.empty());
    }

private:
    // One receive cycle: fetch pending messages and dispatch. Returns number
    // of messages handled. Override/augment for the official gateway.
    size_t poll_once(std::string* err);

    // Official media flow helpers:
    //   1) upload_media: multipart upload -> {"file_info": ...}
    //   2) send_media_msg: post msg_type=7 with the returned file_info.
    // authed_post: POST with the cached bot token, refreshing it once and
    // retrying when the platform answers 401 / 11244 (stale token).
    bool authed_post(const std::string& path, const std::string& body_json,
                     HttpResponse& out, std::string* err);
    bool upload_media(const std::string& target_id, bool is_private,
                      const std::string& file_type, const std::string& file_name,
                      const std::string& mime, const std::string& bytes,
                      std::string* file_info, std::string* err,
                      bool srv_send_msg = true);
    bool send_media_msg(const std::string& target_id, bool is_private,
                        const std::string& file_info, std::string* err);
    // Chunked upload (upload_prepare -> PUT parts -> upload_part_finish ->
    // merge through /files). This is the flow the platform documents as
    // recommended, and it is the only one that does not depend on a public
    // URL or on the whole-file `file_data` path.
    bool upload_media_chunked(const std::string& target_id, bool is_private,
                              int file_type, const std::string& file_name,
                              const std::string& bytes,
                              std::string* file_info, std::string* err);

    // Official WebSocket Gateway long-connection receive loop. Connects to
    // /gateway -> wss, Identify(op2), heartbeat, then dispatches Dispatch(op0)
    // message events to on_message_. Returns false when the connection closes.
    bool run_ws_gateway();
    void dispatch_event(const std::string& t, const std::string& d_raw);

    // Obtain a fresh access_token from AppID+AppSecret (official `/token`
    // endpoint) if none valid is cached. Sets token_ and its expiry.
    bool ensure_access_token();

    std::string api_base_;
    std::string app_id_;
    std::string app_secret_;
    std::string token_;
    int64_t     token_expire_ts_ = 0;

    // QQ moment (空间动态) bridge endpoint + optional bearer token.
    std::string moment_api_;
    std::string moment_token_;

    std::thread recv_thread_;
    std::atomic<bool> running_{false};
    std::atomic<int64_t> last_cursor_{0};
    OnMessage on_message_;
};

} // namespace nai
#endif // NAI_QQ_H
