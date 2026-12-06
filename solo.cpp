// ============================================================================
// solo.cpp — SOLO graphics library implementation
// ----------------------------------------------------------------------------
// Windows GDI+ backend + built-in GIF-LZW encoder. Decodes PNG/JPEG/GIF/BMP,
// keeps every GIF frame, applies transforms to all frames, and encodes back to
// PNG (static) or GIF (animated). Offline, in-process, low memory: each frame
// is released after use and only one frame's pixels are locked at a time.
// ============================================================================
#include "solo.h"
#include "utils.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <algorithm>
#include <cstring>
#include <functional>
#include <memory>
#include <unordered_map>
using namespace Gdiplus;

namespace nai {

// ---- GDI+ lifecycle (once per process) ------------------------------------
static ULONG_PTR g_gdiplus_token = 0;
static bool gdiplus_ready() {
    if (g_gdiplus_token) return true;
    GdiplusStartupInput in{};
    in.GdiplusVersion = 1;
    if (GdiplusStartup(&g_gdiplus_token, &in, nullptr) != Ok) return false;
    return true;
}

// ---- per-frame bitmap holder ----------------------------------------------
void SoloImage::Frame::release() {
    if (bmp) { delete reinterpret_cast<Bitmap*>(bmp); bmp = nullptr; }
}
SoloImage::Frame::~Frame() { release(); }

// Create a memory IStream wrapping a byte buffer; returns an owning stream.
static IStream* mem_stream(const std::string& bytes) {
    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, bytes.size() ? bytes.size() : 1);
    if (!hg) return nullptr;
    void* p = GlobalLock(hg);
    if (bytes.size()) memcpy(p, bytes.data(), bytes.size());
    GlobalUnlock(hg);
    IStream* st = nullptr;
    if (CreateStreamOnHGlobal(hg, TRUE, &st) != S_OK) { GlobalFree(hg); return nullptr; }
    return st;
}

static std::string stream_to_bytes(IStream* st) {
    STATSTG stg{};
    if (st->Stat(&stg, STATFLAG_NONAME) != S_OK) return {};
    ULARGE_INTEGER sz = stg.cbSize;
    st->Seek({0, 0}, STREAM_SEEK_SET, nullptr);
    std::string out(static_cast<size_t>(sz.QuadPart), '\0');
    ULONG rd = 0;
    if (out.size()) st->Read(&out[0], static_cast<ULONG>(out.size()), &rd);
    out.resize(rd);
    return out;
}

// Find the encoder CLSID for a given MIME type.
static int find_encoder_clsid(const WCHAR* mime, CLSID* clsid) {
    UINT n = 0, sz = 0;
    GetImageEncodersSize(&n, &sz);
    if (!sz) return 0;
    auto* info = reinterpret_cast<ImageCodecInfo*>(new BYTE[sz]);
    GetImageEncoders(n, sz, info);
    for (UINT i = 0; i < n; ++i) {
        if (wcscmp(info[i].MimeType, mime) == 0) { *clsid = info[i].Clsid; delete[] reinterpret_cast<BYTE*>(info); return 1; }
    }
    delete[] reinterpret_cast<BYTE*>(info);
    return 0;
}

// ---- construct / destruct --------------------------------------------------
SoloImage::SoloImage() = default;
SoloImage::~SoloImage() { reset(); }

void SoloImage::reset() {
    frames_.clear();       // releases each Bitmap
    delays_ms_.clear();
    w_ = h_ = 0;
}

