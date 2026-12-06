// ============================================================================
// gui.cpp — ControlPanel (Win32 native implementation)
// ----------------------------------------------------------------------------
// A themed, resizable + vertically scrollable control panel. Startup mode is
// selected by a dropdown (API = remote DeepSeek / local LLM), and a Start/Stop
// button controls the bot lifecycle from inside the panel. The DeepSeek group
// is reduced to a single API-key field (base/model/max_tokens use the config
// defaults, i.e. real DeepSeek v1).
// ============================================================================
#include "gui.h"
#include "browser.h"
#include "desktop.h"
#include "utils.h"

#if defined(_WIN32) && defined(NAI_BUILD_GUI)

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <commctrl.h>
#include <windowsx.h>
#include <algorithm>
#include <cstdio>
#include "desktop.h"

namespace nai {

// ---------------------------------------------------------------------------
// Control ids
// ---------------------------------------------------------------------------
enum : int {
    ID_PERSONA = 1001,
    ID_AUTO_REPLY,
    ID_TIMED_ENABLE,
    ID_TIMED_MIN,
    ID_TIMED_MAX,
    ID_RESET_ENABLE,
    ID_RESET_TIME,
    ID_MANUAL_RESET,
    // Daily 00:00 emotion-preserving compression (not reset)
    ID_DC_ENABLE, ID_DC_TIME,
    // Status setting (injected into the system prompt)
    ID_STATUS_TEXT,
    // Context persistence to plain-text file (feeds the compression pipeline)
    ID_CTX_DUMP,
    // Random voice + auto diary (default ON)
    ID_TIMED_VOICE, ID_DIARY,
    ID_CTX_THRESHOLD,
    ID_VOCAB_MAX,
    ID_PHRASE_COOLDOWN,
    // TTS
    ID_TTS_ENABLE, ID_TTS_VOICE, ID_TTS_SPEED, ID_TTS_VOLUME,
    ID_TTS_MODE_TEXT, ID_TTS_MODE_VOICE, ID_TTS_MODE_BOTH, ID_TTS_CLEANUP,
    // Quota
    ID_QUOTA_LIMIT, ID_QUOTA_CONSUMED, ID_QUOTA_INDICATOR,
    // Vision
    ID_VIS_YOLO, ID_VIS_MODEL, ID_VIS_TIMEOUT, ID_VIS_INDICATOR,
    ID_VIS_SOLO, ID_VIS_SOLO_PY, ID_VIS_SOLO_YOLO,
    // Headless
    ID_HEADLESS_AUTO, ID_HEADLESS_W, ID_HEADLESS_H, ID_HEADLESS_STATUS,
    // Media / SOLO (sticker · gif · photo processing + re-send)
    ID_MEDIA_ENABLE, ID_MEDIA_AUTO_REPLY, ID_MEDIA_OP, ID_MEDIA_W, ID_MEDIA_WM, ID_MEDIA_CLEANUP,
    // Desktop MCP
    ID_MCP_ENABLE, ID_MCP_CAPTURE, ID_MCP_STATUS, ID_MCP_LIST,
    // QQ credentials
    ID_QQ_APPID, ID_QQ_SECRET, ID_QQ_TOKEN, ID_QQ_INDICATOR,
    // Local AI / LLM (DeepSeek reduced to the API-key field only)
    ID_DS_KEY,
    ID_LOCAL_BASE, ID_LOCAL_MODEL, ID_LOCAL_PATH, ID_LLM_INDICATOR,
    // Trackbar value statics
    ID_LABEL_CTX_VAL, ID_LABEL_VOCAB_VAL, ID_LABEL_PHRASE_VAL,
    ID_LABEL_SPEED_VAL, ID_LABEL_VOLUME_VAL,
    // Startup / lifecycle
    ID_LLM_MODE, ID_START, ID_STOP, ID_RUN_STATUS,
};

static const wchar_t* kTrackClass = L"msctls_trackbar32";

// ---------------------------------------------------------------------------
// Theme
// ---------------------------------------------------------------------------
static const COLORREF kBg      = RGB(0xF2, 0xF5, 0xFA); // panel background
static const COLORREF kCard    = RGB(0xFF, 0xFF, 0xFF); // card strip background
static const COLORREF kSection = RGB(0x1F, 0x4E, 0x9C); // section bar (deep blue)
static const COLORREF kText    = RGB(0x2B, 0x2B, 0x2B);
static const COLORREF kDim     = RGB(0x8A, 0x8A, 0x8A);
static const COLORREF kAccent  = RGB(0x2E, 0x86, 0xDE);
static const COLORREF kGood    = RGB(0x21, 0x9E, 0x4E);
static const COLORREF kWarn    = RGB(0xE0, 0x9A, 0x3B);
static const COLORREF kBad     = RGB(0xD6, 0x45, 0x45);

// ---------------------------------------------------------------------------
// Window state: packed in GWLP_USERDATA.
// ---------------------------------------------------------------------------
struct PanelState {
    ControlPanel* self;
    HINSTANCE hinst;
    HWND hwnd;
    HWND ctl[160];       // id -> hwnd (offset by ID_PERSONA)
    int ctl_count = 0;
    HWND label[24];
    int label_count = 0;

    // Header.
    HWND title_hwnd = nullptr;   // big title
    HWND run_hwnd = nullptr;     // "● 运行中 / 未启动"
    bool started = false;

    // Themed resources.
    HBRUSH bg_brush = nullptr;     // panel background
    HBRUSH sec_brush = nullptr;    // section bar fill
    HBRUSH card_brush = nullptr;   // card strip fill
    HFONT  base_font = nullptr;    // Segoe UI (default)
    HFONT  sec_font = nullptr;     // section title
    HFONT  title_font = nullptr;   // header title

    // Section bar statics (for WM_CTLCOLORSTATIC).
    HWND sec_hwnd[24]; int sec_count = 0;
    // Status indicators (colored text): hwnd -> color registry.
    HWND   ind_hwnd[16]; COLORREF ind_color[16]; int ind_count = 0;

    // Scrolling.
    int content_h = 0;   // total client content height
    int view_h    = 0;   // visible client height
    int scroll_pos = 0;
    int scroll_range = 0;

