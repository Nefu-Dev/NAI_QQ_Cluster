# ============================================================================
# CMakeLists.txt — NAI_QQ_Cluster (NAI QQ Bot)
# ----------------------------------------------------------------------------
# C++17, low-resource, cross-platform.
#   * Core logic (format / context / cache / quota / scheduler / chat) is
#     compiled into a static library with NO network dependency, so it can be
#     unit-tested on any host.
#   * Network-dependent modules (qq / llm / tts-online) are guarded by
#     NAI_ENABLE_NETWORK and only linked when enabled.
#   * JSON uses nlohmann/json (single header) pulled via FetchContent.
#   * HTTP on Windows uses WinHTTP (no external dependency); on non-Windows
#     it uses libcurl (find_package(CURL)).
# ============================================================================
cmake_minimum_required(VERSION 3.16)
project(NAI_QQ_Cluster VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# ---------------------------------------------------------------------------
# Options
# ---------------------------------------------------------------------------
option(NAI_ENABLE_NETWORK "Build network modules (QQ API / DeepSeek / online TTS)" ON)
option(NAI_BUILD_GUI      "Build the native control panel" ON)
# Direct local LLM inference via embedded llama.cpp (loads .gguf directly).
# When OFF, the local-AI path still works through an OpenAI-compatible local
# server (llama.cpp `llama-server` / Ollama) on local_llm_base.
option(NAI_ENABLE_LOCAL_LLM "Embed llama.cpp for direct GGUF inference" OFF)

# ---------------------------------------------------------------------------
# Dependencies
# ---------------------------------------------------------------------------
# The project is fully self-contained: JSON is provided by json_min.h, HTTP on
# Windows uses WinHTTP (no external dep), GUI uses native Win32. On non-Windows
# the optional network modules require libcurl (find_package(CURL)).

# ---------------------------------------------------------------------------
# Core static library (network-independent)
# ---------------------------------------------------------------------------
set(NAI_CORE_SOURCES
    utils.cpp
    tokens.cpp
    config.cpp
    format.cpp
    context.cpp
    cache.cpp
    rate.cpp
    scheduler.cpp
    token_manager.cpp
    chat.cpp
    media.cpp
    solo.cpp
    headless.cpp
    desktop.cpp
    vscreen.cpp
)

add_library(nai_qq_core STATIC ${NAI_CORE_SOURCES})
target_include_directories(nai_qq_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(nai_qq_core PRIVATE
    $<$<CXX_COMPILER_ID:MSVC>:/W4>
    $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wall -Wextra>)
target_compile_definitions(nai_qq_core PUBLIC
    NAI_BUILD_GUI=$<BOOL:${NAI_BUILD_GUI}>)
# Desktop control (screenshot/GDI+ + input) and headless offscreen need Win32 libs.
if(WIN32)
    target_link_libraries(nai_qq_core PUBLIC gdiplus gdi32 user32 ole32 oleaut32)
endif()

# ---------------------------------------------------------------------------
# Optional: network modules (QQ / LLM / online TTS)
# ---------------------------------------------------------------------------
if(NAI_ENABLE_NETWORK)
    set(NAI_NET_SOURCES
        qq.cpp
        llm.cpp
        tts.cpp
        vision.cpp
        http.cpp
        web.cpp
        browser.cpp
    )
    add_library(nai_qq_net STATIC ${NAI_NET_SOURCES})
    target_link_libraries(nai_qq_net PUBLIC nai_qq_core)
    target_compile_definitions(nai_qq_net PUBLIC NAI_ENABLE_NETWORK=1)
    if(WIN32)
        target_link_libraries(nai_qq_net PRIVATE winhttp)
    else()
        find_package(CURL REQUIRED)
        target_link_libraries(nai_qq_net PUBLIC CURL::libcurl)
    endif()
else()
    set(NAI_NET_SOURCES http.cpp tts.cpp vision.cpp web.cpp browser.cpp)
    add_library(nai_qq_net STATIC ${NAI_NET_SOURCES})
    target_link_libraries(nai_qq_net PUBLIC nai_qq_core)
endif()

# ---------------------------------------------------------------------------
# Optional: embedded llama.cpp for direct local GGUF inference
# ---------------------------------------------------------------------------
if(NAI_ENABLE_LOCAL_LLM)
    include(FetchContent)
    FetchContent_Declare(llamacpp
        GIT_REPOSITORY https://github.com/ggml-org/llama.cpp.git
        GIT_TAG master
        GIT_SHALLOW TRUE)
    set(LLAMA_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(LLAMA_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(LLAMA_BUILD_SERVER OFF CACHE BOOL "" FORCE)
    set(LLAMA_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
    set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(llamacpp)
    target_compile_definitions(nai_qq_net PUBLIC NAI_ENABLE_LOCAL_LLM=1)
    target_link_libraries(nai_qq_net PRIVATE llama)
endif()

# ---------------------------------------------------------------------------
# Optional: GUI control panel (Win32 native)
# ---------------------------------------------------------------------------
set(NAI_GUI_SOURCES gui.cpp)
add_library(nai_qq_gui STATIC ${NAI_GUI_SOURCES})
target_link_libraries(nai_qq_gui PUBLIC nai_qq_core nai_qq_net)
if(WIN32 AND NAI_BUILD_GUI)
    target_compile_definitions(nai_qq_gui PUBLIC NAI_BUILD_GUI=1)
    target_link_libraries(nai_qq_gui PRIVATE user32 gdi32 comctl32)
endif()

# ---------------------------------------------------------------------------
# Executable
# ---------------------------------------------------------------------------
set(NAI_APP_SOURCES main.cpp core.cpp)
if(WIN32)
    set(NAI_APP_SOURCES main.cpp core.cpp main_windows.rc)
endif()
add_executable(nai_qq_bot ${NAI_APP_SOURCES})
target_link_libraries(nai_qq_bot PRIVATE nai_qq_gui)
if(WIN32)
    target_compile_definitions(nai_qq_bot PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
endif()

# ---------------------------------------------------------------------------
# Tests (optional)
# ---------------------------------------------------------------------------
enable_testing()
add_executable(nai_qq_selftest tests/selftest.cpp)
target_link_libraries(nai_qq_selftest PRIVATE nai_qq_core nai_qq_net)
add_test(NAME nai_qq_selftest COMMAND nai_qq_selftest)