// ---- decode ----------------------------------------------------------------
bool SoloImage::load(const std::string& bytes, std::string* err) {
    reset();
    if (bytes.empty()) { if (err) *err = "empty image bytes"; return false; }
    if (!gdiplus_ready()) { if (err) *err = "GDI+ init failed"; return false; }
    IStream* st = mem_stream(bytes);
    if (!st) { if (err) *err = "alloc stream failed"; return false; }
    Bitmap* src = Bitmap::FromStream(st);
    st->Release();
    if (!src || src->GetLastStatus() != Ok) {
        if (src) delete src;
        if (err) *err = "image decode failed";
        return false;
    }
    UINT fc = src->GetFrameCount(&FrameDimensionTime);
    if (fc == 0) fc = 1;
    std::vector<int> delays;
    bool animated = fc > 1;
    for (UINT f = 0; f < fc; ++f) {
        src->SelectActiveFrame(&FrameDimensionTime, f);
        Bitmap* frm = src->Clone(0, 0, src->GetWidth(), src->GetHeight(), PixelFormat32bppARGB);
        if (!frm) continue;
        Frame fr; fr.bmp = frm;
        frames_.push_back(std::move(fr));
        // per-frame delay (hundredths of a second, packed consecutively)
        if (animated) {
            UINT sz = src->GetPropertyItemSize(PropertyTagFrameDelay);
            if (sz) {
                auto* pi = reinterpret_cast<PropertyItem*>(new BYTE[sz]);
                if (src->GetPropertyItem(PropertyTagFrameDelay, sz, pi) == Ok && pi->length >= 4) {
                    const BYTE* d = reinterpret_cast<const BYTE*>(pi->value);
                    int cs = d[f * 4] | (d[f * 4 + 1] << 8) | (d[f * 4 + 2] << 16) | (d[f * 4 + 3] << 24);
                    delays.push_back(std::max(1, cs) * 10);
                } else delays.push_back(100);
                delete[] reinterpret_cast<BYTE*>(pi);
            } else delays.push_back(100);
        } else {
            delays.push_back(100);
        }
    }
    delete src;
    if (frames_.empty()) { if (err) *err = "decode produced no frames"; return false; }
    w_ = static_cast<int>(((Bitmap*)frames_.front().bmp)->GetWidth());
    h_ = static_cast<int>(((Bitmap*)frames_.front().bmp)->GetHeight());
    delays_ms_ = std::move(delays);
    if (delays_ms_.size() < frames_.size()) delays_ms_.resize(frames_.size(), 100);
    return true;
}

// ---- helpers ----------------------------------------------------------------
static void draw_scaled(Bitmap* dst, Bitmap* src, int dw, int dh, Gdiplus::ColorMatrix* cm) {
    Graphics g(dst);
    g.SetInterpolationMode(InterpolationModeHighQualityBicubic);
    if (cm) {
        ImageAttributes ia;
        ia.SetColorMatrix(cm, ColorMatrixFlagsDefault, ColorAdjustTypeBitmap);
        g.DrawImage(src, Rect(0, 0, dw, dh), 0, 0, src->GetWidth(), src->GetHeight(), UnitPixel, &ia);
    } else {
        g.DrawImage(src, 0, 0, dw, dh);
    }
}

// ---- transforms -------------------------------------------------------------
bool SoloImage::resize(int width, int height, std::string* err) {
    int nw = width, nh = height;
    if (nw <= 0 && nh <= 0) return true;
    if (nw <= 0) nw = std::max(1, static_cast<int>(w_ * (double)nh / h_));
    if (nh <= 0) nh = std::max(1, static_cast<int>(h_ * (double)nw / w_));
    for (auto& fr : frames_) {
        if (!fr.bmp) continue;
        Bitmap* nb = new Bitmap(nw, nh, PixelFormat32bppARGB);
        draw_scaled(nb, (Bitmap*)fr.bmp, nw, nh, nullptr);
        fr.release(); fr.bmp = nb;
    }
    w_ = nw; h_ = nh;
    (void)err;
    return true;
}

bool SoloImage::scale(double factor, std::string* err) {
    if (factor <= 0.0) { if (err) *err = "invalid scale factor"; return false; }
    return resize(std::max(1, static_cast<int>(w_ * factor)),
                  std::max(1, static_cast<int>(h_ * factor)), err);
}