    HWND& C(int id) { return ctl[id - ID_PERSONA]; }
    HWND& L(int id) { return label[id - ID_LABEL_CTX_VAL]; }
};

static PanelState* g_state = nullptr;

static void set_ind(PanelState& s, HWND h, COLORREF c) {
    for (int i = 0; i < s.ind_count; ++i)
        if (s.ind_hwnd[i] == h) { s.ind_color[i] = c; return; }
    if (s.ind_count < 16) { s.ind_hwnd[s.ind_count] = h; s.ind_color[s.ind_count] = c; ++s.ind_count; }
}
static bool get_ind(PanelState& s, HWND h, COLORREF& c) {
    for (int i = 0; i < s.ind_count; ++i)
        if (s.ind_hwnd[i] == h) { c = s.ind_color[i]; return true; }
    return false;
}
static bool is_section(PanelState& s, HWND h) {
    for (int i = 0; i < s.sec_count; ++i) if (s.sec_hwnd[i] == h) return true;
    return false;
}

// ---------------------------------------------------------------------------
// Control creation helpers
// ---------------------------------------------------------------------------
static HWND mk(PanelState& s, const wchar_t* cls, const wchar_t* text,
               DWORD style, DWORD ex, int x, int y, int w, int h, int id) {
    HWND hw = CreateWindowExW(ex, cls, text, style, x, y, w, h, s.hwnd,
                              id ? reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)) : nullptr,
                              s.hinst, nullptr);
    if (hw && s.base_font) SendMessageW(hw, WM_SETFONT, reinterpret_cast<WPARAM>(s.base_font), TRUE);
    if (id) { s.C(id) = hw; if (id - ID_PERSONA + 1 > s.ctl_count) s.ctl_count = id - ID_PERSONA + 1; }
    return hw;
}
static HWND label(PanelState& s, const wchar_t* text, int x, int y, int w, int h, int id = 0) {
    HWND hw = mk(s, L"STATIC", text, WS_CHILD | WS_VISIBLE, 0, x, y, w, h, id);
    if (id >= ID_LABEL_CTX_VAL && id <= ID_LABEL_VOLUME_VAL) {
        s.L(id) = hw;
        if (id - ID_LABEL_CTX_VAL + 1 > s.label_count) s.label_count = id - ID_LABEL_CTX_VAL + 1;
    }
    return hw;
}

static int g_y = 12; // current layout y

// UTF-8 -> UTF-16 for showing Chinese tool descriptions (the MCP catalog is
// UTF-8 while Win32 dialogs are wide).
static std::wstring u8_to_w(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return std::wstring();
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

// A blue accent bar used as a section title.
#define SECTION(txt) do { \
    HWND _h = mk(s, L"STATIC", txt, WS_CHILD | WS_VISIBLE, 0, 12, g_y, 476, 22, 0); \
    if (s.sec_font) SendMessageW(_h, WM_SETFONT, reinterpret_cast<WPARAM>(s.sec_font), TRUE); \
    if (s.sec_count < 24) s.sec_hwnd[s.sec_count++] = _h; \
    g_y += 26; \
} while (0)

static void build_header(PanelState& s) {
    // Title banner.
    s.title_hwnd = mk(s, L"STATIC", L"NAI QQ Bot — 控制面板",
                      WS_CHILD | WS_VISIBLE, 0, 16, 10, 320, 26, 0);
    if (s.title_font) SendMessageW(s.title_hwnd, WM_SETFONT, reinterpret_cast<WPARAM>(s.title_font), TRUE);
    // Running indicator (colored dot + text).
    s.run_hwnd = mk(s, L"STATIC", L"● 未启动", WS_CHILD | WS_VISIBLE,
                    0, 336, 13, 150, 20, ID_RUN_STATUS);
    if (s.base_font) SendMessageW(s.run_hwnd, WM_SETFONT, reinterpret_cast<WPARAM>(s.base_font), TRUE);
    set_ind(s, s.run_hwnd, kWarn);
    g_y = 48;
}

static void build_start(PanelState& s) {
    SECTION(L"启动");
    label(s, L"启动模式", 12, g_y, 60, 18);
    s.C(ID_LLM_MODE) = mk(s, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST,
                           0, 80, g_y, 140, 200, ID_LLM_MODE);
    mk(s, L"BUTTON", L"启动", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
       0, 236, g_y, 76, 24, ID_START);
    mk(s, L"BUTTON", L"停止", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
       0, 318, g_y, 76, 24, ID_STOP);
    label(s, L"选择 API(DeepSeek) 或本地 LLM 后端; 额度耗尽时自动降级到本地。",
          12, g_y + 24, 452, 16, 0);
    g_y += 46;
}

static void build_persona(PanelState& s) {
    SECTION(L"人设");
    label(s, L"人设文本 (P:)", 12, g_y, 140, 18);
    s.C(ID_PERSONA) = mk(s, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_MULTILINE |
                         ES_AUTOVSCROLL | WS_VSCROLL, 0, 160, g_y - 4, 320, 80, ID_PERSONA);
    g_y += 92;
}

static void build_auto(PanelState& s) {
    SECTION(L"定时发送 & 自动回复");
    mk(s, L"BUTTON", L"自动回复开关", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 0, 12, g_y, 110, 22, ID_AUTO_REPLY);
    mk(s, L"BUTTON", L"定时消息开关", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 0, 132, g_y, 110, 22, ID_TIMED_ENABLE);
    g_y += 26;
    label(s, L"定时最小间隔(秒)", 12, g_y, 110, 18);
    s.C(ID_TIMED_MIN) = mk(s, L"EDIT", L"1800", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_NUMBER, 0, 130, g_y, 70, 22, ID_TIMED_MIN);
    label(s, L"最大间隔(秒)", 214, g_y, 88, 18);
    s.C(ID_TIMED_MAX) = mk(s, L"EDIT", L"14400", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_NUMBER, 0, 302, g_y, 70, 22, ID_TIMED_MAX);
    g_y += 30;
}

static void build_reset(PanelState& s) {
    SECTION(L"每日重置");
    mk(s, L"BUTTON", L"启用每日重置", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 0, 12, g_y, 110, 22, ID_RESET_ENABLE);
    label(s, L"重置时间 HH:MM", 132, g_y, 96, 18);
    s.C(ID_RESET_TIME) = mk(s, L"EDIT", L"03:00", WS_CHILD | WS_VISIBLE | WS_BORDER, 0, 230, g_y, 70, 22, ID_RESET_TIME);
    mk(s, L"BUTTON", L"一键手动重置", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 316, g_y - 2, 110, 26, ID_MANUAL_RESET);

    SECTION(L"每日压缩 (保留情绪, 非重置)");
    mk(s, L"BUTTON", L"启用每日压缩", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 0, 12, g_y, 110, 22, ID_DC_ENABLE);
    label(s, L"压缩时间 HH:MM", 132, g_y, 96, 18);
    s.C(ID_DC_TIME) = mk(s, L"EDIT", L"00:00", WS_CHILD | WS_VISIBLE | WS_BORDER, 0, 230, g_y, 70, 22, ID_DC_TIME);

    SECTION(L"状态设置");
    label(s, L"状态文本 (注入AI)", 12, g_y, 110, 18);
    s.C(ID_STATUS_TEXT) = mk(s, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_BORDER, 0, 130, g_y, 300, 22, ID_STATUS_TEXT);

    SECTION(L"上下文落盘 (供压缩)");
    mk(s, L"BUTTON", L"保存上下文到文本文件", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 0, 12, g_y, 180, 22, ID_CTX_DUMP);
    label(s, L"cache/context.txt (实时快照) + context_history.txt (压缩归档)", 204, g_y, 300, 18);

    SECTION(L"随机语音 · 日记");
    mk(s, L"BUTTON", L"随机语音 (定时消息合成语音)", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 0, 12, g_y, 190, 22, ID_TIMED_VOICE);
    mk(s, L"BUTTON", L"自动写日记 (读上下文快照)", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 0, 210, g_y, 190, 22, ID_DIARY);
    g_y += 30;
}

