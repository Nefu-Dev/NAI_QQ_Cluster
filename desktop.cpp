// ============================================================================
// desktop.cpp — DesktopMCP (Win32 screenshot + input injection)
// ============================================================================
#include "desktop.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <oaidl.h>
#include <gdiplus.h>
#include <tlhelp32.h>
#include <shellapi.h>
#include <mmsystem.h>
#include <cctype>
#include <sstream>
#include <cstdlib>
#include <mutex>
#include <atomic>
#include <fstream>
#include "solo.h"
#include "utils.h"
#include "http.h"
#include "json_min.h"

namespace nai {

using namespace Gdiplus;
using nlohmann::json;

// GDI+ must be initialized ONCE per process. Repeated per-capture
// Start/Shutdown raced with the headless/GUI GDI+ usage and made PNG encoding
// fail intermittently ("ERR:png encode failed"). Keep a single token, never
// shut it down (released at process exit).
static std::once_flag g_gdiplus_once;
static ULONG_PTR g_gdiplus_token = 0;
static std::atomic<unsigned> g_pic_seq{0};
static void gdiplus_ensure() {
    std::call_once(g_gdiplus_once, [] {
        GdiplusStartupInput in;
        if (GdiplusStartup(&g_gdiplus_token, &in, nullptr) != Ok) g_gdiplus_token = 0;
    });
}

// Split into whitespace-separated tokens.
std::vector<std::string> split_ws(const std::string& s) {
    std::vector<std::string> out;
    std::istringstream in(s);
    std::string tok;
    while (in >> tok) out.push_back(tok);
    return out;
}

// ---------------------------------------------------------------------------
// JSON argument helpers. DeepSeek's function-calling passes arguments as a
// JSON object (e.g. {"x":100,"y":200}); the old tools assumed space-separated
// text, which silently parsed JSON into garbage ("invalid region", "saved:{}",
// wrong paths -> AI could not send images). These helpers read the JSON field
// first and fall back to the legacy whitespace token at 'idx' so @desktop
// manual commands keep working.
// ---------------------------------------------------------------------------
static int arg_int(const std::string& args, const char* key, int idx, int def) {
    try {
        json j = json::parse(args);
        if (j.is_object() && j.contains(key)) {
            if (j[key].is_number_integer()) return j[key].get<int>();
            if (j[key].is_number()) return static_cast<int>(j[key].get<double>());
            return def;
        }
    } catch (...) {}
    auto t = split_ws(args);
    return (static_cast<int>(t.size()) > idx) ? std::atoi(t[idx].c_str()) : def;
}

static std::string arg_str(const std::string& args, const char* key, int idx,
                           const std::string& def) {
    try {
        json j = json::parse(args);
        if (j.is_object() && j.contains(key)) {
            if (j[key].is_string()) return j[key].get<std::string>();
            return def;
        }
    } catch (...) {}
    auto t = split_ws(args);
    if (static_cast<int>(t.size()) > idx) return t[idx];
    return def;
}

static bool arg_has(const std::string& args, const char* key) {
    try {
        json j = json::parse(args);
        return j.is_object() && j.contains(key);
    } catch (...) {}
    return false;
}

void DesktopMCP::screen_size(int& w, int& h) {
    w = static_cast<int>(GetSystemMetrics(SM_CXSCREEN));
    h = static_cast<int>(GetSystemMetrics(SM_CYSCREEN));
}

// GDI+ PNG capture of the primary screen.
std::string DesktopMCP::capture_png(const std::string& out_path) const {
    int sw = 0, sh = 0;
    screen_size(sw, sh);
    if (sw <= 0 || sh <= 0) return "ERR:invalid screen size";

    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    HBITMAP bmp = CreateCompatibleBitmap(screen, sw, sh);
    HGDIOBJ old = SelectObject(mem, bmp);
    BitBlt(mem, 0, 0, sw, sh, screen, 0, 0, SRCCOPY);
    // Restore + release the device contexts.
    SelectObject(mem, old);

    gdiplus_ensure();
    if (g_gdiplus_token == 0) {
        DeleteObject(bmp); DeleteDC(mem); ReleaseDC(nullptr, screen);
        return "ERR:gdiplus init failed";
    }

    std::string result;
    Bitmap* gbmp = Bitmap::FromHBITMAP(bmp, nullptr);
    if (gbmp && gbmp->GetLastStatus() == Ok) {
        std::wstring wp(out_path.begin(), out_path.end());
        // PNG encoder CLSID (GDI+): 557CF406-1A04-11D3-9A73-0000F81EF32E.
        CLSID png = {0x557cf406, 0x1a04, 0x11d3, {0x9a, 0x73, 0x00, 0x00, 0xf8, 0x1e, 0xf3, 0x2e}};
        Status st = gbmp->Save(wp.c_str(), &png, nullptr);
        if (st == Ok) {
            std::ostringstream o;
            o << "saved:" << out_path << " size:" << sw << "x" << sh;
            result = o.str();
        } else {
            result = "ERR:png encode failed";
        }
        delete gbmp;
    } else {
        if (gbmp) delete gbmp;
        result = "ERR:bitmap from hdc failed";
    }
    DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    return result;
}

// GDI+ PNG capture of a screen region (x, y, w, h in primary-screen coords).
std::string DesktopMCP::capture_region(const std::string& out_path, int x, int y,
                                       int w, int h) const {
    if (w <= 0 || h <= 0) return "ERR:invalid region";
    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    HBITMAP bmp = CreateCompatibleBitmap(screen, w, h);
    HGDIOBJ old = SelectObject(mem, bmp);
    BitBlt(mem, 0, 0, w, h, screen, x, y, SRCCOPY);
    SelectObject(mem, old);

    gdiplus_ensure();
    if (g_gdiplus_token == 0) {
        DeleteObject(bmp); DeleteDC(mem); ReleaseDC(nullptr, screen);
        return "ERR:gdiplus init failed";
    }
    std::string result;
    Bitmap* gbmp = Bitmap::FromHBITMAP(bmp, nullptr);
    if (gbmp && gbmp->GetLastStatus() == Ok) {
        std::wstring wp(out_path.begin(), out_path.end());
        CLSID png = {0x557cf406, 0x1a04, 0x11d3, {0x9a, 0x73, 0x00, 0x00, 0xf8, 0x1e, 0xf3, 0x2e}};
        Status st = gbmp->Save(wp.c_str(), &png, nullptr);
        if (st == Ok) {
            std::ostringstream o; o << "saved:" << out_path << " size:" << w << "x" << h;
            result = o.str();
        } else result = "ERR:png encode failed";
        delete gbmp;
    } else {
        if (gbmp) delete gbmp;
        result = "ERR:bitmap from hdc failed";
    }
    DeleteObject(bmp);
    DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    return result;
}

std::vector<DesktopToolSpec> DesktopMCP::list_tools() const {
    return {
        {"screenshot", "Capture the primary screen to a PNG file; returns file path and size",
         R"({"type":"object"})"},
        {"screenshot_region", "Capture a screen region to a PNG (x y w h); returns file path",
         R"({"type":"object","properties":{"x":{"type":"integer"},"y":{"type":"integer"},"w":{"type":"integer"},"h":{"type":"integer"}},"required":["x","y","w","h"]})"},
        {"screen_info", "Report screen size, work area and DPI scale", R"({"type":"object"})"},
        {"mouse_pos", "Report the current mouse cursor position", R"({"type":"object"})"},
        {"move", "Move the mouse cursor to absolute screen coordinates (x y)",
         R"({"type":"object","properties":{"x":{"type":"integer"},"y":{"type":"integer"}},"required":["x","y"]})"},
        {"click", "Click at the current cursor position (button: left|right|middle)",
         R"({"type":"object","properties":{"button":{"type":"string"}}})"},
        {"dblclick", "Double-click at the current cursor position", R"({"type":"object"})"},
        {"scroll", "Scroll the wheel (delta lines; positive = down)", R"({"type":"object","properties":{"delta":{"type":"integer"}}})"},
        {"type", "Type a text string", R"({"type":"object","properties":{"text":{"type":"string"}},"required":["text"]})"},
        {"key", "Press a single key (enter, tab, esc, space, a-z, f1..f12, etc.)", R"({"type":"object","properties":{"key":{"type":"string"}},"required":["key"]})"},
        {"hotkey", "Press a combo (e.g. ctrl+c, alt+tab, win+l)", R"({"type":"object","properties":{"combo":{"type":"string"}},"required":["combo"]})"},
        {"window_list", "List visible top-level window titles (max 15)", R"({"type":"object"})"},
        {"window_active", "Report the title of the active foreground window", R"({"type":"object"})"},
        {"window_focus", "Bring a window to the foreground by matching a title substring", R"({"type":"object","properties":{"title":{"type":"string"}},"required":["title"]})"},
        {"clipboard_get", "Read the clipboard as text", R"({"type":"object"})"},
        {"clipboard_set", "Write text to the clipboard", R"({"type":"object","properties":{"text":{"type":"string"}},"required":["text"]})"},
        {"volume_get", "Report the system master volume 0-100", R"({"type":"object"})"},
        {"volume_set", "Set the system master volume 0-100", R"({"type":"object","properties":{"volume":{"type":"integer"}},"required":["volume"]})"},
        {"process_list", "List running process names (max 15)", R"({"type":"object"})"},
        {"open_url", "Open a URL in the default browser", R"({"type":"object","properties":{"url":{"type":"string"}},"required":["url"]})"},
        {"sleep_ms", "Pause for N milliseconds (waiting helper)", R"({"type":"object","properties":{"ms":{"type":"integer"}},"required":["ms"]})"},
        {"generate_image", "Generate an image locally from a caption and return the saved file path; the caller must then send the picture to the user. Call this whenever the user asks you to draw, generate, create or send a picture.",
         R"({"type":"object","properties":{"caption":{"type":"string"}},"required":["caption"]})"},
        {"vdesktop_download", "Download a URL into the AI virtual desktop folder (vdesktop/ on local disk); returns saved file path and size",
         R"({"type":"object","properties":{"url":{"type":"string"}},"required":["url"]})"},
        {"vdesktop_list", "List files currently stored in the AI virtual desktop folder", R"({"type":"object"})"},
        {"vdesktop_read", "Read a text file from the AI virtual desktop folder (returns first 800 chars)",
         R"({"type":"object","properties":{"file":{"type":"string"}},"required":["file"]})"},
        {"vdesktop_save", "Save text content as a file in the AI virtual desktop folder (local disk)",
         R"({"type":"object","properties":{"name":{"type":"string"},"content":{"type":"string"}},"required":["name","content"]})"},
        {"vscreen_draw", "在 AI 虚拟屏幕（1280x720 离屏画布）上画画：执行绘图脚本并返回状态。脚本用换行或竖线分隔多条命令。命令：clear #112233；rect x y w h #rrggbb；frame x y w h #rrggbb；rrect x y w h 圆角 #rrggbb；circle x y 半径 #rrggbb；line x1 y1 x2 y2 #rrggbb 线宽；poly x1 y1 x2 y2 ... #rrggbb；text x y 字号 #rrggbb 内容；wrap x y 宽 字号 #rrggbb 自动换行长文本；image x y w h 图片路径；button id x y w h 文案；input id x y w h 提示语。字体会真实渲染中文。画完调用 vscreen_shot 截图发给用户。",
         R"({"type":"object","properties":{"script":{"type":"string"}},"required":["script"]})"},
        {"vscreen_shot", "截取 AI 虚拟屏幕当前画面为 PNG 并自动发给用户（发图/看看你画得怎么样时用）",
         R"({"type":"object","properties":{"path":{"type":"string"}}})"},
        {"vscreen_control", "操作 AI 虚拟屏幕：在画布上移动虚拟指针/点击控件/往输入框打字/查看控件状态。脚本命令：click x y；move x y；type 文本；state；reset。",
         R"({"type":"object","properties":{"script":{"type":"string"}},"required":["script"]})"},
        {"vscreen_state", "查看 AI 虚拟屏幕的当前状态（纯文本：画了哪些命令、有哪些控件、输入框里现在是什么内容），不发图、省流量",
         R"({"type":"object"})"}
    };
}

// --- helpers ----------------------------------------------------------------
static void send_input(UINT type, DWORD wVk = 0, DWORD flags = 0, ULONG_PTR extra = 0) {
    INPUT in = {};
    in.type = type;
    if (type == INPUT_MOUSE) {
        in.mi.dwFlags = flags;
        in.mi.mouseData = static_cast<DWORD>(extra);
    } else if (type == INPUT_KEYBOARD) {
        in.ki.wVk = static_cast<WORD>(wVk);
        in.ki.dwFlags = flags;
    }
    SendInput(1, &in, sizeof(INPUT));
}

// Map a key name to a VK code (subset; enough for automation).
static bool vk_from_name(const std::string& n, WORD& vk) {
    std::string k = n;
    for (auto& c : k) c = static_cast<char>(::tolower(static_cast<unsigned char>(c)));
    if (k == "enter") { vk = VK_RETURN; return true; }
    if (k == "tab") { vk = VK_TAB; return true; }
    if (k == "esc" || k == "escape") { vk = VK_ESCAPE; return true; }
    if (k == "space") { vk = VK_SPACE; return true; }
    if (k == "backspace") { vk = VK_BACK; return true; }
    if (k == "delete" || k == "del") { vk = VK_DELETE; return true; }
    if (k == "up") { vk = VK_UP; return true; }
    if (k == "down") { vk = VK_DOWN; return true; }
    if (k == "left") { vk = VK_LEFT; return true; }
    if (k == "right") { vk = VK_RIGHT; return true; }
    if (k == "home") { vk = VK_HOME; return true; }
    if (k == "end") { vk = VK_END; return true; }
    if (k == "pageup") { vk = VK_PRIOR; return true; }
    if (k == "pagedown") { vk = VK_NEXT; return true; }
    if (k == "win") { vk = VK_LWIN; return true; }
    if (k.length() == 1 && k[0] >= 'a' && k[0] <= 'z') { vk = 'A' + (k[0] - 'a'); return true; }
    if (k.length() == 1 && k[0] >= '0' && k[0] <= '9') { vk = '0' + (k[0] - '0'); return true; }
    if (k.size() >= 2 && k[0] == 'f') {
        int num = std::atoi(k.c_str() + 1);
        if (num >= 1 && num <= 24) { vk = VK_F1 + num - 1; return true; }
    }
    return false;
}

// --- mouse ------------------------------------------------------------------
std::string DesktopMCP::tool_move(const std::string& args) {
    if (!arg_has(args, "x") || !arg_has(args, "y")) {
        auto t = split_ws(args);
        if (t.size() < 2) return "ERR:usage move <x> <y>";
    }
    int x = arg_int(args, "x", 0, 0), y = arg_int(args, "y", 1, 0);
    if (!SetCursorPos(x, y)) return "ERR:SetCursorPos failed";
    POINT p; GetCursorPos(&p);
    std::ostringstream o; o << "moved to " << p.x << "," << p.y;
    return o.str();
}

std::string DesktopMCP::tool_click(const std::string& args) {
    std::string btn = arg_str(args, "button", 0, "left");
    DWORD down, up;
    if (btn == "right") { down = MOUSEEVENTF_RIGHTDOWN; up = MOUSEEVENTF_RIGHTUP; }
    else if (btn == "middle") { down = MOUSEEVENTF_MIDDLEDOWN; up = MOUSEEVENTF_MIDDLEUP; }
    else { down = MOUSEEVENTF_LEFTDOWN; up = MOUSEEVENTF_LEFTUP; }
    send_input(INPUT_MOUSE, 0, down);
    send_input(INPUT_MOUSE, 0, up);
    return "clicked:" + btn;
}

std::string DesktopMCP::tool_dblclick(const std::string&) {
    for (int i = 0; i < 2; ++i) {
        send_input(INPUT_MOUSE, 0, MOUSEEVENTF_LEFTDOWN);
        send_input(INPUT_MOUSE, 0, MOUSEEVENTF_LEFTUP);
    }
    return "double-clicked";
}

std::string DesktopMCP::tool_scroll(const std::string& args) {
    if (!arg_has(args, "delta") && split_ws(args).empty())
        return "ERR:usage scroll <delta>";
    long delta = std::labs(static_cast<long>(arg_int(args, "delta", 0, 0)));
    send_input(INPUT_MOUSE, 0, MOUSEEVENTF_WHEEL, static_cast<ULONG_PTR>(delta));
    std::ostringstream o; o << "scrolled delta=" << delta;
    return o.str();
}

// --- keyboard ---------------------------------------------------------------
std::string DesktopMCP::tool_type(const std::string& args) {
    // JSON {"text":...}; legacy fallback: the whole args string.
    std::string text;
    try {
        json j = json::parse(args);
        if (j.is_object() && j.contains("text") && j["text"].is_string())
            text = j["text"].get<std::string>();
        else
            text = args;
    } catch (...) { text = args; }
    for (char ch : text) {
        SHORT vk = VkKeyScanA(static_cast<unsigned char>(ch));
        bool shift = (vk & 0x0100) != 0;
        WORD base = static_cast<WORD>(vk & 0xFF);
        if (shift) send_input(INPUT_KEYBOARD, VK_SHIFT, 0);
        send_input(INPUT_KEYBOARD, base, 0);
        send_input(INPUT_KEYBOARD, base, KEYEVENTF_KEYUP);
        if (shift) send_input(INPUT_KEYBOARD, VK_SHIFT, KEYEVENTF_KEYUP);
    }
    std::ostringstream o; o << "typed " << text.size() << " chars";
    return o.str();
}

std::string DesktopMCP::tool_key(const std::string& args) {
    std::string name = arg_str(args, "key", 0, "");
    if (name.empty()) return "ERR:usage key <name>";
    WORD vk;
    if (!vk_from_name(name, vk)) return "ERR:unknown key " + name;
    send_input(INPUT_KEYBOARD, vk, 0);
    send_input(INPUT_KEYBOARD, vk, KEYEVENTF_KEYUP);
    return "pressed:" + name;
}

std::string DesktopMCP::tool_hotkey(const std::string& args) {
    std::string combo = arg_str(args, "combo", 0, "");
    if (combo.empty()) return "ERR:usage hotkey <combo>";
    // combo like "ctrl+c" or "alt+tab" or "win+l"
    std::vector<WORD> mods;
    std::string body;
    // tokenize by '+'
    size_t pos = 0;
    std::string part;
    while ((pos = combo.find('+')) != std::string::npos) {
        part = combo.substr(0, pos); combo.erase(0, pos + 1);
        std::string m = part;
        for (auto& c : m) c = static_cast<char>(::tolower(static_cast<unsigned char>(c)));
        if (m == "ctrl" || m == "control") mods.push_back(VK_CONTROL);
        else if (m == "alt") mods.push_back(VK_MENU);
        else if (m == "shift") mods.push_back(VK_SHIFT);
        else if (m == "win") mods.push_back(VK_LWIN);
        else return "ERR:unknown modifier " + part;
    }
    WORD vk;
    if (!vk_from_name(combo, vk)) return "ERR:unknown key " + combo;
    for (WORD m : mods) send_input(INPUT_KEYBOARD, m, 0);
    send_input(INPUT_KEYBOARD, vk, 0);
    send_input(INPUT_KEYBOARD, vk, KEYEVENTF_KEYUP);
    for (auto it = mods.rbegin(); it != mods.rend(); ++it) send_input(INPUT_KEYBOARD, *it, KEYEVENTF_KEYUP);
    return "hotkey:" + combo;
}

// --- extended desktop observation / control --------------------------------
std::string DesktopMCP::tool_screen_info() {
    int w = GetSystemMetrics(SM_CXSCREEN), h = GetSystemMetrics(SM_CYSCREEN);
    RECT wa{}; SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    HDC dc = GetDC(nullptr); int dpi = GetDeviceCaps(dc, LOGPIXELSX); ReleaseDC(nullptr, dc);
    std::ostringstream o;
    o << "screen:" << w << "x" << h << " work:" << (wa.right - wa.left) << "x" << (wa.bottom - wa.top)
      << " dpi_scale:" << (dpi * 100 / 96);
    return o.str();
}
std::string DesktopMCP::tool_mouse_pos() {
    POINT p{}; GetCursorPos(&p);
    std::ostringstream o; o << "cursor:" << p.x << "," << p.y;
    return o.str();
}
namespace {
struct WinEnumCtx { std::vector<std::string>* out; int* count; };
BOOL CALLBACK enum_win_cb(HWND hwnd, LPARAM lp) {
    WinEnumCtx* c = reinterpret_cast<WinEnumCtx*>(lp);
    if (*c->count >= 15) return FALSE;
    if (!IsWindowVisible(hwnd)) return TRUE;
    int n = GetWindowTextLengthW(hwnd);
    if (n <= 0) return TRUE;
    std::wstring w(static_cast<size_t>(n) + 1, L'\0');
    GetWindowTextW(hwnd, w.data(), n + 1);
    w.resize(static_cast<size_t>(n));
    std::string t(w.begin(), w.end());
    if (t.empty()) return TRUE;
    c->out->push_back(t);
    ++*c->count;
    return TRUE;
}
}
std::string DesktopMCP::tool_window_list() {
    std::vector<std::string> titles; int cnt = 0;
    WinEnumCtx ctx{&titles, &cnt};
    EnumWindows(enum_win_cb, reinterpret_cast<LPARAM>(&ctx));
    if (titles.empty()) return "no visible windows";
    std::ostringstream o;
    for (size_t i = 0; i < titles.size(); ++i) { if (i) o << " | "; o << titles[i]; }
    return "windows: " + o.str();
}
std::string DesktopMCP::tool_window_active() {
    HWND h = GetForegroundWindow();
    if (!h) return "no active window";
    int n = GetWindowTextLengthW(h);
    std::wstring w(static_cast<size_t>(n) + 1, L'\0');
    GetWindowTextW(h, w.data(), n + 1);
    w.resize(static_cast<size_t>(n));
    std::string t(w.begin(), w.end());
    return t.empty() ? "active window (no title)" : "active: " + t;
}
std::string DesktopMCP::tool_window_focus(const std::string& args) {
    std::string want = arg_str(args, "title", 0, "");
    if (want.empty()) return "ERR:usage window_focus <title>";
    HWND found = nullptr;
    for (int i = 0; i < 3 && !found; ++i) {
        // FindWindowEx matches exact title; do a case-insensitive substring walk.
        HWND h = FindWindowExW(nullptr, nullptr, nullptr, nullptr);
        while (h) {
            int n = GetWindowTextLengthW(h);
            if (n > 0) {
                std::wstring w(static_cast<size_t>(n) + 1, L'\0');
                GetWindowTextW(h, w.data(), n + 1);
                w.resize(static_cast<size_t>(n));
                std::string t(w.begin(), w.end());
                if (t.find(want) != std::string::npos) { found = h; break; }
            }
            h = FindWindowExW(nullptr, h, nullptr, nullptr);
        }
    }
    if (!found) return "ERR:no window matching '" + want + "'";
    if (IsIconic(found)) ShowWindow(found, SW_RESTORE);
    SetForegroundWindow(found);
    return "focused window containing: " + want;
}
std::string DesktopMCP::tool_clipboard_get() {
    if (!OpenClipboard(nullptr)) return "ERR:open clipboard failed";
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    std::string out;
    if (h) {
        const wchar_t* p = static_cast<const wchar_t*>(GlobalLock(h));
        if (p) {
            size_t len = wcslen(p);
            std::wstring w(p, len);
            out.assign(w.begin(), w.end());
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    if (out.empty()) return "clipboard empty";
    if (out.size() > 500) out = out.substr(0, 500) + "…";
    return "clipboard: " + out;
}
std::string DesktopMCP::tool_clipboard_set(const std::string& args) {
    std::string text = args;
    std::wstring w(text.begin(), text.end());
    if (!OpenClipboard(nullptr)) return "ERR:open clipboard failed";
    EmptyClipboard();
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, (w.size() + 1) * sizeof(wchar_t));
    if (g) {
        wchar_t* d = static_cast<wchar_t*>(GlobalLock(g));
        for (size_t i = 0; i <= w.size(); ++i) d[i] = i < w.size() ? w[i] : 0;
        GlobalUnlock(g);
        SetClipboardData(CF_UNICODETEXT, g);
    }
    CloseClipboard();
    return "clipboard set (" + std::to_string(text.size()) + " chars)";
}
std::string DesktopMCP::tool_volume_get() {
    DWORD v = 0;
    if (waveOutGetVolume(nullptr, &v) != MMSYSERR_NOERROR) return "ERR:get volume failed";
    int pct = static_cast<int>((v & 0xFFFF) * 100 / 0xFFFF);
    std::ostringstream o; o << "volume:" << pct;
    return o.str();
}
std::string DesktopMCP::tool_volume_set(const std::string& args) {
    int pct = arg_int(args, "volume", 0, -1);
    if (pct < 0 || pct > 100) return "ERR:volume 0-100";
    DWORD v = static_cast<DWORD>(pct * 0xFFFF / 100);
    v = v | (v << 16);
    if (waveOutSetVolume(nullptr, v) != MMSYSERR_NOERROR) return "ERR:set volume failed";
    std::ostringstream o; o << "volume set:" << pct;
    return o.str();
}
std::string DesktopMCP::tool_sleep_ms(const std::string& args) {
    long ms = static_cast<long>(arg_int(args, "ms", 0, 0));
    if (ms < 0) ms = 0;
    if (ms > 60000) ms = 60000;
    Sleep(static_cast<DWORD>(ms));
    std::ostringstream o; o << "slept " << ms << " ms";
    return o.str();
}
std::string DesktopMCP::tool_process_list() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return "ERR:snapshot failed";
    PROCESSENTRY32W pe; pe.dwSize = sizeof(pe);
    std::vector<std::string> names; int n = 0;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (n >= 15) break;
            std::wstring w(pe.szExeFile);
            std::string s(w.begin(), w.end());
            names.push_back(s);
            ++n;
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    if (names.empty()) return "no processes";
    std::ostringstream o;
    for (size_t i = 0; i < names.size(); ++i) { if (i) o << " | "; o << names[i]; }
    return "processes: " + o.str();
}
std::string DesktopMCP::tool_open_url(const std::string& args) {
    std::string url = arg_str(args, "url", 0, "");
    if (url.empty()) return "ERR:usage open_url <url>";
    if (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0) url = "https://" + url;
    HINSTANCE r = ShellExecuteA(nullptr, "open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<intptr_t>(r) <= 32)
        return "ERR:open url failed (headless: use vdesktop_download <url> to fetch it locally)";
    return "opened: " + url;
}
std::string DesktopMCP::tool_shot_region(const std::string& args) {
    if (!arg_has(args, "x") && split_ws(args).size() < 4)
        return "ERR:usage screenshot_region <x> <y> <w> <h>";
    int x = arg_int(args, "x", 0, 0), y = arg_int(args, "y", 1, 0);
    int w = arg_int(args, "w", 2, 0), h = arg_int(args, "h", 3, 0);
    std::string out = arg_str(args, "path", 4, "cache/desktop_region.png");
    return capture_region(out, x, y, w, h);
}

// generate_image: render a caption into a local PNG via the SOLO graphics lib
// and return the saved path so the caller can push it as media to the user.
std::string DesktopMCP::tool_gen_image(const std::string& args) {
    // The model sends arguments as a JSON object {"caption":"..."}; extract the
    // caption field (feeding the raw JSON to SOLO would draw garbage). Fall back
    // to the raw trimmed text when the payload is not parseable JSON.
    std::string cap;
    std::string t = args;
    {
        size_t b = t.find_first_not_of(" \t\r\n\"");
        size_t en = t.find_last_not_of(" \t\r\n\"");
        if (b != std::string::npos && en >= b) t = t.substr(b, en - b + 1);
    }
    if (!t.empty() && t[0] == '{') {
        try {
            json j = json::parse(t);
            cap = j.value("caption", std::string());
        } catch (...) { cap.clear(); }
    }
    if (cap.empty()) cap = t;
    {
        size_t b = cap.find_first_not_of(" \t\r\n\"");
        size_t en = cap.find_last_not_of(" \t\r\n\"");
        if (b != std::string::npos && en >= b) cap = cap.substr(b, en - b + 1);
    }
    if (cap.empty()) return "ERR:usage generate_image <caption>";
    StringUtils::ensure_dir("cache/pic");
    // The old SOLO bitmap-font renderer drew every CJK glyph as a random box
    // (the font table had no Chinese coverage), so every generated picture was
    // unreadable garbage. Compose on the virtual screen instead: real GDI+
    // text with Microsoft YaHei, palette derived from the caption.
    std::string file = "cache/pic/ai_" + std::to_string(GetTickCount64()) + "_" +
                       std::to_string(++g_pic_seq) + ".png";
    return vscreen_.poster(cap, file);
}

// --- AI virtual desktop (Windows "Xvfb-like" workspace) ----------------------
// Windows has no Xvfb; the equivalent is a private on-disk workspace folder
// (vdesktop/) plus the headless offscreen screen. AI can download to it, save
// files on local disk and read them back — the same effect as an X11 virtual
// desktop, with zero visible windows.
static const char* kVDesktop = "vdesktop";

std::string DesktopMCP::tool_vdesktop_download(const std::string& args) {
    std::string u = args;
    {
        size_t b = u.find_first_not_of(" \t\r\n\"");
        size_t en = u.find_last_not_of(" \t\r\n\"");
        if (b != std::string::npos && en >= b) u = u.substr(b, en - b + 1);
    }
    if (u.empty() || (u.rfind("http://", 0) != 0 && u.rfind("https://", 0) != 0))
        return "ERR:usage vdesktop_download <http(s)://url>";
    StringUtils::ensure_dir(kVDesktop);
    HttpOptions opt; opt.timeout_ms = 45000;
    HttpResponse resp; std::string err;
    if (!HttpClient::get(u, opt, resp, &err)) return "ERR:download failed: " + err;
    if (!resp.ok()) return "ERR:download HTTP " + std::to_string(resp.status);
    std::string name = u;
    size_t q = name.find('?'); if (q != std::string::npos) name.erase(q);
    size_t sl = name.find_last_of('/');
    if (sl != std::string::npos) name = name.substr(sl + 1);
    if (name.empty()) name = "download_" + std::to_string(GetTickCount64()) + ".bin";
    std::string file = std::string(kVDesktop) + "/" + name;
    std::ofstream ofs(file, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return "ERR:write " + file + " failed";
    ofs.write(resp.body.data(), static_cast<std::streamsize>(resp.body.size()));
    ofs.close();
    std::ostringstream o;
    o << "saved:" << file << " size:" << resp.body.size() << " bytes";
    return o.str();
}

std::string DesktopMCP::tool_vdesktop_list() {
    StringUtils::ensure_dir(kVDesktop);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA("vdesktop\\*", &fd);
    if (h == INVALID_HANDLE_VALUE) return "vdesktop is empty";
    std::ostringstream o; o << "files:";
    int n = 0;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        o << " " << fd.cFileName << "(" << fd.nFileSizeLow << "B)";
        if (++n >= 20) { o << " ..."; break; }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    if (n == 0) return "vdesktop is empty";
    return o.str();
}

std::string DesktopMCP::tool_vdesktop_read(const std::string& args) {
    std::string file = args;
    {
        size_t b = file.find_first_not_of(" \t\r\n\"");
        size_t en = file.find_last_not_of(" \t\r\n\"");
        if (b != std::string::npos && en >= b) file = file.substr(b, en - b + 1);
    }
    if (file.empty()) return "ERR:usage vdesktop_read <file>";
    if (file.find("..") != std::string::npos) return "ERR:invalid path";
    std::string full = std::string(kVDesktop) + "/" + file;
    std::ifstream ifs(full, std::ios::in | std::ios::binary);
    if (!ifs.is_open()) return "ERR:no such file in vdesktop: " + file;
    std::ostringstream ss; ss << ifs.rdbuf();
    std::string txt = ss.str();
    if (txt.size() > 800) txt = txt.substr(0, 800) + "...(truncated)";
    return "content:" + txt;
}

std::string DesktopMCP::tool_vdesktop_save(const std::string& args) {
    std::string name = args, content = args;
    size_t sp = name.find(' ');       // "name content"
    if (sp == std::string::npos) return "ERR:usage vdesktop_save <name> <content>";
    name = args.substr(0, sp);
    content = args.substr(sp + 1);
    name.erase(0, name.find_first_not_of(" \t"));
    if (name.empty()) return "ERR:usage vdesktop_save <name> <content>";
    if (name.find("..") != std::string::npos) return "ERR:invalid path";
    StringUtils::ensure_dir(kVDesktop);
    std::string full = std::string(kVDesktop) + "/" + name;
    std::ofstream ofs(full, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return "ERR:write " + full + " failed";
    ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
    ofs.close();
    return "saved:" + full + " size:" + std::to_string(content.size()) + " bytes";
}

// --- AI virtual screen (offscreen canvas: draw / capture / operate) ----------
// Pull the payload string out of a tool argument. The model sends JSON
// {"script":"..."} (or {"path":"..."}); @vscreen manual commands pass it raw.
static std::string vs_payload(const std::string& args, const char* key) {
    std::string t = args;
    size_t b = t.find_first_not_of(" \t\r\n\"");
    size_t en = t.find_last_not_of(" \t\r\n\"");
    if (b != std::string::npos && en >= b) t = t.substr(b, en - b + 1);
    if (!t.empty() && t[0] == '{') {
        try {
            json j = json::parse(t);
            if (j.is_object() && j.contains(key) && j[key].is_string())
                return j[key].get<std::string>();
        } catch (...) {}
        return std::string();
    }
    return t;
}

std::string DesktopMCP::tool_vscreen_draw(const std::string& args) {
    std::string script = vs_payload(args, "script");
    if (script.empty()) return "ERR:usage vscreen_draw {\"script\":\"clear #000000|text 40 60 32 #ffffff 你好\"}";
    // Convenience: "cmd1;cmd2" also splits on ';'.
    std::string norm;
    for (char c : script) norm.push_back(c == ';' ? '\n' : c);
    return vscreen_.draw(norm);
}

std::string DesktopMCP::tool_vscreen_shot(const std::string& args) {
    std::string path = vs_payload(args, "path");
    return vscreen_.capture(path);
}

std::string DesktopMCP::tool_vscreen_control(const std::string& args) {
    std::string script = vs_payload(args, "script");
    if (script.empty()) return "ERR:usage vscreen_control {\"script\":\"click 300 200|type 你好|state\"}";
    std::string norm;
    for (char c : script) norm.push_back(c == ';' ? '\n' : c);
    return vscreen_.control(norm);
}

std::string DesktopMCP::tool_vscreen_state(const std::string& args) {
    (void)args;
    return vscreen_.state();
}

// --- dispatch ---------------------------------------------------------------
std::string DesktopMCP::call(const std::string& name, const std::string& args) {
    if (!enabled_) return "ERR:desktop MCP disabled";
    if (name == "screenshot")
        // The AI calls screenshot with "{}" args; never use the raw JSON object
        // as the output path (bug: produced a file literally named "{}" and the
        // auto-forward sent a nonexistent "{}" file). arg_str parses JSON and
        // falls back to the default path.
        return capture_png(arg_str(args, "path", 0, "cache/desktop.png"));
    if (name == "screenshot_region") return tool_shot_region(args);
    if (name == "screen_info") return tool_screen_info();
    if (name == "mouse_pos") return tool_mouse_pos();
    if (name == "move") return tool_move(args);
    if (name == "click") return tool_click(args);
    if (name == "dblclick") return tool_dblclick(args);
    if (name == "scroll") return tool_scroll(args);
    if (name == "type") return tool_type(args);
    if (name == "key") return tool_key(args);
    if (name == "hotkey") return tool_hotkey(args);
    if (name == "window_list") return tool_window_list();
    if (name == "window_active") return tool_window_active();
    if (name == "window_focus") return tool_window_focus(args);
    if (name == "clipboard_get") return tool_clipboard_get();
    if (name == "clipboard_set") return tool_clipboard_set(args);
    if (name == "volume_get") return tool_volume_get();
    if (name == "volume_set") return tool_volume_set(args);
    if (name == "process_list") return tool_process_list();
    if (name == "open_url") return tool_open_url(args);
    if (name == "generate_image") return tool_gen_image(args);
    if (name == "vdesktop_download") return tool_vdesktop_download(args);
    if (name == "vdesktop_list") return tool_vdesktop_list();
    if (name == "vdesktop_read") return tool_vdesktop_read(args);
    if (name == "vdesktop_save") return tool_vdesktop_save(args);
    if (name == "vscreen_draw") return tool_vscreen_draw(args);
    if (name == "vscreen_shot") return tool_vscreen_shot(args);
    if (name == "vscreen_control") return tool_vscreen_control(args);
    if (name == "vscreen_state") return tool_vscreen_state(args);
    if (name == "sleep_ms") return tool_sleep_ms(args);
    if (name == "help" || name == "tools") {
        std::string out;
        for (const auto& s : list_tools()) out += s.name + " ";
        return "tools: " + out;
    }
    return "ERR:unknown tool " + name;
}

} // namespace nai
#endif // _WIN32