bool SoloImage::rotate(int degrees, std::string* err) {
    int deg = ((degrees % 360) + 360) % 360;
    if (deg == 0) return true;
    if (deg != 90 && deg != 180 && deg != 270) { if (err) *err = "rotate must be 90/180/270"; return false; }
    int nw = (deg == 90 || deg == 270) ? h_ : w_;
    int nh = (deg == 90 || deg == 270) ? w_ : h_;
    for (auto& fr : frames_) {
        if (!fr.bmp) continue;
        Bitmap* nb = new Bitmap(nw, nh, PixelFormat32bppARGB);
        Graphics g(nb);
        g.SetInterpolationMode(InterpolationModeHighQualityBicubic);
        g.TranslateTransform(nw / 2.0f, nh / 2.0f);
        g.RotateTransform(static_cast<float>(deg));
        g.TranslateTransform(-w_ / 2.0f, -h_ / 2.0f);
        g.DrawImage((Bitmap*)fr.bmp, 0, 0, w_, h_);
        fr.release(); fr.bmp = nb;
    }
    w_ = nw; h_ = nh;
    (void)err;
    return true;
}

bool SoloImage::flip_horizontal(std::string* err) {
    for (auto& fr : frames_) {
        if (!fr.bmp) continue;
        Bitmap* nb = new Bitmap(w_, h_, PixelFormat32bppARGB);
        Graphics g(nb);
        g.ScaleTransform(-1.0f, 1.0f);
        g.TranslateTransform(static_cast<float>(-w_), 0.0f);
        g.DrawImage((Bitmap*)fr.bmp, 0, 0, w_, h_);
        fr.release(); fr.bmp = nb;
    }
    (void)err;
    return true;
}

bool SoloImage::grayscale(std::string* err) {
    Gdiplus::ColorMatrix cm = {
        0.299f, 0.587f, 0.114f, 0, 0,
        0.299f, 0.587f, 0.114f, 0, 0,
        0.299f, 0.587f, 0.114f, 0, 0,
        0, 0, 0, 1, 0,
        0, 0, 0, 0, 1};
    for (auto& fr : frames_) {
        if (!fr.bmp) continue;
        Bitmap* nb = new Bitmap(w_, h_, PixelFormat32bppARGB);
        draw_scaled(nb, (Bitmap*)fr.bmp, w_, h_, &cm);
        fr.release(); fr.bmp = nb;
    }
    (void)err;
    return true;
}

bool SoloImage::brightness(int delta, std::string* err) {
    float off = static_cast<float>(delta) / 255.0f;
    Gdiplus::ColorMatrix cm = {
        1, 0, 0, 0, 0,
        0, 1, 0, 0, 0,
        0, 0, 1, 0, 0,
        0, 0, 0, 1, 0,
        off, off, off, 0, 1};
    for (auto& fr : frames_) {
        if (!fr.bmp) continue;
        Bitmap* nb = new Bitmap(w_, h_, PixelFormat32bppARGB);
        draw_scaled(nb, (Bitmap*)fr.bmp, w_, h_, &cm);
        fr.release(); fr.bmp = nb;
    }
    (void)err;
    return true;
}

bool SoloImage::overlay(const std::string& sticker_bytes, int x, int y, std::string* err) {
    SoloImage ov;
    if (!ov.load(sticker_bytes, err)) return false;
    Bitmap* ob = ov.frames_.empty() ? nullptr : (Bitmap*)ov.frames_.front().bmp;
    if (!ob) { if (err) *err = "overlay decode empty"; return false; }
    for (auto& fr : frames_) {
        if (!fr.bmp) continue;
        Graphics g((Bitmap*)fr.bmp);
        g.SetInterpolationMode(InterpolationModeHighQuality);
        g.DrawImage(ob, x, y, ov.w_, ov.h_);
    }
    (void)err;
    return true;
}

