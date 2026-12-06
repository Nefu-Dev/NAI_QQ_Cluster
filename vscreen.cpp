// ============================================================================
// vscreen.cpp — AI 虚拟屏幕 (GDI+ offscreen canvas + virtual pointer)
// ============================================================================
#include "vscreen.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <oaidl.h>      // PROPID (gdiplus headers need it before <gdiplus.h>)
#include <gdiplus.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>
#include <sstream>
#include <vector>
#include "utils.h"

namespace nai {

using namespace Gdiplus;

// ---- GDI+ lifetime (one token per process, shared with desktop.cpp) ---------
static std::once_flag g_vs_once;
static ULONG_PTR g_vs_token = 0;
static void vs_gdiplus_ensure() {
    std::call_once(g_vs_once, [] {
        GdiplusStartupInput in;
        if (GdiplusStartup(&g_vs_token, &in, nullptr) != Ok) g_vs_token = 0;
    });
}

// ---- small helpers ---------------------------------------------------------
static std::wstring to_wide(const std::string& s) {
    if (s.empty()) return std::wstring();
    std::wstring w;
    w.resize(s.size() + 1);
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(),
                                (int)w.size());
    if (n <= 0) return std::wstring();
    w.resize((size_t)n);
    return w;
}

static Color parse_color(const std::string& tok, unsigned char alpha = 255) {
    std::string t = tok;
    if (!t.empty() && t[0] == '#') t = t.substr(1);
    if (t.size() == 3) {   // #rgb shorthand
        t = std::string(1, t[0]) + t[0] + std::string(1, t[1]) + t[1] +
            std::string(1, t[2]) + t[2];
    }
    if (t.size() != 6) {
        // named colors
        std::string l = t;
        for (auto& c : l) c = (char)::tolower(c);
        if (l == "red") t = "E74C3C";
        else if (l == "green") t = "2ECC71";
        else if (l == "blue") t = "3498DB";
        else if (l == "white") t = "FFFFFF";
        else if (l == "black") t = "000000";
        else if (l == "yellow") t = "F1C40F";
        else if (l == "orange") t = "E67E22";
        else if (l == "purple") t = "9B59B6";
        else if (l == "gray" || l == "grey") t = "95A5A6";
        else if (l == "cyan") t = "1ABC9C";
        else t = "FFFFFF";
    }
    auto hex2 = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return 0;
    };
    int r = hex2(t[0]) * 16 + hex2(t[1]);
    int g = hex2(t[2]) * 16 + hex2(t[3]);
    int b = hex2(t[4]) * 16 + hex2(t[5]);
    return Color(alpha, (BYTE)r, (BYTE)g, (BYTE)b);
}

static void split_cmds(const std::string& script, std::vector<std::string>& out) {
    out.clear();
    std::string cur;
    for (char c : script) {
        if (c == '\n' || c == '|') {
            std::string t = StringUtils::trim(cur);
            if (!t.empty()) out.push_back(t);
            cur.clear();
        } else if (c == '\r') {
            // ignore
        } else {
            cur.push_back(c);
        }
    }
    std::string t = StringUtils::trim(cur);
    if (!t.empty()) out.push_back(t);
}

static std::vector<std::string> tok(const std::string& s, size_t max_tokens = 0) {
    std::vector<std::string> v;
    std::istringstream in(s);
    std::string t;
    while (in >> t) {
        v.push_back(t);
        if (max_tokens && v.size() >= max_tokens) break;
    }
    return v;
}

// Drop the first n tokens and return the remainder verbatim (trimmed on the
// left only) — text content may contain spaces.
static std::string rest_after(const std::string& s, size_t n) {
    size_t i = 0, seen = 0;
    while (i < s.size()) {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
        if (seen == n) break;
        while (i < s.size() && s[i] != ' ' && s[i] != '\t') ++i;
        ++seen;
    }
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
    return s.substr(i);
}

// ---- widget model ----------------------------------------------------------
struct Widget {
    std::string id;
    int kind = 0;    // 0 button, 1 input
    int x = 0, y = 0, w = 0, h = 0;
    std::string label;
    std::string text;
    bool focused = false;
};

