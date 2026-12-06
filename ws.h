// ============================================================================
// ws.h — minimal WebSocket client over WinHTTP (RFC6455) for QQ long-lived
// Gateway connections. Wraps WinHttpWebSocketCompleteUpgrade / Send / Receive.
// ============================================================================
#ifndef NAI_WS_H
#define NAI_WS_H

#include <string>
#include <vector>

namespace nai {

class WsClient {
public:
    WsClient() = default;
    ~WsClient();
    WsClient(const WsClient&) = delete;
    WsClient& operator=(const WsClient&) = delete;

    // Connect to a wss://host[:port]/path URL. `extra_headers` are verbatim
    // "Name: value" lines added before the Upgrade (e.g. authorization).
    bool connect(const std::string& wss_url,
                 const std::vector<std::string>& extra_headers,
                 std::string* err);

    // Send one text frame (opcode TEXT). Returns false if the socket is closed.
    bool send_text(const std::string& msg, std::string* err);

    // Receive ONE complete logical message (may span multiple frames, text or
    // binary, transparently reassembled). Returns false on clean close or error;
    // on clean close sets err = "closed".
    bool recv(std::string& out, std::string* err);

    void close();

private:
    void* hSession_ = nullptr;   // HINTERNET
    void* hConn_    = nullptr;
    void* hReq_     = nullptr;
    void* hWs_      = nullptr;
    bool  connected_ = false;
};

} // namespace nai
#endif // NAI_WS_H