bool SoloImage::watermark(const std::string& text, int x, int y, int font_px, std::string* err) {
    if (text.empty()) return true;
    std::wstring ws(text.begin(), text.end());
    FontFamily ff(L"Microsoft YaHei UI");
    Font font(&ff, static_cast<REAL>(font_px), FontStyleBold, UnitPixel);
    SolidBrush shadow(Color(160, 0, 0, 0));
    SolidBrush white(Color(255, 255, 255, 255));
    StringFormat sf;
    sf.SetAlignment(StringAlignmentNear);
    for (auto& fr : frames_) {
        if (!fr.bmp) continue;
        Graphics g((Bitmap*)fr.bmp);
        g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
        g.DrawString(ws.c_str(), -1, &font, PointF(static_cast<REAL>(x + 1), static_cast<REAL>(y + 1)), &sf, &shadow);
        g.DrawString(ws.c_str(), -1, &font, PointF(static_cast<REAL>(x), static_cast<REAL>(y)), &sf, &white);
    }
    (void)err;
    return true;
}

// ---- encode (PNG / JPEG via GDI+, GIF via built-in LZW) --------------------
std::string SoloImage::encode_png(std::string* err) const {
    if (frames_.empty()) { if (err) *err = "no frames"; return {}; }
    CLSID png;
    if (!find_encoder_clsid(L"image/png", &png)) { if (err) *err = "no png encoder"; return {}; }
    IStream* st = nullptr;
    CreateStreamOnHGlobal(nullptr, TRUE, &st);
    if (!st) { if (err) *err = "stream alloc failed"; return {}; }
    Bitmap* b = (Bitmap*)frames_.front().bmp;
    Status s = b->Save(st, &png, nullptr);
    std::string out = (s == Ok) ? stream_to_bytes(st) : std::string();
    st->Release();
    if (s != Ok) { if (err) *err = "png save failed"; return {}; }
    return out;
}