struct VScreen::Impl {
    Bitmap* canvas = nullptr;
    Graphics* g = nullptr;
    Color bg = Color(255, 20, 24, 33);
    std::vector<std::string> cmds;      // replay log
    std::vector<Widget> widgets;
    int cursor_x = -1, cursor_y = -1;
    std::mutex mu;

    Impl() {
        vs_gdiplus_ensure();
        canvas = new Bitmap(kWidth, kHeight, PixelFormat32bppARGB);
        g = new Graphics(canvas);
        g->SetSmoothingMode(SmoothingModeAntiAlias);
        g->SetTextRenderingHint(TextRenderingHintAntiAlias);
        g->SetInterpolationMode(InterpolationModeHighQualityBicubic);
        clear(Color(255, 20, 24, 33));
    }
    ~Impl() {
        delete g;
        delete canvas;
    }

    void clear(Color c) {
        bg = c;
        SolidBrush b(c);
        g->FillRectangle(&b, 0, 0, kWidth, kHeight);
    }

    Widget* find(const std::string& id) {
        for (auto& w : widgets) if (w.id == id) return &w;
        return nullptr;
    }

    void draw_text_raw(const std::wstring& txt, int x, int y, int size,
                       Color color, int wrap_w = 0) {
        Font font(L"Microsoft YaHei", (REAL)size, FontStyleRegular, UnitPixel);
        SolidBrush br(color);
        if (wrap_w > 0) {
            RectF rc((REAL)x, (REAL)y, (REAL)wrap_w, (REAL)(kHeight - y));
            StringFormat fmt;
            fmt.SetAlignment(StringAlignmentNear);
            fmt.SetLineAlignment(StringAlignmentNear);
            fmt.SetTrimming(StringTrimmingEllipsisWord);
            g->DrawString(txt.c_str(), (INT)txt.size(), &font, rc, &fmt, &br);
        } else {
            g->DrawString(txt.c_str(), (INT)txt.size(), &font, PointF((REAL)x, (REAL)y),
                          &br);
        }
    }

    // Rebuild the whole canvas from the command log (widget state may have
    // changed, e.g. an input's text or its focus ring).
    void replay() {
        SolidBrush b(bg);
        g->Clear(bg);
        g->FillRectangle(&b, 0, 0, kWidth, kHeight);
        for (const auto& c : cmds) exec(c, false);
        // Cursor marker on top.
        if (cursor_x >= 0) {
            Pen pen(Color(255, 255, 80, 80), 2.0f);
            g->DrawLine(&pen, cursor_x - 9, cursor_y, cursor_x + 9, cursor_y);
            g->DrawLine(&pen, cursor_x, cursor_y - 9, cursor_x, cursor_y + 9);
        }
    }

    // Execute one command. When record==true it is appended to the log.
    void exec(const std::string& line, bool record);
};