static void build_context(PanelState& s) {
    SECTION(L"上下文压缩");
    label(s, L"Token 阈值", 12, g_y, 70, 18);
    s.C(ID_CTX_THRESHOLD) = mk(s, kTrackClass, L"", WS_CHILD | WS_VISIBLE | TBS_HORZ | TBS_NOTICKS, 0, 84, g_y, 200, 24, ID_CTX_THRESHOLD);
    s.L(ID_LABEL_CTX_VAL) = label(s, L"3200", 292, g_y, 60, 18, ID_LABEL_CTX_VAL);
    g_y += 28;
    label(s, L"词表最大条数", 12, g_y, 84, 18);
    s.C(ID_VOCAB_MAX) = mk(s, kTrackClass, L"", WS_CHILD | WS_VISIBLE | TBS_HORZ | TBS_NOTICKS, 0, 96, g_y, 200, 24, ID_VOCAB_MAX);
    s.L(ID_LABEL_VOCAB_VAL) = label(s, L"512", 300, g_y, 60, 18, ID_LABEL_VOCAB_VAL);
    g_y += 28;
    label(s, L"短语挖掘冷却(秒)", 12, g_y, 110, 18);
    s.C(ID_PHRASE_COOLDOWN) = mk(s, kTrackClass, L"", WS_CHILD | WS_VISIBLE | TBS_HORZ | TBS_NOTICKS, 0, 126, g_y, 200, 24, ID_PHRASE_COOLDOWN);
    s.L(ID_LABEL_PHRASE_VAL) = label(s, L"120", 330, g_y, 60, 18, ID_LABEL_PHRASE_VAL);
    g_y += 28;
}

static void build_tts(PanelState& s) {
    SECTION(L"TTS 语音");
    mk(s, L"BUTTON", L"TTS 总开关", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 0, 12, g_y, 100, 22, ID_TTS_ENABLE);
    label(s, L"音色", 128, g_y, 40, 18);
    s.C(ID_TTS_VOICE) = mk(s, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST, 0, 168, g_y, 96, 140, ID_TTS_VOICE);
    g_y += 28;
    label(s, L"语速", 12, g_y, 40, 18);
    s.C(ID_TTS_SPEED) = mk(s, kTrackClass, L"", WS_CHILD | WS_VISIBLE | TBS_HORZ | TBS_NOTICKS, 0, 52, g_y, 150, 24, ID_TTS_SPEED);
    s.L(ID_LABEL_SPEED_VAL) = label(s, L"1.0x", 208, g_y, 50, 18, ID_LABEL_SPEED_VAL);
    label(s, L"音量", 268, g_y, 40, 18);
    s.C(ID_TTS_VOLUME) = mk(s, kTrackClass, L"", WS_CHILD | WS_VISIBLE | TBS_HORZ | TBS_NOTICKS, 0, 308, g_y, 110, 24, ID_TTS_VOLUME);
    s.L(ID_LABEL_VOLUME_VAL) = label(s, L"70", 424, g_y, 30, 18, ID_LABEL_VOLUME_VAL);
    g_y += 30;
    mk(s, L"BUTTON", L"只发文字", WS_CHILD | WS_VISIBLE | BS_AUTORADIOBUTTON | WS_GROUP, 0, 12, g_y, 80, 22, ID_TTS_MODE_TEXT);
    mk(s, L"BUTTON", L"只发语音", WS_CHILD | WS_VISIBLE | BS_AUTORADIOBUTTON, 0, 96, g_y, 80, 22, ID_TTS_MODE_VOICE);
    mk(s, L"BUTTON", L"文字+语音", WS_CHILD | WS_VISIBLE | BS_AUTORADIOBUTTON, 0, 180, g_y, 90, 22, ID_TTS_MODE_BOTH);
    mk(s, L"BUTTON", L"临时音频自动清理", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 0, 282, g_y, 130, 22, ID_TTS_CLEANUP);
    g_y += 28;
}

static void build_quota(PanelState& s) {
    SECTION(L"限额降级");
    label(s, L"Token 限额", 12, g_y, 80, 18);
    s.C(ID_QUOTA_LIMIT) = mk(s, L"EDIT", L"1000000", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_NUMBER, 0, 96, g_y, 96, 22, ID_QUOTA_LIMIT);
    label(s, L"已消耗", 204, g_y, 50, 18);
    s.C(ID_QUOTA_CONSUMED) = mk(s, L"EDIT", L"0", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_READONLY, 0, 254, g_y, 96, 22, ID_QUOTA_CONSUMED);
    label(s, L"状态", 362, g_y, 40, 18);
    s.C(ID_QUOTA_INDICATOR) = label(s, L"远程", 400, g_y, 60, 18, ID_QUOTA_INDICATOR);
    g_y += 30;
}

static void build_vision(PanelState& s) {
    SECTION(L"识图 / SOLO");
    mk(s, L"BUTTON", L"启用本地 YOLO 识图", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 0, 12, g_y, 140, 22, ID_VIS_YOLO);
    label(s, L"状态", 238, g_y, 40, 18);
    s.C(ID_VIS_INDICATOR) = label(s, L"云端", 278, g_y, 60, 18, ID_VIS_INDICATOR);
    g_y += 28;
    mk(s, L"BUTTON", L"SOLO 本地语义(基线+YOLO)", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 0, 12, g_y, 200, 22, ID_VIS_SOLO);
    g_y += 28;
    label(s, L"venv python", 12, g_y, 78, 18);
    s.C(ID_VIS_SOLO_PY) = mk(s, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_BORDER, 0, 92, g_y, 200, 22, ID_VIS_SOLO_PY);
    g_y += 28;
    label(s, L"YOLO 模型", 12, g_y, 78, 18);
    s.C(ID_VIS_SOLO_YOLO) = mk(s, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_BORDER, 0, 92, g_y, 200, 22, ID_VIS_SOLO_YOLO);
    label(s, L"超时(ms)", 302, g_y, 60, 18);
    s.C(ID_VIS_TIMEOUT) = mk(s, L"EDIT", L"8000", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_NUMBER, 0, 364, g_y, 56, 22, ID_VIS_TIMEOUT);
    g_y += 30;
}

static void build_media(PanelState& s) {
    SECTION(L"媒体 / SOLO");
    mk(s, L"BUTTON", L"启用媒体处理", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 0, 12, g_y, 110, 22, ID_MEDIA_ENABLE);
    mk(s, L"BUTTON", L"收到即自动回发", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 0, 128, g_y, 120, 22, ID_MEDIA_AUTO_REPLY);
    g_y += 28;
    label(s, L"处理操作", 12, g_y, 60, 18);
    s.C(ID_MEDIA_OP) = mk(s, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST,
                           0, 80, g_y, 120, 200, ID_MEDIA_OP);
    label(s, L"目标宽", 210, g_y, 60, 18);
    s.C(ID_MEDIA_W) = mk(s, L"EDIT", L"320", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_NUMBER, 0, 268, g_y, 60, 22, ID_MEDIA_W);
    label(s, L"水印", 338, g_y, 36, 18);
    s.C(ID_MEDIA_WM) = mk(s, L"EDIT", L"NAI-BOT", WS_CHILD | WS_VISIBLE | WS_BORDER, 0, 372, g_y, 84, 22, ID_MEDIA_WM);
    g_y += 28;
    mk(s, L"BUTTON", L"临时文件自动清理", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 0, 12, g_y, 140, 22, ID_MEDIA_CLEANUP);
    g_y += 30;
    label(s, L"QQ 里发: @media [resize/灰度/翻转/水印/回发] 处理并回发最近一张图片或动态图.",
          12, g_y, 460, 16, 0);
    g_y += 20;
}

