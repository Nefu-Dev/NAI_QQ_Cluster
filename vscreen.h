// ============================================================================
// vscreen.h — VScreen (AI 虚拟屏幕)
// ----------------------------------------------------------------------------
// A persistent offscreen canvas the AI owns: it can paint primitives / text
// with a real Chinese font, capture it to PNG, look at it (vision), and
// "operate" it (virtual pointer, clickable widgets, text inputs) — all without
// touching the user's real desktop.
//
// The canvas is a GDI+ bitmap; every drawing command is recorded so the canvas
// can be replayed when widget state changes (an input's text, focus ring).
// ============================================================================
#ifndef NAI_VSCREEN_H
#define NAI_VSCREEN_H

#include <string>
#include <vector>

namespace nai {

class VScreen {
public:
    VScreen();
    ~VScreen();

    // Canvas size (fixed so coordinates are stable for the model).
    static const int kWidth = 1280;
    static const int kHeight = 720;

    // Execute a drawing script. Commands are separated by newline or '|'.
    //   clear #112233
    //   rect x y w h #rrggbb
    //   frame x y w h #rrggbb [width]
    //   rrect x y w h radius #rrggbb
    //   circle x y r #rrggbb
    //   line x1 y1 x2 y2 #rrggbb [width]
    //   poly x1 y1 x2 y2 x3 y3 ... #rrggbb [width]
    //   text x y size #rrggbb content goes here to end of command
    //   wrap x y w size #rrggbb wrapped paragraph text
    //   image x y w h path
    //   button id x y w h label
    //   input id x y w h placeholder
    // Returns a short report; errors start with "ERR:".
    std::string draw(const std::string& script);

    // Virtual pointer / widget interaction:
    //   click x y | type text | state | move x y | reset
    std::string control(const std::string& script);

    // Save the canvas as PNG. Returns "saved:<path> size:<w>x<h>".
    std::string capture(const std::string& out_path);

    // Ground-truth text summary of the canvas: what was drawn and what the
    // widgets currently hold (exact, no vision guesswork).
    std::string state();

    // Compose a decorative poster around a caption (replaces the old SOLO
    // bitmap-font renderer, which produced garbled glyphs).
    std::string poster(const std::string& caption, const std::string& out_path);

private:
    struct Impl;
    Impl* p_;
};

} // namespace nai
#endif // NAI_VSCREEN_H
