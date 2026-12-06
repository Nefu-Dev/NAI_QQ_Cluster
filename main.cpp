// ============================================================================
// main.cpp — NAI QQ Bot entry point
// ----------------------------------------------------------------------------
// Usage:
//   nai_qq_bot [--config <path>] [--headless]
// Default config: config/app_config.json
// ============================================================================
#include "core.h"
#include "utils.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <unwind.h>
#include <exception>
#include <cstdlib>

// ---- Startup crash diagnostics ---------------------------------------------
// Dump the faulting thread's backtrace to logs/crash_stack.txt using the
// libgcc unwinder (works on any thread, no debugger required). The addresses
// can be mapped to function names with:
//   addr2line -f -C -e nai_qq_bot.exe <address>
static _Unwind_Reason_Code crash_trace_cb(struct _Unwind_Context* ctx, void* arg) {
    uintptr_t pc = _Unwind_GetIP(ctx);
    if (pc) {
        std::fprintf(static_cast<std::FILE*>(arg), "0x%llx\n",
                     static_cast<unsigned long long>(pc));
    }
    return _URC_NO_REASON;
}
static LONG WINAPI crash_filter(EXCEPTION_POINTERS* ep) {
    std::FILE* f = std::fopen("logs/crash_stack.txt", "w");
    if (f) {
        std::fprintf(f, "code=0x%08x\n",
                     static_cast<unsigned>(ep->ExceptionRecord->ExceptionCode));
        _Unwind_Backtrace(crash_trace_cb, f);
        std::fclose(f);
    }
    return EXCEPTION_CONTINUE_SEARCH;  // let the process terminate as usual
}
// Print the message of any uncaught C++ exception (any thread) before abort.
static void terminate_handler() {
    std::FILE* f = std::fopen("logs/terminate.txt", "w");
    if (f) {
        std::fprintf(f, "thread=0x%lx base=0x%llx\n",
                     static_cast<unsigned long>(GetCurrentThreadId()),
                     static_cast<unsigned long long>(
                         reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr))));
        try {
            std::rethrow_exception(std::current_exception());
        } catch (const std::exception& e) {
            std::fprintf(f, "uncaught exception: %s\n", e.what());
        } catch (...) {
            std::fprintf(f, "uncaught exception: unknown type\n");
        }
        _Unwind_Backtrace(crash_trace_cb, f);
        std::fclose(f);
    }
    std::abort();
}
#endif

int main(int argc, char** argv) {
#if defined(_WIN32)
    SetUnhandledExceptionFilter(crash_filter);
    std::set_terminate(terminate_handler);
#endif
    std::string config_path = "config/app_config.json";
    bool headless = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--config") == 0 && i + 1 < argc) {
            config_path = argv[++i];
        } else if (std::strcmp(argv[i], "--headless") == 0) {
            headless = true;
        }
    }

    nai::Logger::init("logs/nai_qq_bot.log", nai::LogLevel::Info);
    nai::Logger::info("main", "NAI_QQ_Cluster starting (headless=" +
                      std::string(headless ? "1" : "0") + ")");

    nai::BotCore bot(config_path);
    std::string err;
    if (!bot.load_config(&err)) {
        nai::Logger::error("main", "config load failed: " + err);
        std::fprintf(stderr, "config load failed: %s\n", err.c_str());
        return 2;
    }

#if defined(NAI_BUILD_GUI) && NAI_BUILD_GUI
    if (!headless) {
        // GUI mode: the bot is NOT auto-started — the panel's 启动/停止 buttons
        // control the lifecycle, so the user can set config first then start.
        bot.run_gui(); // blocking; background threads run only while started
    } else {
        if (!bot.start(&err)) {
            nai::Logger::error("main", "start failed: " + err);
            std::fprintf(stderr, "start failed: %s\n", err.c_str());
            return 3;
        }
        nai::Logger::info("main", "headless mode: running (Ctrl+C to stop)");
        while (true) std::this_thread::sleep_for(std::chrono::seconds(3600));
    }
#else
    if (!bot.start(&err)) {
        nai::Logger::error("main", "start failed: " + err);
        std::fprintf(stderr, "start failed: %s\n", err.c_str());
        return 3;
    }
    (void)headless;
    nai::Logger::info("main", "running without GUI (Ctrl+C to stop)");
    while (true) std::this_thread::sleep_for(std::chrono::seconds(3600));
#endif

    bot.stop();
    nai::Logger::shutdown();
    return 0;
}