std::string SoloImage::baseline_description() const {
    if (frames_.empty()) return std::string();
    Bitmap* bmp = (Bitmap*)frames_.front().bmp;
    int w = bmp->GetWidth(), h = bmp->GetHeight();
    Rect rc(0, 0, w, h);
    BitmapData bd{};
    if (bmp->LockBits(&rc, ImageLockModeRead, PixelFormat32bppARGB, &bd) != Ok)
        return std::string();
    auto* px = static_cast<const unsigned char*>(bd.Scan0);
    int stride = bd.Stride;
    // Downsample to at most ~16k samples for a cheap, stable estimate.
    int sx = 1, sy = 1;
    while ((w / sx) * (h / sy) > 16384) { if (sx < w) sx <<= 1; if (sy < h) sy <<= 1; }
    long long sum_r = 0, sum_g = 0, sum_b = 0, sum_sat = 0;
    long long sum_edge = 0, samples = 0;
    double hue_r = 0, hue_g = 0, hue_b = 0;
    for (int y = 0; y < h; y += sy) {
        const auto* row = px + static_cast<size_t>(y) * stride;
        for (int x = 0; x < w; x += sx) {
            const auto* p = row + static_cast<size_t>(x) * 4;
            int B = p[0], G = p[1], R = p[2];
            int mx = (R > G) ? (R > B ? R : B) : (G > B ? G : B);
            int mn = (R < G) ? (R < B ? R : B) : (G < B ? G : B);
            int sat = mx - mn;
            sum_r += R; sum_g += G; sum_b += B; sum_sat += sat;
            // Crude hue-family vote: which channel dominates.
            if (R >= G && R >= B) hue_r += 1;
            else if (G >= R && G >= B) hue_g += 1;
            else hue_b += 1;
            // Edge proxy: |R-Rleft| + |G-Gleft| + |B-Bleft| against left neighbor.
            if (x - sx >= 0) {
                const auto* q = row + static_cast<size_t>(x - sx) * 4;
                sum_edge += std::abs(R - q[2]) + std::abs(G - q[1]) + std::abs(B - q[0]);
            }
            ++samples;
        }
    }
    bmp->UnlockBits(&bd);
    if (!samples) return std::string();
    double ar = static_cast<double>(sum_r) / samples / 255.0;
    double ag = static_cast<double>(sum_g) / samples / 255.0;
    double ab = static_cast<double>(sum_b) / samples / 255.0;
    double avg_sat = static_cast<double>(sum_sat) / samples / 255.0;
    double avg_lum = 0.299 * ar + 0.587 * ag + 0.114 * ab;
    double edge = static_cast<double>(sum_edge) / (samples - (w / sx > 1 ? h / sy : 0)) / 765.0;
    if (edge > 1.0) edge = 1.0;
    if (edge < 0) edge = 0.0;

    std::string d = "一张 " + std::to_string(w) + "×" + std::to_string(h) + " 的";
    d += is_animated() ? "动态图" : "图片";
    // Color richness.
    d += (avg_sat < 0.12) ? "，黑白灰阶" : (avg_sat > 0.45) ? "，色彩鲜艳" : "，彩色";
    // Hue family.
    double hue_sum = hue_r + hue_g + hue_b;
    if (hue_sum > 0) {
        double fr = hue_r / hue_sum, fg = hue_g / hue_sum, fb = hue_b / hue_sum;
        if (fr > 0.5) d += "、整体偏暖(红/橙)";
        else if (fg > 0.5) d += "、整体偏绿";
        else if (fb > 0.5) d += "、整体偏蓝/冷";
        else d += "、色调较为均衡";
    }
    // Brightness.
    d += (avg_lum > 0.7) ? "，画面明亮" : (avg_lum < 0.3) ? "，画面偏暗" : "，亮度适中";
    // Detail density.
    d += (edge > 0.25) ? "、细节较丰富" : (edge < 0.08) ? "、画面较简洁" : "、细节适中";
    d += "。";
    return d;
}

// Meme/sticker emotion tag: a rule-based label over the same cheap pixel
// statistics (brightness, saturation, dominant hue, edge density). Used for
// QQ sticker/meme images so the description carries an emotion, not just
// colors. Rules are intentionally coarse — stickers are colorful, loud images.
std::string SoloImage::meme_emotion() const {
    if (frames_.empty()) return std::string();
    Bitmap* bmp = (Bitmap*)frames_.front().bmp;
    int w = bmp->GetWidth(), h = bmp->GetHeight();
    Rect rc(0, 0, w, h);
    BitmapData bd{};
    if (bmp->LockBits(&rc, ImageLockModeRead, PixelFormat32bppARGB, &bd) != Ok)
        return std::string();
    auto* px = static_cast<const unsigned char*>(bd.Scan0);
    int stride = bd.Stride;
    int sx = 1, sy = 1;
    while ((w / sx) * (h / sy) > 16384) { if (sx < w) sx <<= 1; if (sy < h) sy <<= 1; }
    long long sum_sat = 0, sum_edge = 0, samples = 0, hue_r = 0, hue_g = 0, hue_b = 0;
    for (int y = 0; y < h; y += sy) {
        const auto* row = px + static_cast<size_t>(y) * stride;
        for (int x = 0; x < w; x += sx) {
            const auto* p = row + static_cast<size_t>(x) * 4;
            int B = p[0], G = p[1], R = p[2];
            int mx = (R > G) ? (R > B ? R : B) : (G > B ? G : B);
            int mn = (R < G) ? (R < B ? R : B) : (G < B ? G : B);
            sum_sat += mx - mn;
            if (R >= G && R >= B) hue_r += 1;
            else if (G >= R && G >= B) hue_g += 1;
            else hue_b += 1;
            if (x - sx >= 0) {
                const auto* q = row + static_cast<size_t>(x - sx) * 4;
                sum_edge += std::abs(R - q[2]) + std::abs(G - q[1]) + std::abs(B - q[0]);
            }
            ++samples;
        }
    }
    bmp->UnlockBits(&bd);
    if (!samples) return std::string();
    double avg_sat = static_cast<double>(sum_sat) / samples / 255.0;
    double hue_sum = static_cast<double>(hue_r + hue_g + hue_b);
    double fr = hue_sum > 0 ? hue_r / hue_sum : 0.33;
    double edge = static_cast<double>(sum_edge) / (samples - (w / sx > 1 ? h / sy : 0)) / 765.0;
    if (edge > 1.0) edge = 1.0;
    // Hue normalization for "how red" (dominant warm red channel).
    double warm = fr;

    std::string tag;
    if (avg_sat > 0.45) {
        tag = "表情情绪：活泼兴奋";
    } else if (avg_sat < 0.15) {
        tag = "表情情绪：平淡冷静";
    } else {
        tag = "表情情绪：温和";
    }
    // Loud sticker: high edge density + saturated -> exaggerated / playful.
    if (edge > 0.3 && avg_sat > 0.4) tag = "表情情绪：搞怪夸张";
    // Dominant red/orange -> often anger / intensity in meme aesthetics.
    if (warm > 0.55 && avg_sat > 0.35) tag = "表情情绪：激动愤怒";
    return "，" + tag;
}

