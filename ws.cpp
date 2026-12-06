// ============================================================================
// ws.cpp — WebSocket client over WinHTTP (RFC6455) for QQ Gateway long
// connections.
//
// ABI notes (verified against the runtime winhttp.dll):
//   WinHttpWebSocketCompleteUpgrade(HINTERNET, DWORD_PTR) -> HINTERNET   (mingw header CORRECT)
//   WinHttpWebSocketSend          (HINTERNET, type, void*, DWORD)        (mingw header CORRECT)
//   WinHttpWebSocketClose         (HINTERNET, USHORT, void*, DWORD)      (mingw header CORRECT)
//   WinHttpWebSocketReceive       (HINTERNET, void*, DWORD, DWORD*,
//                                  type*, DWORD* bytesReadRemaining)     (6-param; mingw header has 5!)
// Only Receive needs the real 6-param signature, loaded via GetProcAddress.
// ============================================================================
#include "ws.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <winhttp.h>
#include <cstdlib>
#include <cstring>

// mingw's winhttp.h omits the PING/PONG buffer types (official WinHTTP adds
// them as 5 and 6; RFC6455 opcodes are 0x9/0xA). QQ Gateway keeps the socket
// alive by periodically sending Ping — we MUST reply with Pong or it drops us.
#ifndef WINHTTP_WEB_SOCKET_PING_BUFFER_TYPE
#define WINHTTP_WEB_SOCKET_PING_BUFFER_TYPE ((WINHTTP_WEB_SOCKET_BUFFER_TYPE)5)
#endif
#ifndef WINHTTP_WEB_SOCKET_PONG_BUFFER_TYPE
#define WINHTTP_WEB_SOCKET_PONG_BUFFER_TYPE ((WINHTTP_WEB_SOCKET_BUFFER_TYPE)6)
#endif