static void build_headless(PanelState& s) {
    SECTION(L"无头桌面");
    mk(s, L"BUTTON", L"自动启用无头模式", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 0, 12, g_y, 140, 22, ID_HEADLESS_AUTO);
    label(s, L"虚拟宽", 160, g_y, 50, 18);
    s.C(ID_HEADLESS_W) = mk(s, L"EDIT", L"1280", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_NUMBER, 0, 212, g_y, 60, 22, ID_HEADLESS_W);
    label(s, L"高", 282, g_y, 30, 18);
    s.C(ID_HEADLESS_H) = mk(s, L"EDIT", L"720", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_NUMBER, 0, 310, g_y, 60, 22, ID_HEADLESS_H);
    label(s, L"运行状态", 380, g_y, 50, 18);
    s.C(ID_HEADLESS_STATUS) = label(s, L"-", 432, g_y, 40, 18, ID_HEADLESS_STATUS);
    g_y += 30;
}

static void build_mcp(PanelState& s) {
    SECTION(L"MCP 能力（桌面 + 浏览器）");
    mk(s, L"BUTTON", L"启用桌面操控(截图/鼠标/键盘)", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 0, 12, g_y, 200, 22, ID_MCP_ENABLE);
    mk(s, L"BUTTON", L"立即截图", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 220, g_y, 70, 22, ID_MCP_CAPTURE);
    label(s, L"状态", 298, g_y, 34, 18);
    s.C(ID_MCP_STATUS) = label(s, L"-", 334, g_y, 130, 18, ID_MCP_STATUS);
    g_y += 30;
    // Surface the MCP catalog in the frontend: one click lists every tool the
    // model can actually call (desktop control + full browser environment).
    mk(s, L"BUTTON", L"查看 MCP 工具清单", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 12, g_y, 150, 22, ID_MCP_LIST);
    label(s, L"（桌面 + 浏览器工具，点击可查看 AI 可调用的全部工具）", 12, g_y, 320, 16, 0);
    g_y += 30;
    label(s, L"QQ 里发: @desktop screenshot / move 100 100 / click / type 你好 / hotkey ctrl+c", 12, g_y, 460, 16, 0);
    g_y += 22;
    label(s, L"QQ 里发: @browser search 关键词 / fetch 网址 / shot / download / read / save", 12, g_y, 460, 16, 0);
    g_y += 22;
    label(s, L"QQ 里发: @moment 内容（发 QQ 空间动态）", 12, g_y, 460, 16, 0);
    g_y += 22;
}

static void build_llm(PanelState& s) {
    SECTION(L"模型（API / 本地）");
    label(s, L"DeepSeek API Key", 12, g_y, 110, 18);
    s.C(ID_DS_KEY) = mk(s, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_BORDER, 0, 128, g_y - 2, 330, 22, ID_DS_KEY);
    g_y += 26;
    label(s, L"· 接入真实 DeepSeek v1, 只需填 key(其余用默认)。", 12, g_y, 460, 16, 0);
    g_y += 22;
    label(s, L"本地服务地址", 12, g_y, 90, 18);
    s.C(ID_LOCAL_BASE) = mk(s, L"EDIT", L"http://127.0.0.1:8080/v1/chat/completions",
                            WS_CHILD | WS_VISIBLE | WS_BORDER, 0, 104, g_y - 2, 360, 22, ID_LOCAL_BASE);
    g_y += 30;
    label(s, L"本地模型名", 12, g_y, 76, 18);
    s.C(ID_LOCAL_MODEL) = mk(s, L"EDIT", L"local-model", WS_CHILD | WS_VISIBLE | WS_BORDER, 0, 90, g_y - 2, 120, 22, ID_LOCAL_MODEL);
    label(s, L"当前后端", 226, g_y, 56, 18);
    s.C(ID_LLM_INDICATOR) = label(s, L"远程", 282, g_y, 80, 18, ID_LLM_INDICATOR);
    g_y += 30;
    label(s, L"GGUF 路径(嵌入)", 12, g_y, 110, 18);
    s.C(ID_LOCAL_PATH) = mk(s, L"EDIT", L"models/llama2-chat-1b.Q4_K_M.gguf",
                            WS_CHILD | WS_VISIBLE | WS_BORDER, 0, 124, g_y - 2, 340, 22, ID_LOCAL_PATH);
    g_y += 30;
}

static void build_qq(PanelState& s) {
    SECTION(L"QQ 凭据");
    label(s, L"AppID", 12, g_y, 46, 18);
    s.C(ID_QQ_APPID) = mk(s, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_BORDER, 0, 58, g_y, 96, 22, ID_QQ_APPID);
    label(s, L"AppSecret", 164, g_y, 62, 18);
    s.C(ID_QQ_SECRET) = mk(s, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_BORDER, 0, 228, g_y, 170, 22, ID_QQ_SECRET);
    g_y += 30;
    label(s, L"Token(官方机器人)", 12, g_y, 100, 18);
    s.C(ID_QQ_TOKEN) = mk(s, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_BORDER, 0, 116, g_y, 160, 22, ID_QQ_TOKEN);
    label(s, L"授权", 286, g_y, 30, 18);
    s.C(ID_QQ_INDICATOR) = label(s, L"未授权", 318, g_y, 50, 18, ID_QQ_INDICATOR);
    g_y += 30;
    label(s, L"获取方式: QQ 开放平台 -> 创建机器人应用, 取得 AppID/AppSecret/Token 填入即可.",
          12, g_y, 460, 16, 0);
    g_y += 20;
    label(s, L"官方机器人 API 不支持扫码登录; 个人号扫码(OneBot/NTQQ)属非官方协议, 有封号风险, 本项目仅走官方 API.",
          12, g_y, 460, 30, 0);
    g_y += 24;
}

static void get_text(HWND h, std::string& out) {
    int len = GetWindowTextLengthW(h);
    std::wstring w(static_cast<size_t>(len) + 1, L'\0');
    GetWindowTextW(h, w.data(), len + 1);
    w.resize(static_cast<size_t>(len));
    out.assign(w.begin(), w.end());
}

static void set_track(PanelState& s, int id, int min, int max, int val) {
    HWND h = s.C(id);
    SendMessageW(h, TBM_SETRANGE, TRUE, MAKELONG(min, max));
    SendMessageW(h, TBM_SETPOS, TRUE, val);
}
static int get_track(PanelState& s, int id) {
    return static_cast<int>(SendMessageW(s.C(id), TBM_GETPOS, 0, 0));
}