// ---- GIF-LZW encoder (single block) ----------------------------------------
namespace gif {
struct Enc {
    std::string out;   // accumulating output
    int w, h;
    void u16(int v) { out.push_back(static_cast<char>(v & 0xFF)); out.push_back(static_cast<char>((v >> 8) & 0xFF)); }

    static const int kColorBits = 8;   // global 256-color table
    // uniform 3-3-2 palette -> index
    static int idx_of(int r, int g, int b) {
        return ((r >> 5) << 5) | ((g >> 5) << 2) | (b >> 6);
    }
    static void palette_entry(int idx, int* r, int* g, int* b) {
        int rr = (idx >> 5) & 7, gg = (idx >> 2) & 7, bb = idx & 3;
        *r = rr * 255 / 7; *g = gg * 255 / 7; *b = bb * 255 / 3;
    }

    // Pack a byte stream into GIF sub-blocks (max 255 bytes each).
    void write_subblocks(const std::vector<unsigned char>& data) {
        size_t i = 0;
        while (i < data.size()) {
            size_t n = std::min<size_t>(255, data.size() - i);
            out.push_back(static_cast<char>(n));
            out.append(reinterpret_cast<const char*>(&data[i]), n);
            i += n;
        }
        out.push_back('\0');
    }

    // Standard GIF-LZW encoder. Returns the raw code stream (sub-blocks appended
    // separately by the caller via write_subblocks).
    void lzw(const std::vector<unsigned char>& indices) {
        const int min_code_size = kColorBits;            // 8
        const int clear = 1 << min_code_size;            // 256
        const int eoi = clear + 1;                       // 257
        int code_size = min_code_size + 1;               // 9
        int next = eoi + 1;                              // 258
        std::unordered_map<int, int> table;              // (prefix<<16|suffix) -> code
        int cur = -1;
        // bit packer
        std::vector<unsigned char> bits;
        unsigned int bitbuf = 0; int bitcnt = 0;
        auto emit = [&](int code) {
            bitbuf |= static_cast<unsigned int>(code) << bitcnt;
            bitcnt += code_size;
            while (bitcnt >= 8) { bits.push_back(static_cast<unsigned char>(bitbuf & 0xFF)); bitbuf >>= 8; bitcnt -= 8; }
        };
        emit(clear);
        for (unsigned char s : indices) {
            if (cur < 0) { cur = s; continue; }
            int key = (cur << 8) | s;
            auto it = table.find(key);
            if (it != table.end()) { cur = it->second; continue; }
            emit(cur);
            table[key] = next++;
            // Code width grows the instant next reaches the current width's
            // limit (decoder does the same). A `>` here desyncs the stream.
            if (next == (1 << code_size)) {
                if (code_size < 12) {
                    ++code_size;               // 9 -> 10 -> 11 -> 12
                } else {
                    // Dictionary full (12-bit max): emit clear, reset.
                    emit(clear);
                    code_size = min_code_size + 1;
                    next = eoi + 1;
                    table.clear();
                }
            }
            cur = s;
        }
        if (cur >= 0) emit(cur);
        emit(eoi);
        if (bitcnt > 0) bits.push_back(static_cast<unsigned char>(bitbuf & 0xFF));
        write_subblocks(bits);
    }

