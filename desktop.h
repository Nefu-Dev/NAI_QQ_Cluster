// ============================================================================
// desktop.h — DesktopMCP (local desktop control "MCP" tool layer, Win32)
// ----------------------------------------------------------------------------
// Lets the AI "see" the desktop (screenshot -> PNG) and control it (mouse &
// keyboard via SendInput). Exposes an MCP-style tool catalog and a call()
// dispatcher so an LLM client or the message pipeline can invoke desktop
// tools by name. Low resource: no external libs beyond GDI+ (system) for PNG
// encoding and Win32 SendInput for input injection. Command-triggered from
// the message pipeline, so it spends zero LLM tokens.
// ============================================================================
#ifndef NAI_DESKTOP_H
#define NAI_DESKTOP_H

#include <string>
#include <vector>

#include "vscreen.h"

namespace nai {

// MCP-style tool descriptor.
struct DesktopToolSpec {
    std::string name;
    std::string description;
    std::string parameters_json;  // JSON object schema, as string
};

// Local desktop control tool layer.
//   capture_png()  : primary-screen -> PNG file (GDI+).
//   list_tools()   : MCP-style catalog (name/description/parameters_json).
//   call(name,args): execute a tool and return a result string.
class DesktopMCP {
public:
    explicit DesktopMCP(bool enabled) : enabled_(enabled) {}
    DesktopMCP() = default;

    bool enabled() const { return enabled_; }
    void set_enabled(bool e) { enabled_ = e; }

    // Current primary-screen size in pixels.
    static void screen_size(int& w, int& h);

    // Capture the primary screen into a PNG at out_path. Returns the path on
    // success, or an error message starting with "ERR:" otherwise.
    std::string capture_png(const std::string& out_path) const;

    // Capture a screen region (x y w h) into a PNG at out_path.
    std::string capture_region(const std::string& out_path, int x, int y,
                               int w, int h) const;

    // MCP-style tool catalog.
    std::vector<DesktopToolSpec> list_tools() const;

    // Execute tool 'name' with 'args' (space-separated or JSON). Returns a
    // short result string; errors are prefixed "ERR:".
    std::string call(const std::string& name, const std::string& args);

private:
    // Mouse tools.
    std::string tool_move(const std::string& args);
    std::string tool_click(const std::string& args);
    std::string tool_dblclick(const std::string& args);
    std::string tool_scroll(const std::string& args);
    // Keyboard tools.
    std::string tool_type(const std::string& args);
    std::string tool_key(const std::string& args);
    std::string tool_hotkey(const std::string& args);
    // Extended desktop observation / control tools.
    std::string tool_screen_info();
    std::string tool_mouse_pos();
    std::string tool_window_list();
    std::string tool_window_active();
    std::string tool_window_focus(const std::string& args);
    std::string tool_clipboard_get();
    std::string tool_clipboard_set(const std::string& args);
    std::string tool_volume_get();
    std::string tool_volume_set(const std::string& args);
    std::string tool_sleep_ms(const std::string& args);
    std::string tool_process_list();
    std::string tool_open_url(const std::string& args);
    std::string tool_shot_region(const std::string& args);
    std::string tool_gen_image(const std::string& args);
    std::string tool_vdesktop_download(const std::string& args);
    std::string tool_vdesktop_list();
    std::string tool_vdesktop_read(const std::string& args);
    std::string tool_vdesktop_save(const std::string& args);
    // AI virtual screen (offscreen GDI+ canvas): draw / capture / operate.
    std::string tool_vscreen_draw(const std::string& args);
    std::string tool_vscreen_shot(const std::string& args);
    std::string tool_vscreen_control(const std::string& args);
    std::string tool_vscreen_state(const std::string& args);

    bool enabled_ = true;
    VScreen vscreen_;   // persistent canvas owned by the AI
};

// Split a string into whitespace-separated tokens.
std::vector<std::string> split_ws(const std::string& s);

} // namespace nai
#endif // NAI_DESKTOP_H
