// ============================================================================
// headless.h — HeadlessContext (cross-platform headless desktop module)
// ----------------------------------------------------------------------------
// Program startup pre-initialization. Provides an offscreen rendering context
// (no visible window) used by YOLO / offline TTS / GUI backend rendering, so
// the bot runs stably even with no physical display.
//   * Windows : Win32 offscreen device context (CreateCompatibleDC +
//               CreateDIBSection), minimal resource footprint.
//   * Linux   : Xvfb virtual X11 (spawned when headless_auto is on).
// Both branches are loaded on demand; all offscreen resources are released
// automatically on exit. Native handles are stored as opaque void* so the
// public header stays platform-neutral.
// ============================================================================
#ifndef NAI_HEADLESS_H
#define NAI_HEADLESS_H

#include <atomic>
#include <string>

#include "config.hpp"

namespace nai {

class HeadlessContext {
public:
    HeadlessContext();
    ~HeadlessContext();

    // Pre-initialize the offscreen context. Returns true on success.
    bool init(const HeadlessConfig& cfg, std::string* err);

    // True if a valid offscreen context is active.
    bool active() const { return active_.load(); }

    int width() const { return width_; }
    int height() const { return height_; }

    // Release all offscreen resources (called automatically on exit).
    void shutdown();

private:
    void* win_mem_dc_ = nullptr;   // HDC  (opaque)
    void* win_dib_ = nullptr;      // HBITMAP
    void* win_old_bmp_ = nullptr;  // HBITMAP

    std::atomic<bool> active_{false};
    int width_ = 0;
    int height_ = 0;
};

} // namespace nai
#endif // NAI_HEADLESS_H
