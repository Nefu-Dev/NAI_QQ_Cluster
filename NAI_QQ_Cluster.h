// ============================================================================
// NAI_QQ_Cluster.h
// ----------------------------------------------------------------------------
// Master header for the NAI QQ Bot (NAI_QQ_Cluster).
//
// A lightweight, low-resource, cross-platform C++17 QQ bot that:
//   * receives private/group messages via the official QQ API (communication
//     layer), translating emoji-by-ID into text (never passing image bytes)
//   * normalizes every message into a strict two-line format
//       [P:] persona | [S:] summary | [U:] user | [A:] assistant,
//       where A:[scheduled] marks autonomous timed messages
//   * runs the ENTIRE context-compression chain fully offline (no DeepSeek
//     tokens spent): two-line normalization -> local rule compression into a
//     [S:] summary (keeping recent raw turns, dropping old) -> phrase mining
//     (packing continuous high-frequency phrases as [phrase]) -> dynamic
//     vocabulary with low-score eviction
//   * caches the packed two-line text as a local binary token stream, and
//     decodes it back to two-line before every API call
//   * provides GUI-configurable scheduling / auto features (daily reset,
//     timed random messages with auto-silence, auto-reply)
//   * provides a TTS voice synthesis module (offline-first, ESP32-friendly,
//     online fallback) with independent async thread + audio cleanup
//   * provides an atomic-token quota module that degrades to an embedded
//     local small model when the user quota is exhausted, and restores the
//     remote DeepSeek API after the daily reset zeroes the counter
//   * shunts image messages to cloud vision (remote mode) or to a
//     lightweight local YOLO thread (degraded mode); emoji never go to YOLO
//   * runs headless on Windows (Win32 offscreen DC) and Linux (Xvfb), and
//     exposes a minimal GUI control panel
//
// This header is the single aggregation point for all module headers. See
// README.md for build/run instructions and the full architecture map.
// ============================================================================
#ifndef NAI_QQ_CLUSTER_H
#define NAI_QQ_CLUSTER_H

#include <string>

// ----------------------------------------------------------------------------
// Project identity
// ----------------------------------------------------------------------------
namespace nai {
inline constexpr const char* kProjectName   = "NAI_QQ_Cluster";
inline constexpr const char* kVersionMajor  = "1";
inline constexpr const char* kVersionMinor  = "0";
inline constexpr const char* kVersion       = "1.0.0";

// Two-line message markers (the single source of truth for the format).
// A two-line entry is:  marker-line "\n" content-line.
inline constexpr const char* kPersonaMarker  = "P:";
inline constexpr const char* kSummaryMarker  = "S:";
inline constexpr const char* kUserMarker     = "U:";
inline constexpr const char* kAssistantMarker= "A:";
inline constexpr const char* kScheduledTag   = "scheduled";

// Marker prefix glyphs used at the start of a marker line.
inline constexpr const char* kMarkerPrefix   = "";
} // namespace nai

// ----------------------------------------------------------------------------
// Aggregate every module header.
// ----------------------------------------------------------------------------
#include "utils.h"            // Logger, StringUtils, EmojiTable
#include "tokens.h"           // TokenEstimator / token budget
#include "config.hpp"         // AppConfig + GUI-configurable parameters
#include "format.h"           // TwoLineFormatter / TwoLineEntry
#include "context.h"          // Vocabulary, PhraseMiner, ContextCompressor
#include "cache.h"            // TokenCache (binary token-stream persistence)
#include "quota.h"            // QuotaManager (atomic degradation module)
#include "scheduler.h"        // Scheduler (daily reset + timed random msgs)
#include "llm.h"              // LLMClient / DeepSeekClient / LocalModel
#include "qq.h"               // QQClient (official QQ API communication layer)
#include "tts.h"              // TTSManager / TTSBackend (voice synthesis)
#include "vision.h"           // VisionManager (cloud / local YOLO shunt)
#include "headless.h"         // HeadlessContext (Win32 offscreen / Xvfb)
#include "chat.h"             // Message structs + MessagePipeline
#include "gui.h"              // ControlPanel
#include "core.h"             // BotCore (lifecycle + wiring)

#endif // NAI_QQ_CLUSTER_H
