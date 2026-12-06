// ============================================================================
// headless.cpp — HeadlessContext
// ============================================================================
#include "headless.h"
#include "utils.h"

namespace nai {

static const char* kTag = "headless";

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

HeadlessContext::HeadlessContext() = default;
HeadlessContext::~HeadlessContext() { shutdown(); }

bool HeadlessContext::init(const HeadlessConfig& cfg, std::string* err) {
    if (active_.load()) return true;
    if (!cfg.auto_enabled) {
        // Headless off: the caller did not ask for an offscreen context, so we
        // keep resource usage at zero (no DC/DIB created).
        active_.store(false);
        Logger::info(kTag, "headless auto-disabled (auto_enabled=false)");
        return true;
    }
    int w = cfg.virtual_width > 0 ? cfg.virtual_width : 1280;
    int h = cfg.virtual_height > 0 ? cfg.virtual_height : 720;
    width_ = w;
    height_ = h;

#if defined(_WIN32)
    // Offscreen device context + DIB section (no visible window).
    HDC screen = GetDC(nullptr);
    HDC mem_dc = CreateCompatibleDC(screen);
    ReleaseDC(nullptr, screen);
    if (!mem_dc) { if (err) *err = "CreateCompatibleDC failed"; return false; }

    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;            // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 24;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(mem_dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!dib) {
        if (err) *err = "CreateDIBSection failed";
        DeleteDC(mem_dc);
        return false;
    }
    HBITMAP old_bmp = static_cast<HBITMAP>(SelectObject(mem_dc, dib));

    win_mem_dc_ = mem_dc;
    win_dib_ = dib;
    win_old_bmp_ = old_bmp;

    active_.store(true);
    Logger::info(kTag, "Win32 offscreen context ready (" + std::to_string(w) + "x" + std::to_string(h) + ")");
    return true;
#else
    // Linux branch: spawn Xvfb virtual X11 when headless_auto is on.
    // (Placeholder — hook `Xvfb :99 -screen 0 WxHx24 &` when a display is
    // unavailable; the offscreen GL/CPU target can then be created.)
    (void)cfg;
    active_.store(true);
    Logger::info(kTag, "headless (non-Windows) context active");
    return true;
#endif
}

void HeadlessContext::shutdown() {
    if (!active_.exchange(false)) return;
#if defined(_WIN32)
    if (win_mem_dc_) {
        HDC mem_dc = static_cast<HDC>(win_mem_dc_);
        if (win_old_bmp_) SelectObject(mem_dc, static_cast<HBITMAP>(win_old_bmp_));
        if (win_dib_) DeleteObject(static_cast<HBITMAP>(win_dib_));
        DeleteDC(mem_dc);
    }
    win_mem_dc_ = win_dib_ = win_old_bmp_ = nullptr;
    Logger::info(kTag, "Win32 offscreen resources released");
#else
    Logger::info(kTag, "headless resources released");
#endif
}

} // namespace nai