    void write_frame(Bitmap* bmp, int delay_cs) {
        // Graphic Control Extension (transparent flag off, dispose=2)
        out.push_back(0x21); out.push_back(0xF9); out.push_back(0x04);
        out.push_back(static_cast<char>(0x04));   // packed: disposal=1? use 2 (restore bg is bad); 0x04=dispose0
        u16(delay_cs);
        out.push_back(static_cast<char>(0));
        out.push_back('\0');
        // Image descriptor (no local color table)
        out.push_back(0x2C);
        u16(0); u16(0); u16(w); u16(h);
        out.push_back(static_cast<char>(0));
        // min code size
        out.push_back(static_cast<char>(kColorBits));
        // quantize + LZW
        std::vector<unsigned char> indices(static_cast<size_t>(w) * h);
        Rect rc(0, 0, w, h);
        BitmapData bd{};
        if (bmp->LockBits(&rc, ImageLockModeRead, PixelFormat32bppARGB, &bd) == Ok) {
            const auto* px = static_cast<const unsigned char*>(bd.Scan0);
            size_t k = 0;
            for (int y = 0; y < h; ++y) {
                const auto* row = px + static_cast<size_t>(y) * bd.Stride;
                for (int x = 0; x < w; ++x) {
                    const auto* p = row + static_cast<size_t>(x) * 4;
                    indices[k++] = static_cast<unsigned char>(idx_of(p[2], p[1], p[0]));
                }
            }
            bmp->UnlockBits(&bd);
        }
        lzw(indices);
    }
};
} // namespace gif

std::string SoloImage::encode_gif(std::string* err) const {
    if (frames_.empty()) { if (err) *err = "no frames"; return {}; }
    gif::Enc enc{};
    enc.w = w_; enc.h = h_;
    enc.out += "GIF89a";
    enc.u16(w_); enc.u16(h_);
    // 0xF7: global color table present, 256 colors (low 3 bits = 7 -> 2^8).
    // 0xF0 (low bits 0) would declare only 2 palette entries -> decoder shifts.
    enc.out.push_back(static_cast<char>(0xF7));
    enc.out.push_back(static_cast<char>(0));
    enc.out.push_back(static_cast<char>(0));
    // global palette (uniform 3-3-2)
    for (int i = 0; i < 256; ++i) {
        int r, g, b; gif::Enc::palette_entry(i, &r, &g, &b);
        enc.out.push_back(static_cast<char>(r));
        enc.out.push_back(static_cast<char>(g));
        enc.out.push_back(static_cast<char>(b));
    }
    // NETSCAPE loop extension (loop forever)
    enc.out.push_back(0x21); enc.out.push_back(0xFF); enc.out.push_back(0x0B);
    enc.out += "NETSCAPE2.0"; enc.out.push_back(0x03); enc.out.push_back(0x01);
    enc.u16(0); enc.out.push_back('\0');
    // frames
    for (size_t i = 0; i < frames_.size(); ++i) {
        int delay_cs = std::min(65535, std::max(2, delays_ms_[i] / 10));
        enc.write_frame((Bitmap*)frames_[i].bmp, delay_cs);
    }
    enc.out.push_back(0x3B);   // trailer
    std::string out = std::move(enc.out);
    if (err) err->clear();
    return out;
}