namespace nai {

// Real 6-param Receive (with bytes-remaining out pointer).
//   DWORD WinHttpWebSocketReceive(HINTERNET, PVOID, DWORD, DWORD*, int*, DWORD*);
typedef DWORD (WINAPI *PFN_Recv)(HINTERNET, void*, DWORD, DWORD*, int*, DWORD*);
static PFN_Recv ws_recv_proc() {
    static PFN_Recv r = nullptr;
    static bool inited = false;
    if (!inited) {
        HMODULE m = LoadLibraryW(L"winhttp.dll");
        if (m) r = reinterpret_cast<PFN_Recv>(GetProcAddress(m, "WinHttpWebSocketReceive"));
        inited = true;
    }
    return r;
}

WsClient::~WsClient() { close(); }

// Parse "wss://host[:port]/path?query" into host / target / port.
static bool parse_wss_url(const std::string& url, std::string& host,
                          std::string& target, INTERNET_PORT& port) {
    const char* p = url.c_str();
    if (strncmp(p, "wss://", 6) != 0) return false;
    p += 6;
    const char* slash = strchr(p, '/');
    const char* colon = strchr(p, ':');
    std::string hp;
    if (slash) { hp.assign(p, slash - p); target = slash; }
    else { hp = p; target = "/"; }
    size_t c = hp.find(':');
    if (c != std::string::npos) {
        host = hp.substr(0, c);
        port = static_cast<INTERNET_PORT>(std::atoi(hp.c_str() + c + 1));
    } else {
        host = hp;
        port = INTERNET_DEFAULT_HTTPS_PORT;   // 443
    }
    return !host.empty();
}

bool WsClient::connect(const std::string& wss_url,
                       const std::vector<std::string>& extra_headers,
                       std::string* err) {
    close();
    std::string host, target;
    INTERNET_PORT port = 0;
    if (!parse_wss_url(wss_url, host, target, port)) {
        if (err) *err = "bad wss url: " + wss_url;
        return false;
    }
    HINTERNET hS = WinHttpOpen(L"NAI_QQ_Cluster/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hS) { if (err) *err = "WinHttpOpen failed"; return false; }
    // Isolate the WebSocket connection from WinHTTP's shared connection pool /
    // keep-alive reuse. In a multithreaded process another thread's HTTP request
    // can otherwise hijack/reset this long-lived socket (observed as an empty
    // Close frame right after upgrade). WINHTTP_OPTION_DISABLE_FEATURE=63,
    // WINHTTP_DISABLE_CONNECTION_POOLING=0x1, WINHTTP_DISABLE_KEEP_ALIVE=0x2.
    DWORD feature = 0x1 | 0x2;   // disable connection pooling + keep-alive
    WinHttpSetOption(hS, 63, &feature, sizeof(feature));
    HINTERNET hC = WinHttpConnect(hS, std::wstring(host.begin(), host.end()).c_str(), port, 0);
    if (!hC) { if (err) *err = "WinHttpConnect failed"; WinHttpCloseHandle(hS); return false; }
    std::wstring wtarget(target.begin(), target.end());
    HINTERNET hR = WinHttpOpenRequest(hC, L"GET", wtarget.c_str(), NULL,
                                      WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                      WINHTTP_FLAG_SECURE);
    if (!hR) {
        if (err) *err = "WinHttpOpenRequest failed";
        WinHttpCloseHandle(hC); WinHttpCloseHandle(hS);
        return false;
    }
    if (!WinHttpAddRequestHeaders(hR, L"Upgrade: websocket\r\nConnection: Upgrade",
                                  (DWORD)-1, WINHTTP_ADDREQ_FLAG_REPLACE | WINHTTP_ADDREQ_FLAG_ADD)) {
        if (err) *err = "add Upgrade header failed";
        WinHttpCloseHandle(hR); WinHttpCloseHandle(hC); WinHttpCloseHandle(hS);
        return false;
    }
    for (const auto& h : extra_headers) {
        std::wstring wh(h.begin(), h.end());
        if (!WinHttpAddRequestHeaders(hR, wh.c_str(), (DWORD)-1,
                                      WINHTTP_ADDREQ_FLAG_REPLACE | WINHTTP_ADDREQ_FLAG_ADD)) {
            if (err) *err = "add header failed";
            WinHttpCloseHandle(hR); WinHttpCloseHandle(hC); WinHttpCloseHandle(hS);
            return false;
        }
    }
    if (!WinHttpSetOption(hR, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0)) {
        if (err) *err = "set upgrade option failed";
        WinHttpCloseHandle(hR); WinHttpCloseHandle(hC); WinHttpCloseHandle(hS);
        return false;
    }
    if (!WinHttpSendRequest(hR, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
        if (err) *err = "WinHttpSendRequest failed";
        WinHttpCloseHandle(hR); WinHttpCloseHandle(hC); WinHttpCloseHandle(hS);
        return false;
    }
    if (!WinHttpReceiveResponse(hR, nullptr)) {
        if (err) *err = "WinHttpReceiveResponse failed";
        WinHttpCloseHandle(hR); WinHttpCloseHandle(hC); WinHttpCloseHandle(hS);
        return false;
    }
    if (!ws_recv_proc()) {
        if (err) *err = "winhttp websocket receive proc unavailable";
        WinHttpCloseHandle(hR); WinHttpCloseHandle(hC); WinHttpCloseHandle(hS);
        return false;
    }
    // Complete the upgrade: mingw signature returns the HINTERNET handle.
    HINTERNET hWs = WinHttpWebSocketCompleteUpgrade(hR, 0);
    if (!hWs) {
        DWORD st = 0; DWORD sz = sizeof(st);
        WinHttpQueryHeaders(hR, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &st, &sz, WINHTTP_NO_HEADER_INDEX);
        if (err) *err = "WebSocket upgrade failed (http status " + std::to_string(st) + ")";
        WinHttpCloseHandle(hR); WinHttpCloseHandle(hC); WinHttpCloseHandle(hS);
        return false;
    }
    hSession_ = hS; hConn_ = hC; hReq_ = hR; hWs_ = hWs;
    connected_ = true;
    return true;
}

bool WsClient::send_text(const std::string& msg, std::string* err) {
    if (!connected_ || !hWs_) { if (err) *err = "ws not connected"; return false; }
    if (WinHttpWebSocketSend(hWs_, WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
                             const_cast<char*>(msg.data()),
                             static_cast<DWORD>(msg.size())) != 0) {
        if (err) *err = "ws send failed";
        return false;
    }
    return true;
}

// Receives ONE complete logical application message. Ping frames are answered
// with a Pong automatically (required by the QQ Gateway to keep the long
// connection alive) and are not surfaced to the caller. WsClient stays a pure
// socket layer: Identify / Hello / Heartbeat / Resume live in the gateway
// business layer, not here.
bool WsClient::recv(std::string& out, std::string* err) {
    if (!connected_ || !hWs_) { if (err) *err = "closed"; return false; }
    PFN_Recv fn = ws_recv_proc();
    if (!fn) { if (err) *err = "closed"; return false; }
    out.clear();
    char buf[65536];
    for (;;) {
        DWORD bytes = 0, remainder = 0;
        int type = WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE;
        DWORD rc = fn(hWs_, buf, sizeof(buf), &bytes, &type, &remainder);
        {
            FILE* df = fopen("logs/ws_debug.txt", "a");
            if (df) {
                fprintf(df, "recv rc=%lu type=%d bytes=%lu rem=%lu data=", (unsigned long)rc, type, (unsigned long)bytes, (unsigned long)remainder);
                for (DWORD i = 0; i < bytes && i < 128; ++i) fputc(buf[i] >= 32 && buf[i] < 127 ? buf[i] : '.', df);
                fputc('\n', df); fclose(df);
            }
        }
        if (rc == ERROR_WINHTTP_OPERATION_CANCELLED || rc == ERROR_WINHTTP_CONNECTION_ERROR) {
            connected_ = false;
            if (err) *err = "closed(rc=" + std::to_string((unsigned long)rc) + ")";
            return false;
        }
        if (rc != NO_ERROR) { if (err) *err = "ws receive error(rc=" + std::to_string((unsigned long)rc) + ")"; return false; }
        if (type == WINHTTP_WEB_SOCKET_PING_BUFFER_TYPE) {
            WinHttpWebSocketSend(hWs_, WINHTTP_WEB_SOCKET_PONG_BUFFER_TYPE, buf, bytes);
            continue;
        }
        if (type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) {
            connected_ = false;
            if (err) {
                *err = "closed(code=";
                if (bytes >= 2) *err += std::to_string((unsigned short)((unsigned char)buf[0]<<8 | (unsigned char)buf[1]));
                else *err += "?";
                *err += ")";
            }
            return false;
        }
        out.append(buf, bytes);
        if (remainder == 0) break;   // end of this logical message
    }
    return true;
}

void WsClient::close() {
    if (hWs_) {
        WinHttpWebSocketClose(hWs_, 1000, nullptr, 0);
        WinHttpCloseHandle(hWs_);
        hWs_ = nullptr;
    }
    if (hReq_) { WinHttpCloseHandle(hReq_); hReq_ = nullptr; }
    if (hConn_) { WinHttpCloseHandle(hConn_); hConn_ = nullptr; }
    if (hSession_) { WinHttpCloseHandle(hSession_); hSession_ = nullptr; }
    connected_ = false;
}

} // namespace nai
