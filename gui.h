// ============================================================================
// gui.h — ControlPanel (native GUI control panel)
// ----------------------------------------------------------------------------
// A minimal native control panel exposing every configurable knob:
//   * persona text editor
//   * auto-reply switch, timed-message switch, timed min/max interval
//   * daily reset time + reset switch + one-click manual reset button
//   * context token threshold slider, vocab max-entries slider,
//     phrase-mining cooldown slider
//   * TTS group : master switch, voice combo, speed slider, volume slider,
//     send-mode radio, temp-audio auto-cleanup switch
//   * quota group : token-limit input, consumed-token readout, degradation
//     status indicator
//   * vision group : local YOLO checkbox, model path input, timeout config,
//     status indicator
//   * headless group : auto-headless checkbox, virtual resolution, running status
//
// On non-Windows / when NAI_BUILD_GUI is off the class degrades to a no-op so
// the headless bot still compiles and runs.
// ============================================================================
#ifndef NAI_GUI_H
#define NAI_GUI_H

#include <functional>
#include <string>

#include "config.hpp"

namespace nai {

class ControlPanel {
public:
    ControlPanel() = default;

    // Create and run the panel (blocking). Callbacks let the pipeline react.
    void set_config(AppConfig* cfg) { cfg_ = cfg; }
    void set_on_config_changed(std::function<void()> cb) { on_config_changed_ = std::move(cb); }
    void set_on_manual_reset(std::function<void()> cb) { on_manual_reset_ = std::move(cb); }
    // Start/stop the bot from the panel. on_start returns success + error string.
    void set_on_start(std::function<bool(std::string*)> cb) { on_start_ = std::move(cb); }
    void set_on_stop(std::function<void()> cb) { on_stop_ = std::move(cb); }

    // Public accessors used by the native window procedure.
    AppConfig* config() { return cfg_; }
    void notify_config_changed() { if (on_config_changed_) on_config_changed_(); }
    void notify_manual_reset() { if (on_manual_reset_) on_manual_reset_(); }
    bool start_bot(std::string* err) { return on_start_ ? on_start_(err) : false; }
    void stop_bot() { if (on_stop_) on_stop_(); }

    // Blocking run on the calling thread.
    void run();

private:
    AppConfig* cfg_ = nullptr;
    std::function<void()> on_config_changed_;
    std::function<void()> on_manual_reset_;
    std::function<bool(std::string*)> on_start_;
    std::function<void()> on_stop_;
};

} // namespace nai
#endif // NAI_GUI_H
