// ============================================================================
// core.h — BotCore (lifecycle + module wiring)
// ----------------------------------------------------------------------------
// Owns the full system lifecycle: config load, headless pre-init, QQ receive
// loop, message pipeline, scheduler, TTS, vision, and the GUI control panel.
//   start()  : init everything, launch background threads.
//   run_gui(): run the blocking control panel (background threads keep running).
//   stop()   : persist state, join threads, release offscreen resources.
// ============================================================================
#ifndef NAI_CORE_H
#define NAI_CORE_H

#include <memory>
#include <string>

#include "chat.h"
#include "config.hpp"
#include "headless.h"
#include "qq.h"
#include "scheduler.h"

namespace nai {

class BotCore {
public:
    explicit BotCore(std::string config_path);
    ~BotCore();

    bool load_config(std::string* err);
    bool start(std::string* err);
    void run_gui();
    void stop();

    AppConfig& config() { return config_; }
    MessagePipeline& pipeline() { return *pipeline_; }

private:
    void apply_config();
    void wire_scheduler();
    void persist_all();
    void try_autostart_local_server();

    std::string config_path_;
    AppConfig config_;
    HeadlessContext headless_;
    std::unique_ptr<QQClient> qq_;
    std::unique_ptr<MessagePipeline> pipeline_;
    Scheduler scheduler_;
};

} // namespace nai
#endif // NAI_CORE_H