void VScreen::Impl::exec(const std::string& line, bool record) {
    auto t = tok(line);
    if (t.empty()) return;
    std::string op = t[0];
    for (auto& c : op) c = (char)::tolower(c);

    if (record) {
        // Widget state commands are not part of the picture.
        if (op != "button" && op != "input") {
            // keep everything else
        }
        cmds.push_back(line);
    }

    if (op == "clear" && t.size() >= 2) {
        clear(parse_color(t[1]));
        return;
    }
    if (op == "rect" && t.size() >= 6) {
        int x = atoi(t[1].c_str()), y = atoi(t[2].c_str());
        int w = atoi(t[3].c_str()), h = atoi(t[4].c_str());
        SolidBrush br(parse_color(t[5]));
        g->FillRectangle(&br, x, y, w, h);
        return;
    }
    if (op == "frame" && t.size() >= 6) {
        int x = atoi(t[1].c_str()), y = atoi(t[2].c_str());
        int w = atoi(t[3].c_str()), h = atoi(t[4].c_str());
        REAL wd = (t.size() >= 7) ? (REAL)atof(t[6].c_str()) : 2.0f;
        Pen pen(parse_color(t[5]), wd);
        g->DrawRectangle(&pen, x, y, w, h);
        return;
    }
    if (op == "rrect" && t.size() >= 7) {
        int x = atoi(t[1].c_str()), y = atoi(t[2].c_str());
        int w = atoi(t[3].c_str()), h = atoi(t[4].c_str());
        int r = atoi(t[5].c_str());
        SolidBrush br(parse_color(t[6]));
        GraphicsPath path;
        float rr = (float)std::max(0, r);
        float d = rr * 2;
        if (d > w) d = (float)w;
        if (d > h) d = (float)h;
        path.AddArc((REAL)x, (REAL)y, d, d, 180, 90);
        path.AddArc((REAL)(x + w - d), (REAL)y, d, d, 270, 90);
        path.AddArc((REAL)(x + w - d), (REAL)(y + h - d), d, d, 0, 90);
        path.AddArc((REAL)x, (REAL)(y + h - d), d, d, 90, 90);
        path.CloseFigure();
        g->FillPath(&br, &path);
        return;
    }
    if (op == "circle" && t.size() >= 5) {
        int x = atoi(t[1].c_str()), y = atoi(t[2].c_str()), r = atoi(t[3].c_str());
        unsigned char alpha = 255;
        if (t.size() >= 6) {
            int a = atoi(t[5].c_str());
            if (a > 0 && a <= 255) alpha = (unsigned char)a;
        }
        SolidBrush br(parse_color(t[4], alpha));
        g->FillEllipse(&br, x - r, y - r, r * 2, r * 2);
        return;
    }
    if (op == "line" && t.size() >= 6) {
        int x1 = atoi(t[1].c_str()), y1 = atoi(t[2].c_str());
        int x2 = atoi(t[3].c_str()), y2 = atoi(t[4].c_str());
        REAL wd = (t.size() >= 7) ? (REAL)atof(t[6].c_str()) : 2.0f;
        Pen pen(parse_color(t[5]), wd);
        g->DrawLine(&pen, x1, y1, x2, y2);
        return;
    }
    if (op == "poly" && t.size() >= 6) {
        // last two tokens are color and width when they look like them
        size_t n = t.size();
        Color col = Color(255, 255, 255, 255);
        REAL wd = 2.0f;
        size_t coord_end = n;
        std::string last = t[n - 1];
        if (!last.empty() && last[0] == '#') { col = parse_color(last); coord_end = n - 1; }
        else if (n >= 2 && !t[n - 2].empty() && t[n - 2][0] == '#') {
            col = parse_color(t[n - 2]);
            wd = (REAL)atof(t[n - 1].c_str());
            coord_end = n - 2;
        }
        Pen pen(col, wd);
        std::vector<Point> pts;
        for (size_t i = 1; i + 1 < coord_end; i += 2)
            pts.push_back(Point(atoi(t[i].c_str()), atoi(t[i + 1].c_str())));
        if (pts.size() >= 2) {
            for (size_t i = 1; i < pts.size(); ++i)
                g->DrawLine(&pen, pts[i - 1].X, pts[i - 1].Y, pts[i].X, pts[i].Y);
        }
        return;
    }
    if (op == "text" && t.size() >= 5) {
        int x = atoi(t[1].c_str()), y = atoi(t[2].c_str());
        int size = atoi(t[3].c_str());
        Color col = parse_color(t[4]);
        std::string content = rest_after(line, 5);
        draw_text_raw(to_wide(content), x, y, size, col);
        return;
    }
    if (op == "wrap" && t.size() >= 6) {
        int x = atoi(t[1].c_str()), y = atoi(t[2].c_str());
        int w = atoi(t[3].c_str());
        int size = atoi(t[4].c_str());
        Color col = parse_color(t[5]);
        std::string content = rest_after(line, 6);
        draw_text_raw(to_wide(content), x, y, size, col, w);
        return;
    }
    if (op == "image" && t.size() >= 6) {
        int x = atoi(t[1].c_str()), y = atoi(t[2].c_str());
        int w = atoi(t[3].c_str()), h = atoi(t[4].c_str());
        std::string path = rest_after(line, 5);
        Bitmap img(to_wide(path).c_str());
        if (img.GetWidth() > 0 && img.GetHeight() > 0)
            g->DrawImage(&img, Rect(x, y, w, h));
        return;
    }
    if (op == "button" && t.size() >= 7) {
        Widget wd;
        wd.id = t[1];
        wd.kind = 0;
        wd.x = atoi(t[2].c_str()); wd.y = atoi(t[3].c_str());
        wd.w = atoi(t[4].c_str()); wd.h = atoi(t[5].c_str());
        wd.label = rest_after(line, 6);
        // On replay the widget already exists: paint its stored state instead of
        // re-creating it (re-creating would wipe an input's typed text).
        Widget* target = find(wd.id);
        if (record) {
            if (target) *target = wd;
            else { widgets.push_back(wd); target = &widgets.back(); }
        } else if (!target) {
            return;
        }
        Widget& wr = *target;
        SolidBrush fill(Color(255, 44, 62, 128));
        GraphicsPath path;
        float d = 12.0f;
        path.AddArc((REAL)wr.x, (REAL)wr.y, d * 2, d * 2, 180, 90);
        path.AddArc((REAL)(wr.x + wr.w - d * 2), (REAL)wr.y, d * 2, d * 2, 270, 90);
        path.AddArc((REAL)(wr.x + wr.w - d * 2), (REAL)(wr.y + wr.h - d * 2), d * 2, d * 2, 0, 90);
        path.AddArc((REAL)wr.x, (REAL)(wr.y + wr.h - d * 2), d * 2, d * 2, 90, 90);
        path.CloseFigure();
        g->FillPath(&fill, &path);
        Pen border(Color(255, 90, 160, 255), 1.5f);
        g->DrawPath(&border, &path);
        Font f(L"Microsoft YaHei", 22.0f, FontStyleRegular, UnitPixel);
        SolidBrush tb(Color(255, 255, 255, 255));
        StringFormat fmt;
        fmt.SetAlignment(StringAlignmentCenter);
        fmt.SetLineAlignment(StringAlignmentCenter);
        RectF rc((REAL)wr.x, (REAL)wr.y, (REAL)wr.w, (REAL)wr.h);
        g->DrawString(to_wide(wr.label).c_str(), -1, &f, rc, &fmt, &tb);
        return;
    }
    if (op == "input" && t.size() >= 7) {
        Widget wd;
        wd.id = t[1];
        wd.kind = 1;
        wd.x = atoi(t[2].c_str()); wd.y = atoi(t[3].c_str());
        wd.w = atoi(t[4].c_str()); wd.h = atoi(t[5].c_str());
        wd.label = rest_after(line, 6);
        Widget* target = find(wd.id);
        if (record) {
            if (target) {
                bool focused = target->focused;
                std::string text = target->text;
                *target = wd;
                target->focused = focused;
                target->text = text;
            } else {
                widgets.push_back(wd);
                target = &widgets.back();
            }
        } else if (!target) {
            return;
        }
        Widget& wr = *target;
        SolidBrush fill(Color(255, 28, 32, 44));
        g->FillRectangle(&fill, wr.x, wr.y, wr.w, wr.h);
        Pen border(wr.focused ? Color(255, 90, 190, 255) : Color(255, 70, 80, 100),
                   wr.focused ? 2.0f : 1.0f);
        g->DrawRectangle(&border, wr.x, wr.y, wr.w, wr.h);
        Font f(L"Microsoft YaHei", 22.0f, FontStyleRegular, UnitPixel);
        std::string shown = wr.text.empty() ? wr.label : wr.text;
        SolidBrush tb(wr.text.empty() ? Color(255, 130, 140, 160) : Color(255, 255, 255, 255));
        g->DrawString(to_wide(shown).c_str(), -1, &f,
                      PointF((REAL)(wr.x + 12), (REAL)(wr.y + (wr.h - 30) / 2)), &tb);
        return;
    }
    // unknown op: ignore silently (the model may pass an occasional stray word)
}

