// ============================================================================
// solo.h — SOLO graphics library (sticker / animated-gif / image processing)
// ----------------------------------------------------------------------------
// A self-contained, lightweight local image library. Backend: Windows GDI+
// (already linked) for PNG/JPEG/GIF decode and per-frame painting; a built-in
// GIF-LZW encoder writes animated GIFs (multi-frame with per-frame delays).
// All processing runs in-process, offline, low memory (frames released after
// use). Sticker emoji / animated stickers / photos from QQ users are handled
// here before (optionally) being re-sent.
// ============================================================================
#ifndef NAI_SOLO_H
#define NAI_SOLO_H

#include <string>
#include <vector>

namespace nai {

// SOLO: Self-contained Offscreen Lightweight graphics Object.
class SoloImage {
public:
    SoloImage();
    ~SoloImage();
    SoloImage(const SoloImage&) = delete;
    SoloImage& operator=(const SoloImage&) = delete;

    // Decode a raw image binary (PNG/JPEG/GIF/BMP). For GIF keeps every frame
    // so later processing applies to the whole animation.
    bool load(const std::string& bytes, std::string* err = nullptr);
    void reset(); // release all frames / GDI+ objects.

    int  width() const { return w_; }
    int  height() const { return h_; }
    int  frame_count() const { return static_cast<int>(frames_.size()); }
    bool is_animated() const { return frames_.size() > 1; }
    const std::vector<int>& frame_delays_ms() const { return delays_ms_; }

    // --- static transforms (applied to every frame) -------------------------
    bool resize(int width, int height, std::string* err = nullptr);   // <=0 -> keep aspect
    bool scale(double factor, std::string* err = nullptr);
    bool rotate(int degrees, std::string* err = nullptr);             // 90 / 180 / 270
    bool flip_horizontal(std::string* err = nullptr);
    bool grayscale(std::string* err = nullptr);
    bool brightness(int delta, std::string* err = nullptr);           // -255..255
    bool overlay(const std::string& sticker_bytes, int x, int y,
                 std::string* err = nullptr);                          // composite a sticker/logo
    bool watermark(const std::string& text, int x, int y, int font_px,
                   std::string* err = nullptr);                        // draw text on the image

    // SOLO local semantic baseline: describe the image from pixel statistics
    // (dimensions, animated?, dominant hue family, brightness, color richness,
    // edge/detail density). Zero external dependencies — always works locally.
    // Returns a short Chinese description, or empty string on failure.
    std::string baseline_description() const;

    // Meme/sticker emotion tag derived from the same pixel statistics
    // (brightness / saturation / dominant hue family / edge density).
    // Zero extra decode cost. E.g. "表情情绪：活泼兴奋". Empty on failure.
    std::string meme_emotion() const;

    // Create a single-frame image from scratch (used by the local <pic> text-
    // to-image fallback): a soft gradient background with the caption text
    // drawn on it. width/height default to 512x512 when <=0.
    bool create(int width, int height, const std::string& caption,
                std::string* err = nullptr);

    // --- encode -------------------------------------------------------------
    // Static frames -> PNG; animated -> GIF (multi-frame). Returns binary.
    std::string encode_png(std::string* err = nullptr) const;
    std::string encode_gif(std::string* err = nullptr) const;
    // Convenience: png for static, gif for animated.
    std::string encode(std::string* err = nullptr) const;

private:
    // A single frame; the backing is an opaque Gdiplus::Bitmap* held as void* so
    // this header stays free of any graphics dependency.
    struct Frame {
        void* bmp = nullptr;              // Gdiplus::Bitmap*
        Frame() = default;
        ~Frame();
        Frame(Frame&& o) noexcept : bmp(o.bmp) { o.bmp = nullptr; }
        Frame& operator=(Frame&& o) noexcept {
            if (this != &o) { release(); bmp = o.bmp; o.bmp = nullptr; }
            return *this;
        }
        Frame(const Frame&) = delete;
        Frame& operator=(const Frame&) = delete;
        void release();
    };

    int w_ = 0, h_ = 0;
    std::vector<Frame> frames_;
    std::vector<int> delays_ms_;
};

} // namespace nai
#endif // NAI_SOLO_H