// Load current cfg_ values into the controls.
static void refresh(PanelState& s, AppConfig& cfg) {
    set_track(s, ID_CTX_THRESHOLD, 500, 10000, static_cast<int>(cfg.ctx_token_threshold));
    set_track(s, ID_VOCAB_MAX, 64, 4096, static_cast<int>(cfg.vocab_max_entries));
    set_track(s, ID_PHRASE_COOLDOWN, 5, 600, cfg.phrase_mining_cooldown_sec);
    set_track(s, ID_TTS_SPEED, 50, 200, static_cast<int>(cfg.tts.speed * 100.0));
    set_track(s, ID_TTS_VOLUME, 0, 100, cfg.tts.volume);

    SendMessageW(s.C(ID_AUTO_REPLY), BM_SETCHECK, cfg.auto_reply_enabled ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(s.C(ID_TIMED_ENABLE), BM_SETCHECK, cfg.timed_message_enabled ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(s.C(ID_RESET_ENABLE), BM_SETCHECK, cfg.daily_reset_enabled ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(s.C(ID_DC_ENABLE), BM_SETCHECK, cfg.daily_compress_enabled ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(s.C(ID_CTX_DUMP), BM_SETCHECK, cfg.context_dump_enabled ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(s.C(ID_TIMED_VOICE), BM_SETCHECK, cfg.timed_voice_enabled ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(s.C(ID_DIARY), BM_SETCHECK, cfg.diary_enabled ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(s.C(ID_TTS_ENABLE), BM_SETCHECK, cfg.tts.enabled ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(s.C(ID_TTS_CLEANUP), BM_SETCHECK, cfg.tts.audio_cleanup_enabled ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(s.C(ID_VIS_YOLO), BM_SETCHECK, cfg.vision.local_yolo_enabled ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(s.C(ID_VIS_SOLO), BM_SETCHECK, cfg.vision.solo_semantic_enabled ? BST_CHECKED : BST_UNCHECKED, 0);
    SetWindowTextW(s.C(ID_VIS_SOLO_PY), std::wstring(cfg.vision.solo_python.begin(), cfg.vision.solo_python.end()).c_str());
    SetWindowTextW(s.C(ID_VIS_SOLO_YOLO), std::wstring(cfg.vision.solo_yolo_model.begin(), cfg.vision.solo_yolo_model.end()).c_str());
    SendMessageW(s.C(ID_HEADLESS_AUTO), BM_SETCHECK, cfg.headless.auto_enabled ? BST_CHECKED : BST_UNCHECKED, 0);

    // Media / SOLO.
    SendMessageW(s.C(ID_MEDIA_ENABLE), BM_SETCHECK, cfg.media.enabled ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(s.C(ID_MEDIA_AUTO_REPLY), BM_SETCHECK, cfg.media.auto_reply ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(s.C(ID_MEDIA_CLEANUP), BM_SETCHECK, cfg.media.temp_cleanup_enabled ? BST_CHECKED : BST_UNCHECKED, 0);
    ComboBox_ResetContent(s.C(ID_MEDIA_OP));
    ComboBox_AddString(s.C(ID_MEDIA_OP), L"resize");
    ComboBox_AddString(s.C(ID_MEDIA_OP), L"grayscale");
    ComboBox_AddString(s.C(ID_MEDIA_OP), L"flip");
    ComboBox_AddString(s.C(ID_MEDIA_OP), L"watermark");
    ComboBox_AddString(s.C(ID_MEDIA_OP), L"none");
    int oi = (cfg.media.process_op == "grayscale") ? 1 : (cfg.media.process_op == "flip") ? 2
          : (cfg.media.process_op == "watermark") ? 3 : (cfg.media.process_op == "none") ? 4 : 0;
    ComboBox_SetCurSel(s.C(ID_MEDIA_OP), oi);
    SetWindowTextW(s.C(ID_MEDIA_W), std::to_wstring(cfg.media.resize_width).c_str());
    SetWindowTextW(s.C(ID_MEDIA_WM), std::wstring(cfg.media.watermark_text.begin(), cfg.media.watermark_text.end()).c_str());

    // Startup mode combo: index 0 = API (DeepSeek), 1 = local LLM.
    ComboBox_ResetContent(s.C(ID_LLM_MODE));
    ComboBox_AddString(s.C(ID_LLM_MODE), L"API (DeepSeek)");
    ComboBox_AddString(s.C(ID_LLM_MODE), L"本地 LLM");
    ComboBox_SetCurSel(s.C(ID_LLM_MODE), cfg.llm_mode == "local" ? 1 : 0);

    // Voice combo.
    ComboBox_ResetContent(s.C(ID_TTS_VOICE));
    ComboBox_AddString(s.C(ID_TTS_VOICE), L"female");
    ComboBox_AddString(s.C(ID_TTS_VOICE), L"male");
    ComboBox_AddString(s.C(ID_TTS_VOICE), L"young");
    ComboBox_AddString(s.C(ID_TTS_VOICE), L"loli");
    int vi = (cfg.tts.voice == "male") ? 1 : (cfg.tts.voice == "young") ? 2 : (cfg.tts.voice == "loli") ? 3 : 0;
    ComboBox_SetCurSel(s.C(ID_TTS_VOICE), vi);

    // Send mode radio.
    int mode = (cfg.tts.send_mode == "voice") ? 1 : (cfg.tts.send_mode == "text_voice") ? 2 : 0;
    CheckRadioButton(s.hwnd, ID_TTS_MODE_TEXT, ID_TTS_MODE_BOTH, ID_TTS_MODE_TEXT + mode);

    // Numeric edits.
    SetWindowTextW(s.C(ID_TIMED_MIN), std::to_wstring(cfg.timed_min_interval_sec).c_str());
    SetWindowTextW(s.C(ID_TIMED_MAX), std::to_wstring(cfg.timed_max_interval_sec).c_str());
    SetWindowTextW(s.C(ID_RESET_TIME), std::wstring(cfg.daily_reset_hhmm.begin(), cfg.daily_reset_hhmm.end()).c_str());
    SetWindowTextW(s.C(ID_DC_TIME), std::wstring(cfg.daily_compress_hhmm.begin(), cfg.daily_compress_hhmm.end()).c_str());
    SetWindowTextW(s.C(ID_STATUS_TEXT), std::wstring(cfg.bot_status.begin(), cfg.bot_status.end()).c_str());
    SetWindowTextW(s.C(ID_QUOTA_LIMIT), std::to_wstring(cfg.quota.token_limit).c_str());
    SetWindowTextW(s.C(ID_QUOTA_CONSUMED), std::to_wstring(cfg.quota.consumed_tokens).c_str());
    SetWindowTextW(s.C(ID_VIS_MODEL), std::wstring(cfg.vision.yolo_model_path.begin(), cfg.vision.yolo_model_path.end()).c_str());
    SetWindowTextW(s.C(ID_VIS_TIMEOUT), std::to_wstring(cfg.vision.timeout_ms).c_str());
    SetWindowTextW(s.C(ID_HEADLESS_W), std::to_wstring(cfg.headless.virtual_width).c_str());
    SetWindowTextW(s.C(ID_HEADLESS_H), std::to_wstring(cfg.headless.virtual_height).c_str());
    SetWindowTextW(s.C(ID_PERSONA), std::wstring(cfg.persona.begin(), cfg.persona.end()).c_str());

    // LLM: only the API key is shown for DeepSeek (base/model/max_tokens use defaults).
    SetWindowTextW(s.C(ID_DS_KEY), std::wstring(cfg.deepseek_api_key.begin(), cfg.deepseek_api_key.end()).c_str());
    SetWindowTextW(s.C(ID_LOCAL_BASE), std::wstring(cfg.local_llm_base.begin(), cfg.local_llm_base.end()).c_str());
    SetWindowTextW(s.C(ID_LOCAL_MODEL), std::wstring(cfg.local_llm_model.begin(), cfg.local_llm_model.end()).c_str());
    SetWindowTextW(s.C(ID_LOCAL_PATH), std::wstring(cfg.local_model_path.begin(), cfg.local_model_path.end()).c_str());

    // QQ credentials.
    SetWindowTextW(s.C(ID_QQ_APPID), std::wstring(cfg.qq_app_id.begin(), cfg.qq_app_id.end()).c_str());
    SetWindowTextW(s.C(ID_QQ_SECRET), std::wstring(cfg.qq_app_secret.begin(), cfg.qq_app_secret.end()).c_str());
    SetWindowTextW(s.C(ID_QQ_TOKEN), std::wstring(cfg.qq_token.begin(), cfg.qq_token.end()).c_str());
    SendMessageW(s.C(ID_MCP_ENABLE), BM_SETCHECK, cfg.desktop_mcp_enabled ? BST_CHECKED : BST_UNCHECKED, 0);
}

// Write current control values back into cfg_, then notify the pipeline.
static void collect(PanelState& s, AppConfig& cfg) {
    std::string tmp;
    get_text(s.C(ID_PERSONA), tmp); cfg.persona = tmp;
    cfg.auto_reply_enabled = (SendMessageW(s.C(ID_AUTO_REPLY), BM_GETCHECK, 0, 0) == BST_CHECKED);
    cfg.timed_message_enabled = (SendMessageW(s.C(ID_TIMED_ENABLE), BM_GETCHECK, 0, 0) == BST_CHECKED);
    get_text(s.C(ID_TIMED_MIN), tmp); try { cfg.timed_min_interval_sec = std::stoi(tmp); } catch (...) {}
    get_text(s.C(ID_TIMED_MAX), tmp); try { cfg.timed_max_interval_sec = std::stoi(tmp); } catch (...) {}
    cfg.daily_reset_enabled = (SendMessageW(s.C(ID_RESET_ENABLE), BM_GETCHECK, 0, 0) == BST_CHECKED);
    get_text(s.C(ID_RESET_TIME), tmp); cfg.daily_reset_hhmm = tmp;
    cfg.daily_compress_enabled = (SendMessageW(s.C(ID_DC_ENABLE), BM_GETCHECK, 0, 0) == BST_CHECKED);
    get_text(s.C(ID_DC_TIME), tmp); cfg.daily_compress_hhmm = tmp;
    cfg.context_dump_enabled = (SendMessageW(s.C(ID_CTX_DUMP), BM_GETCHECK, 0, 0) == BST_CHECKED);
    cfg.timed_voice_enabled = (SendMessageW(s.C(ID_TIMED_VOICE), BM_GETCHECK, 0, 0) == BST_CHECKED);
    cfg.diary_enabled = (SendMessageW(s.C(ID_DIARY), BM_GETCHECK, 0, 0) == BST_CHECKED);
    get_text(s.C(ID_STATUS_TEXT), tmp); cfg.bot_status = tmp;
    cfg.ctx_token_threshold = static_cast<size_t>(get_track(s, ID_CTX_THRESHOLD));
    cfg.vocab_max_entries = static_cast<size_t>(get_track(s, ID_VOCAB_MAX));
    cfg.phrase_mining_cooldown_sec = get_track(s, ID_PHRASE_COOLDOWN);
    cfg.tts.enabled = (SendMessageW(s.C(ID_TTS_ENABLE), BM_GETCHECK, 0, 0) == BST_CHECKED);
    int vi = ComboBox_GetCurSel(s.C(ID_TTS_VOICE));
    cfg.tts.voice = (vi == 1) ? "male" : (vi == 2) ? "young" : (vi == 3) ? "loli" : "female";
    cfg.tts.speed = get_track(s, ID_TTS_SPEED) / 100.0;
    cfg.tts.volume = get_track(s, ID_TTS_VOLUME);
    int mode = 0;
    if (SendMessageW(s.C(ID_TTS_MODE_VOICE), BM_GETCHECK, 0, 0) == BST_CHECKED) mode = 1;
    else if (SendMessageW(s.C(ID_TTS_MODE_BOTH), BM_GETCHECK, 0, 0) == BST_CHECKED) mode = 2;
    cfg.tts.send_mode = (mode == 1) ? "voice" : (mode == 2) ? "text_voice" : "text";
    cfg.tts.audio_cleanup_enabled = (SendMessageW(s.C(ID_TTS_CLEANUP), BM_GETCHECK, 0, 0) == BST_CHECKED);
    get_text(s.C(ID_QUOTA_LIMIT), tmp); try { cfg.quota.token_limit = std::stoll(tmp); } catch (...) {}
    cfg.vision.local_yolo_enabled = (SendMessageW(s.C(ID_VIS_YOLO), BM_GETCHECK, 0, 0) == BST_CHECKED);
    cfg.vision.solo_semantic_enabled = (SendMessageW(s.C(ID_VIS_SOLO), BM_GETCHECK, 0, 0) == BST_CHECKED);
    get_text(s.C(ID_VIS_SOLO_PY), tmp); cfg.vision.solo_python = tmp;
    get_text(s.C(ID_VIS_SOLO_YOLO), tmp); cfg.vision.solo_yolo_model = tmp;
    get_text(s.C(ID_VIS_MODEL), tmp); cfg.vision.yolo_model_path = tmp;
    get_text(s.C(ID_VIS_TIMEOUT), tmp); try { cfg.vision.timeout_ms = std::stoi(tmp); } catch (...) {}
    cfg.headless.auto_enabled = (SendMessageW(s.C(ID_HEADLESS_AUTO), BM_GETCHECK, 0, 0) == BST_CHECKED);
    get_text(s.C(ID_HEADLESS_W), tmp); try { cfg.headless.virtual_width = std::stoi(tmp); } catch (...) {}
    get_text(s.C(ID_HEADLESS_H), tmp); try { cfg.headless.virtual_height = std::stoi(tmp); } catch (...) {}

    cfg.media.enabled = (SendMessageW(s.C(ID_MEDIA_ENABLE), BM_GETCHECK, 0, 0) == BST_CHECKED);
    cfg.media.auto_reply = (SendMessageW(s.C(ID_MEDIA_AUTO_REPLY), BM_GETCHECK, 0, 0) == BST_CHECKED);
    cfg.media.temp_cleanup_enabled = (SendMessageW(s.C(ID_MEDIA_CLEANUP), BM_GETCHECK, 0, 0) == BST_CHECKED);
    int oi = ComboBox_GetCurSel(s.C(ID_MEDIA_OP));
    cfg.media.process_op = (oi == 1) ? "grayscale" : (oi == 2) ? "flip"
                         : (oi == 3) ? "watermark" : (oi == 4) ? "none" : "resize";
    get_text(s.C(ID_MEDIA_W), tmp); try { cfg.media.resize_width = std::stoi(tmp); } catch (...) {}
    get_text(s.C(ID_MEDIA_WM), tmp); cfg.media.watermark_text = tmp;

    // Startup mode (API / local).
    int mi = ComboBox_GetCurSel(s.C(ID_LLM_MODE));
    cfg.llm_mode = (mi == 1) ? "local" : "api";

    // LLM.
    get_text(s.C(ID_DS_KEY), tmp); cfg.deepseek_api_key = tmp;
    get_text(s.C(ID_LOCAL_BASE), tmp); cfg.local_llm_base = tmp;
    get_text(s.C(ID_LOCAL_MODEL), tmp); cfg.local_llm_model = tmp;
    get_text(s.C(ID_LOCAL_PATH), tmp); cfg.local_model_path = tmp;

    // QQ credentials.
    get_text(s.C(ID_QQ_APPID), tmp); cfg.qq_app_id = tmp;
    get_text(s.C(ID_QQ_SECRET), tmp); cfg.qq_app_secret = tmp;
    get_text(s.C(ID_QQ_TOKEN), tmp); cfg.qq_token = tmp;
    cfg.desktop_mcp_enabled = (SendMessageW(s.C(ID_MCP_ENABLE), BM_GETCHECK, 0, 0) == BST_CHECKED);
}

// Set the header run-state (● 运行中 / ● 未启动) and repaint its color.
static void set_run_state(PanelState& s, bool started) {
    s.started = started;
    SetWindowTextW(s.run_hwnd, started ? L"● 运行中" : L"● 未启动");
    set_ind(s, s.run_hwnd, started ? kGood : kWarn);
    if (s.run_hwnd) InvalidateRect(s.run_hwnd, nullptr, TRUE);
}

// Live status readout (consumed tokens, degradation, indicators).
static void update_status(PanelState& s, AppConfig& cfg) {
    SetWindowTextW(s.C(ID_QUOTA_CONSUMED), std::to_wstring(cfg.quota.consumed_tokens).c_str());
    bool deg = cfg.quota.token_limit > 0 && cfg.quota.consumed_tokens >= cfg.quota.token_limit;
    SetWindowTextW(s.C(ID_QUOTA_INDICATOR), deg ? L"本地降级" : L"远程");
    SetWindowTextW(s.C(ID_VIS_INDICATOR), cfg.vision.local_yolo_enabled ? L"本地YOLO" : L"云端");
    SetWindowTextW(s.C(ID_HEADLESS_STATUS), cfg.headless.auto_enabled ? L"无头运行中" : L"关");

    // LLM mode indicator: degradation forces local; else startup dropdown rules.
    std::wstring llm_mode;
    if (deg) llm_mode = L"本地降级";
    else if (cfg.llm_mode == "local") llm_mode = L"本地";
    else llm_mode = L"远程";
    SetWindowTextW(s.C(ID_LLM_INDICATOR), llm_mode.c_str());

    bool qq_ok = !cfg.qq_token.empty() && !cfg.qq_app_id.empty();
    SetWindowTextW(s.C(ID_QQ_INDICATOR), qq_ok ? L"已授权" : L"未授权");
    SetWindowTextW(s.C(ID_MCP_STATUS), cfg.desktop_mcp_enabled ? L"已启用" : L"已停用");

    wchar_t buf[32];
    swprintf_s(buf, L"%d", static_cast<int>(cfg.ctx_token_threshold)); SetWindowTextW(s.L(ID_LABEL_CTX_VAL), buf);
    swprintf_s(buf, L"%d", static_cast<int>(cfg.vocab_max_entries)); SetWindowTextW(s.L(ID_LABEL_VOCAB_VAL), buf);
    swprintf_s(buf, L"%d", cfg.phrase_mining_cooldown_sec); SetWindowTextW(s.L(ID_LABEL_PHRASE_VAL), buf);
    swprintf_s(buf, L"%.1fx", cfg.tts.speed); SetWindowTextW(s.L(ID_LABEL_SPEED_VAL), buf);
    swprintf_s(buf, L"%d", cfg.tts.volume); SetWindowTextW(s.L(ID_LABEL_VOLUME_VAL), buf);
}

// Scroll the whole client: shift every child window by dy.
static void scroll_children(HWND hwnd, int dy) {
    if (dy == 0) return;
    HWND child = GetWindow(hwnd, GW_CHILD);
    while (child) {
        RECT r{};
        GetWindowRect(child, &r);
        POINT pt{ r.left, r.top };
        ScreenToClient(hwnd, &pt);
        SetWindowPos(child, nullptr, pt.x, pt.y + dy, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
        child = GetNextWindow(child, GW_HWNDNEXT);
    }
}

static void update_scroll(PanelState& s) {
    SCROLLINFO si{};
    si.cbSize = sizeof(si);
    si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
    si.nMin = 0;
    si.nMax = s.scroll_range;
    si.nPage = static_cast<UINT>(s.view_h > 0 ? s.view_h : 1);
    si.nPos = s.scroll_pos;
    SetScrollInfo(s.hwnd, SB_VERT, &si, TRUE);
}

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    PanelState* st = g_state;
    if (!st) return DefWindowProcW(hwnd, msg, wp, lp);
    switch (msg) {
        case WM_CREATE: return 0;

        case WM_SIZE: {
            st->view_h = HIWORD(lp);
            st->scroll_range = std::max(0, st->content_h - st->view_h);
            if (st->scroll_pos > st->scroll_range) st->scroll_pos = st->scroll_range;
            update_scroll(*st);
            return 0;
        }
        case WM_VSCROLL: {
            int newpos = st->scroll_pos;
            switch (LOWORD(wp)) {
                case SB_LINEUP:   newpos -= 14; break;
                case SB_LINEDOWN: newpos += 14; break;
                case SB_PAGEUP:   newpos -= st->view_h; break;
                case SB_PAGEDOWN: newpos += st->view_h; break;
                case SB_TOP:      newpos = 0; break;
                case SB_BOTTOM:   newpos = st->scroll_range; break;
                case SB_THUMBPOSITION:
                case SB_THUMBTRACK: newpos = HIWORD(wp); break;
                default: return 0;
            }
            newpos = std::max(0, std::min(st->scroll_range, newpos));
            int dy = st->scroll_pos - newpos;
            st->scroll_pos = newpos;
            update_scroll(*st);
            scroll_children(hwnd, dy);
            return 0;
        }
        case WM_MOUSEWHEEL: {
            int delta = GET_WHEEL_DELTA_WPARAM(wp);
            int newpos = st->scroll_pos - (delta / WHEEL_DELTA) * 14;
            newpos = std::max(0, std::min(st->scroll_range, newpos));
            int dy = st->scroll_pos - newpos;
            st->scroll_pos = newpos;
            update_scroll(*st);
            scroll_children(hwnd, dy);
            return 0;
        }
        case WM_TIMER:
            update_status(*st, *st->self->config());
            return 0;
        case WM_HSCROLL:
            // Trackbar changes (horizontal sliders) -> persist + live-update.
            collect(*st, *st->self->config());
            st->self->notify_config_changed();
            update_status(*st, *st->self->config());
            return 0;
        case WM_CTLCOLORSTATIC: {
            HDC dc = reinterpret_cast<HDC>(wp);
            HWND h = reinterpret_cast<HWND>(lp);
            COLORREF ic{};
            if (get_ind(*st, h, ic)) {
                SetTextColor(dc, ic);
                SetBkColor(dc, kBg);
                return reinterpret_cast<LRESULT>(st->bg_brush);
            }
            if (is_section(*st, h)) {
                SetTextColor(dc, RGB(0xFF, 0xFF, 0xFF));
                SetBkColor(dc, kSection);
                return reinterpret_cast<LRESULT>(st->sec_brush);
            }
            if (h == st->title_hwnd) {
                SetTextColor(dc, kSection);
                SetBkColor(dc, kBg);
                return reinterpret_cast<LRESULT>(st->bg_brush);
            }
            SetTextColor(dc, kText);
            SetBkColor(dc, kBg);
            return reinterpret_cast<LRESULT>(st->bg_brush);
        }
        case WM_CTLCOLORBTN: {
            HDC dc = reinterpret_cast<HDC>(wp);
            SetBkColor(dc, kBg);
            return reinterpret_cast<LRESULT>(st->bg_brush);
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            if (id == ID_START) {
                std::string err;
                bool ok = st->self->start_bot(&err);
                set_run_state(*st, ok);
                if (!ok) {
                    std::wstring msg = L"启动失败";
                    if (!err.empty()) msg = std::wstring(err.begin(), err.end());
                    MessageBoxW(hwnd, msg.c_str(), L"启动", MB_ICONWARNING | MB_OK);
                }
                return 0;
            }
            if (id == ID_STOP) {
                st->self->stop_bot();
                set_run_state(*st, false);
                return 0;
            }
            if (id == ID_MANUAL_RESET) {
                st->self->notify_manual_reset();
                return 0;
            }
            if (id == ID_MCP_ENABLE || id == ID_LLM_MODE) {
                collect(*st, *st->self->config());
                st->self->notify_config_changed();
                update_status(*st, *st->self->config());
                return 0;
            }
            if (id == ID_MCP_LIST) {
                // Frontend disclosure: list every tool the AI can actually call
                // (desktop control + full browser environment + QQ moment).
                std::wstring body;
                int total = 0;
                DesktopMCP dm(st->self->config()->desktop_mcp_enabled);
                for (const auto& t : dm.list_tools()) {
                    body += L"• " + u8_to_w(t.name);
                    if (!t.description.empty()) body += L"  —  " + u8_to_w(t.description);
                    body += L"\r\n";
                    ++total;
                }
                BrowserMCP bm(st->self->config()->browser_enabled);
                for (const auto& t : bm.list_tools()) {
                    body += L"• " + u8_to_w(t.name);
                    if (!t.description.empty()) body += L"  —  " + u8_to_w(t.description);
                    body += L"\r\n";
                    ++total;
                }
                body += L"• qq_moment  —  发布 QQ 空间动态（文字）\r\n";
                ++total;
                body = L"共 " + std::to_wstring(total) + L" 个工具（MCP 函数调用面）：\r\n\r\n" + body;
                MessageBoxW(hwnd, body.c_str(), L"MCP 工具清单", MB_ICONINFORMATION | MB_OK);
                return 0;
            }
            if (id == ID_MCP_CAPTURE) {
                DesktopMCP mcp(true);
                std::string r = mcp.capture_png("cache/desktop.png");
                SetWindowTextW(st->C(ID_MCP_STATUS),
                               std::wstring(r.begin(), r.end()).c_str());
                return 0;
            }
            if (HIWORD(wp) == EN_KILLFOCUS) {
                collect(*st, *st->self->config());
                st->self->notify_config_changed();
                return 0;
            }
            if (id >= ID_AUTO_REPLY && id <= ID_HEADLESS_H) {
                collect(*st, *st->self->config());
                st->self->notify_config_changed();
            }
            if (id >= ID_MEDIA_ENABLE && id <= ID_MEDIA_CLEANUP) {
                collect(*st, *st->self->config());
                st->self->notify_config_changed();
            }
            return 0;
        }
        case WM_DESTROY:
            KillTimer(hwnd, 1);
            PostQuitMessage(0);
            return 0;
        default: break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void ControlPanel::run() {
    if (!cfg_) { Logger::warn("gui", "ControlPanel::run called without config"); return; }
    HINSTANCE hinst = GetModuleHandleW(nullptr);

    INITCOMMONCONTROLSEX icc{};
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_BAR_CLASSES | ICC_STANDARD_CLASSES;
    InitCommonControlsEx(&icc);

    PanelState state{};
    state.self = this;
    state.hinst = hinst;
    g_state = &state;

    // Themed resources.
    state.bg_brush  = CreateSolidBrush(kBg);
    state.sec_brush = CreateSolidBrush(kSection);
    state.base_font = CreateFontW(-15, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                                  OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                  DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    state.sec_font  = CreateFontW(-16, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET,
                                  OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                  DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    state.title_font = CreateFontW(-21, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET,
                                   OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                   DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");

    WNDCLASSW wc{};
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = hinst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = state.bg_brush;
    wc.lpszClassName = L"NaiControlPanel";
    RegisterClassW(&wc);

    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"NAI QQ Bot — Control Panel",
                                WS_OVERLAPPEDWINDOW | WS_VISIBLE | WS_VSCROLL,
                                CW_USEDEFAULT, CW_USEDEFAULT, 500, 780,
                                nullptr, nullptr, hinst, nullptr);
    if (!hwnd) { Logger::error("gui", "CreateWindowEx failed"); g_state = nullptr; return; }
    state.hwnd = hwnd;

    // Build controls (top -> bottom).
    g_y = 12;
    build_header(state);
    build_start(state);
    build_persona(state);
    build_auto(state);
    build_reset(state);
    build_context(state);
    build_tts(state);
    build_quota(state);
    build_vision(state);
    build_media(state);
    build_headless(state);
    build_mcp(state);
    build_llm(state);
    build_qq(state);

    refresh(state, *cfg_);
    update_status(state, *cfg_);
    set_run_state(state, false);

    // Scrolling geometry.
    state.content_h = g_y + 24;
    RECT cr{};
    GetClientRect(hwnd, &cr);
    state.view_h = cr.bottom;
    state.scroll_range = std::max(0, state.content_h - state.view_h);
    update_scroll(state);

    SetTimer(hwnd, 1, 1000, nullptr);

    // Modal message loop.
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    KillTimer(hwnd, 1);
    g_state = nullptr;

    if (state.title_font) DeleteObject(state.title_font);
    if (state.sec_font) DeleteObject(state.sec_font);
    if (state.base_font) DeleteObject(state.base_font);
    if (state.sec_brush) DeleteObject(state.sec_brush);
    if (state.bg_brush) DeleteObject(state.bg_brush);
}

} // namespace nai

#else // !(_WIN32 && NAI_BUILD_GUI)

namespace nai {
void ControlPanel::run() {
    // Headless / non-GUI build: no panel. Bot runs configured via JSON.
}
}
#endif // platform