VScreen::VScreen() : p_(new Impl()) {}
VScreen::~VScreen() { delete p_; }

std::string VScreen::draw(const std::string& script) {
    std::lock_guard<std::mutex> lk(p_->mu);
    std::vector<std::string> list;
    split_cmds(script, list);
    if (list.empty()) return "ERR:empty draw script";
    int applied = 0;
    for (const auto& c : list) {
        auto t = tok(c);
        if (t.empty()) continue;
        std::string op = t[0];
        for (auto& ch : op) ch = (char)::tolower(ch);
        // widgets are stored as commands too, so replay can repaint them
        p_->exec(c, true);
        (void)op;
        ++applied;
    }
    return "drawn:" + std::to_string(applied) + " cmd(s) on " +
           std::to_string(kWidth) + "x" + std::to_string(kHeight) +
           " canvas, widgets:" + std::to_string(p_->widgets.size());
}

std::string VScreen::control(const std::string& script) {
    std::lock_guard<std::mutex> lk(p_->mu);
    std::vector<std::string> list;
    split_cmds(script, list);
    if (list.empty()) return "ERR:empty control script";
    std::ostringstream out;
    bool first = true;
    for (const auto& c : list) {
        auto t = tok(c);
        if (t.empty()) continue;
        std::string op = t[0];
        for (auto& ch : op) ch = (char)::tolower(ch);
        if (!first) out << " | ";
        first = false;
        if (op == "click" && t.size() >= 3) {
            int x = atoi(t[1].c_str()), y = atoi(t[2].c_str());
            p_->cursor_x = x; p_->cursor_y = y;
            std::string hit;
            for (auto& w : p_->widgets) {
                if (x >= w.x && x <= w.x + w.w && y >= w.y && y <= w.y + w.h) {
                    if (w.kind == 0) {
                        hit = "clicked:" + w.id;
                        for (auto& o : p_->widgets) if (o.kind == 1) o.focused = false;
                    } else {
                        for (auto& o : p_->widgets) o.focused = false;
                        w.focused = true;
                        hit = "focused:" + w.id;
                    }
                    break;
                }
            }
            if (hit.empty()) hit = "clicked:" + std::to_string(x) + "," + std::to_string(y) +
                                    " (no widget)";
            out << hit;
            p_->replay();
        } else if (op == "move" && t.size() >= 3) {
            p_->cursor_x = atoi(t[1].c_str());
            p_->cursor_y = atoi(t[2].c_str());
            out << "moved:" << p_->cursor_x << "," << p_->cursor_y;
            p_->replay();
        } else if (op == "type") {
            std::string text = rest_after(c, 1);
            Widget* target = nullptr;
            for (auto& w : p_->widgets) if (w.kind == 1 && w.focused) { target = &w; break; }
            if (!target) {
                // type into the first input if none focused
                for (auto& w : p_->widgets) if (w.kind == 1) { target = &w; target->focused = true; break; }
            }
            if (!target) {
                out << "ERR:no input widget on the canvas (add one with: input id x y w h hint)";
            } else {
                target->text += text;
                out << "typed into " << target->id << ": " << target->text;
                p_->replay();
            }
        } else if (op == "state" || op == "info") {
            out << "widgets:" << p_->widgets.size();
            for (auto& w : p_->widgets) {
                out << " [" << w.id << (w.kind == 0 ? " button '" : " input '") << w.label
                    << "'" << (w.kind == 1 ? (" value:'" + w.text + "'" +
                                             (w.focused ? " focused" : ""))
                                           : std::string())
                    << "]";
            }
        } else if (op == "reset") {
            p_->cmds.clear();
            p_->widgets.clear();
            p_->cursor_x = p_->cursor_y = -1;
            p_->clear(Color(255, 20, 24, 33));
            out << "reset:blank canvas";
        } else {
            out << "ERR:unknown control op '" << op << "' (use click/type/move/state/reset)";
        }
    }
    return out.str();
}