std::string SoloImage::encode(std::string* err) const {
    return is_animated() ? encode_gif(err) : encode_png(err);
}

bool SoloImage::create(int width, int height, const std::string& caption, std::string* err) {
    if (!gdiplus_ready()) { if (err) *err = "gdiplus not ready"; return false; }
    if (width <= 0) width = 512;
    if (height <= 0) height = 512;
    reset();
    std::unique_ptr<Bitmap> bmp(new Bitmap(width, height, PixelFormat32bppARGB));
    if (!bmp.get() || bmp->GetLastStatus() != Ok) { if (err) *err = "bitmap alloc failed"; return false; }
    Graphics g(bmp.get());
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    // Soft vertical gradient background.
    LinearGradientBrush grad(Rect(0, 0, width, height), Color(255, 48, 63, 159),
                             Color(255, 238, 90, 60), LinearGradientModeVertical);
    g.FillRectangle(&grad, 0, 0, width, height);
    SolidBrush shadow(Color(90, 0, 0, 0));
    SolidBrush white(Color(255, 255, 255, 255));
    Gdiplus::Font font(L"Arial", height / 16, FontStyleBold, UnitPixel);
    std::wstring w(caption.begin(), caption.end());
    if (w.empty()) w = L" ";
    StringFormat fmt;
    fmt.SetAlignment(StringAlignmentCenter);
    fmt.SetLineAlignment(StringAlignmentCenter);
    RectF area(0.f, 0.f, static_cast<REAL>(width), static_cast<REAL>(height));
    RectF shadow_area(3.f, 3.f, static_cast<REAL>(width), static_cast<REAL>(height));
    g.DrawString(w.c_str(), static_cast<INT>(w.size()), &font, shadow_area, &fmt, &shadow);
    g.DrawString(w.c_str(), static_cast<INT>(w.size()), &font, area, &fmt, &white);

    Frame fr; fr.bmp = bmp.release();
    frames_.push_back(std::move(fr));
    w_ = width; h_ = height;
    return true;
}

} // namespace nai

#else // non-Windows: stub (headless Linux build without GDI+)
namespace nai {
struct SoloImage::Frame {};
SoloImage::SoloImage() = default;
SoloImage::~SoloImage() {}
void SoloImage::reset() { frames_.clear(); delays_ms_.clear(); w_ = h_ = 0; }
bool SoloImage::load(const std::string&, std::string* e) { if (e) *e = "SOLO requires Windows GDI+"; return false; }
bool SoloImage::resize(int, int, std::string* e) { if (e) *e = "unavailable"; return false; }
bool SoloImage::scale(double, std::string* e) { if (e) *e = "unavailable"; return false; }
bool SoloImage::rotate(int, std::string* e) { if (e) *e = "unavailable"; return false; }
bool SoloImage::flip_horizontal(std::string* e) { if (e) *e = "unavailable"; return false; }
bool SoloImage::grayscale(std::string* e) { if (e) *e = "unavailable"; return false; }
bool SoloImage::brightness(int, std::string* e) { if (e) *e = "unavailable"; return false; }
bool SoloImage::overlay(const std::string&, int, int, std::string* e) { if (e) *e = "unavailable"; return false; }
bool SoloImage::watermark(const std::string&, int, int, int, std::string* e) { if (e) *e = "unavailable"; return false; }
std::string SoloImage::encode_png(std::string* e) const { if (e) *e = "unavailable"; return {}; }
std::string SoloImage::encode_gif(std::string* e) const { if (e) *e = "unavailable"; return {}; }
std::string SoloImage::encode(std::string* e) const { if (e) *e = "unavailable"; return {}; }
}
#endif // platform