// ---- PNG encoder -----------------------------------------------------------
static int get_png_clsid(CLSID* clsid) {
    UINT n = 0, sz = 0;
    if (GetImageEncodersSize(&n, &sz) != Ok || sz == 0) return -1;
    auto info = (ImageCodecInfo*)malloc(sz);
    if (!info) return -1;
    GetImageEncoders(n, sz, info);
    int idx = -1;
    for (UINT i = 0; i < n; ++i) {
        if (wcscmp(info[i].MimeType, L"image/png") == 0) { *clsid = info[i].Clsid; idx = 0; break; }
    }
    free(info);
    return idx;
}

std::string VScreen::state() {
    std::lock_guard<std::mutex> lk(p_->mu);
    std::ostringstream o;
    o << "canvas " << kWidth << "x" << kHeight << ", " << p_->cmds.size()
      << " drawing cmd(s)";
    // Summarise the command log compactly (text content truncated).
    if (!p_->cmds.empty()) {
        o << "; ops:";
        for (size_t i = 0; i < p_->cmds.size() && i < 40; ++i) {
            auto t = tok(p_->cmds[i]);
            if (t.empty()) continue;
            std::string body = p_->cmds[i];
            if (body.size() > 46) body = body.substr(0, 46) + "…";
            o << " [" << body << "]";
        }
    }
    o << "; widgets:" << p_->widgets.size();
    for (const auto& w : p_->widgets) {
        o << " [" << w.id << (w.kind == 0 ? " button '" : " input '") << w.label << "'";
        if (w.kind == 1) o << " value:'" << w.text << "'" << (w.focused ? " focused" : "");
        o << "]";
    }
    return o.str();
}

std::string VScreen::capture(const std::string& out_path) {
    std::lock_guard<std::mutex> lk(p_->mu);
    StringUtils::ensure_dir("cache/vscreen");
    std::string path = out_path;
    if (path.empty())
        path = "cache/vscreen/vs_" + std::to_string(GetTickCount64()) + ".png";
    CLSID png;
    if (get_png_clsid(&png) != 0) return "ERR:no png encoder";
    std::wstring wp = to_wide(path);
    if (p_->canvas->Save(wp.c_str(), &png, nullptr) != Ok)
        return "ERR:save png failed: " + path;
    return "saved:" + path + " size:" + std::to_string(kWidth) + "x" +
           std::to_string(kHeight);
}

std::string VScreen::poster(const std::string& caption, const std::string& out_path) {
    {
        std::lock_guard<std::mutex> lk(p_->mu);
        p_->cmds.clear();
        p_->widgets.clear();
        p_->cursor_x = p_->cursor_y = -1;

        // Deterministic palette from the caption hash (same caption, same look).
        uint64_t h = StringUtils::fnv1a(caption);
        static const char* pals[][3] = {
            {"1B2A4A", "3D6EC9", "F5D76E"},
            {"241C3A", "7A3FB5", "FF9F43"},
            {"0F3B3A", "1E9E8C", "F0F3BD"},
            {"3A1C1C", "C0392B", "F7DC6F"},
            {"16213E", "0F3460", "E94560"},
        };
        const char** pal = pals[h % 5];
        std::string bg = std::string("#") + pal[0];
        std::string accent = std::string("#") + pal[1];
        std::string hi = std::string("#") + pal[2];

        std::string script;
        script += "clear " + bg + "\n";
        script += "rrect 60 60 1160 600 28 #0E1220\n";
        script += "frame 60 60 1160 600 " + accent + " 3\n";
        // accent bar + soft decorative glows on the panel
        script += "rect 60 60 1160 10 " + accent + "\n";
        script += "circle 1120 120 110 " + accent + " 70\n";
        script += "circle 200 620 80 " + hi + " 55\n";
        script += "circle 1180 630 60 " + hi + " 40\n";
        script += "text 110 110 22 #8FA6C8 AI 生成 · 虚拟屏幕\n";
        char buf[512];
        snprintf(buf, sizeof(buf), "text 110 150 44 %s AI 画图\n", hi.c_str());
        script += buf;
        snprintf(buf, sizeof(buf), "wrap 110 240 1000 40 #FFFFFF %s\n", caption.c_str());
        script += buf;
        script += "text 110 610 22 #7F8FA6 1280x720 · GDI+ 真实中文字体\n";
        script += "text 110 610 22 #7F8FA6 1280x720 · GDI+ 真实中文字体\n";

        std::vector<std::string> list;
        split_cmds(script, list);
        for (const auto& c : list) p_->exec(c, true);
    }
    return capture(out_path);
}

} // namespace nai
#endif // _WIN32
