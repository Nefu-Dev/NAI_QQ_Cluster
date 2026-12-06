# NAI_QQ_Cluster — NAI QQ Bot (C++17)

A lightweight, low-resource, cross-platform QQ bot built from scratch in C++17.
The entire context-compression chain runs **fully offline** (spends zero
DeepSeek tokens), and the bot degrades gracefully to an embedded local model
when the user-defined token quota is exhausted.

## Architecture map (12 modules)

| # | Module | File(s) | Responsibility |
|---|--------|---------|----------------|
| 1 | Communication layer | `qq.cpp`, `utils.*` (EmojiTable) | Official QQ API: receive private/group msgs; emoji by face-id -> text (never image bytes) |
| 2 | Message formatting layer | `format.cpp` | Strict two-line format: `【P:】` persona / `【S:】` summary / `U:` user / `A:` assistant / `A:scheduled` timed |
| 3 | Context compression chain | `context.cpp`, `tokens.cpp`, `token_manager.cpp` | Offline: two-line -> local rule compression into `【S:】` (keep recent raw turns, drop old) -> phrase mining `[phrase]` -> dynamic vocabulary with low-score eviction |
| 4 | Cache layer | `cache.cpp` | Packed two-line text encoded to a local binary token stream; decoded back to two-line before every API call |
| 5 | Scheduled & auto features | `scheduler.cpp` | Independent thread + mutex; daily reset (clear history+vocab, keep persona, zero quota); timed random msgs (short interval, auto-silence); auto-reply switch |
| 6 | TTS voice synthesis | `tts.cpp` | Offline-first (ESP32-friendly), online fallback; async thread; text/voice/combined modes; system/reset/config text filtered out; audio temp cleanup |
| 7 | Quota auto-degradation | `quota.h` | Atomic counter of DeepSeek tokens; on threshold switch to embedded local model; daily reset restores remote; state shown on GUI |
| 8 | Image-recognition shunt | `vision.cpp` | Cloud mode: raw image to cloud vision; local degraded mode: offline YOLO -> text (image discarded); emoji bypass YOLO; YOLO on async thread |
| 9 | Headless desktop | `headless.cpp` | Windows Win32 offscreen DC / Linux Xvfb; no visible window; resources auto-released on exit |
| 10 | GUI control panel | `gui.cpp` | Native panel: persona, switches, intervals, daily-reset, sliders, TTS group, quota group, vision group, headless group, LLM group, QQ group, desktop-MCP group |
| 11 | API call spec | `llm.cpp` | DeepSeek v1 `/chat/completions`; fixed system prompt (prefix cache); ALL two-line+persona in a SINGLE `user.content`; thinking disabled; `max_tokens` cap |
| 12 | Rate limiting / safety | `rate.cpp` | Per-user cooldown + global per-minute request cap to prevent token overrun |
| 13 | Desktop MCP | `desktop.cpp` | Win32 screenshot (GDI+ PNG) + mouse/keyboard injection (SendInput); MCP-style `list_tools()`/`call()`; triggered via `@desktop` (zero LLM tokens) |

## Build

```bash
# Requires CMake >= 3.16 and a C++17 compiler.
# Windows: fully self-contained — uses WinHTTP (HTTP), native Win32 (GUI),
# and the bundled self-contained JSON (json_min.h). No third-party download.
# Linux:   requires libcurl-dev + Xvfb for headless.
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build          # runs the deterministic core self-test
```

Optional: enable direct local GGUF inference by embedding llama.cpp
(`-DNAI_ENABLE_LOCAL_LLM=ON`). The default local-AI path works through an
OpenAI-compatible local server and needs no extra build dependency.

## Configure

Edit `config/app_config.json` (or run the GUI panel):
- `persona`, `system_prompt_fixed`
- `qq_app_id` / `qq_app_secret` / `qq_token`, `deepseek_api_key`
- `llm_mode` — startup backend selector: `"api"` (remote DeepSeek) or
  `"local"` (local LLM). Quota degradation still overrides to local.
- `local_llm_base` / `local_model_path` — local AI runtime
- auto-reply / timed-message / daily-reset switches & intervals
- context token threshold, vocab max entries, phrase-mining cooldown
- TTS group (enabled, voice, speed, volume, send mode, cleanup)
- quota limit / consumed readout / degradation indicator
- vision group (local YOLO, model path, timeout)
- headless group (auto headless, virtual resolution) — **auto-enabled by
  default** (`headless_auto: true`): the offscreen Win32/Xvfb context is created
  at startup with zero visible windows, ready for YOLO / offline TTS / background
  rendering; turn it off to skip the offscreen allocation entirely.
- local AI / LLM group: **DeepSeek is reduced to a single API-key field**
  (base `https://api.deepseek.com/v1/chat/completions`, model `deepseek-chat`,
  `max_tokens` 800 use the config defaults — real DeepSeek v1), plus local
  server base URL / local model name / GGUF path, and a live backend indicator
  (本地降级 / 本地 / 远程)
- QQ credentials group: AppID / AppSecret / Token fields, authorization
  indicator, and the acquisition hint (QQ 开放平台; 官方 API 不支持扫码登录,
  个人号扫码属非官方协议有封号风险)
- desktop-MCP group: enable switch, immediate screenshot button, status
  indicator (`desktop_mcp_enabled`, `desktop_capture_dir`)
- rate limiting

The panel is themed and scrollable/resizable. **In GUI mode the bot is not
auto-started**: pick the startup mode (`API (DeepSeek)` / `本地 LLM`) from the
dropdown, then press 启动 to start or 停止 to stop — you can start → stop →
start freely (all subsystems are restart-safe). Headless mode still starts
automatically.

Edit-box values (persona, credentials, local AI fields) are applied when focus
leaves the field; sliders/toggles apply immediately. Changes propagate through
`notify_config_changed -> apply_config -> update_llm_config` so DeepSeek and
local AI settings take effect live without a restart.

## Run

```bash
nai_qq_bot [--config config/app_config.json] [--headless]
```

## Desktop MCP (AI sees & controls the desktop)

Two ways to use it (both gated by `desktop_mcp_enabled`):

1. **Direct command** (zero LLM tokens): send from QQ (or any inbound message):

   ```
   @desktop screenshot                    # save cache/desktop.png (GDI+)
   @desktop move 100 100                  # move mouse to absolute (x,y)
   @desktop click [left|right|middle]     # click at cursor
   @desktop dblclick                      # double click
   @desktop scroll 3                      # scroll wheel (delta)
   @desktop type 你好                     # type text
   @desktop key enter                     # press a single key
   @desktop hotkey ctrl+c                 # press a combo
   @desktop help                          # list tools
   ```

2. **AI self-calls (function calling)**: with an OpenAI-compatible model
   (DeepSeek or the local-LLM server), the AI decides on its own when to call a
   desktop tool. The desktop tools are exposed to the model as function
   schemas (`desktop MCP exposed to AI: N tool(s) via function calling`); when
   the model returns `tool_calls`, the pipeline executes them and feeds results
   back, looping up to 4 rounds before returning the final `A:` reply.
   Embedded llama.cpp / fallback (no tool support) answer directly.

The reply is delivered as a normal `A:` two-line entry. Screenshot saves to
`desktop_capture_dir` (`cache/`).

## Integration seams (where to plug real engines)

- **QQ gateway**: `QQClient::poll_once()` — replace the polling transport with
  the official WebSocket/webhook gateway (auth + JSON plumbing is complete).
- **DeepSeek**: fill `deepseek_api_key`; `DeepSeekClient` is production-ready.
- **Local AI (real)**: `LocalModel::chat()` auto-selects
  1. OpenAI-compatible local server (`local_llm_base`, e.g. `llama-server` or
     Ollama) — recommended, zero remote tokens;
  2. embedded llama.cpp (`NAI_ENABLE_LOCAL_LLM=ON` + `local_model_path`).
- **Offline TTS**: `OfflineTTS::synthesize()` — plug espeak-ng/piper/ROM table
  (ESP32-friendly WAV writer included).
- **Local YOLO**: `VisionManager::yolo_recognize()` — plug ONNX Runtime/NCNN.

## Output & layout rules

- All code/comments/terminal output in English; the final chat summary in Chinese.
- New features extend the existing architecture without breaking the
  compression or two-line chain.
- Low resource usage is prioritized throughout (no visible windows, bounded
  queues, periodic audio cleanup, atomic counters).

## Media / SOLO (sticker · gif · photo)

- **source**: always a QQ user's media message (image / animated gif / sticker).
- **flow**: received -> MediaManager.receive() stores the latest -> optional auto_reply processes and re-sends; @media [op] re-processes the last media on demand.
- **ops**: resize / grayscale / flip / watermark / none (passthrough).
- **library**: solo.cpp (SOLO) — local graphics decode/encode (PNG/JPEG/GIF/BMP, GDI+), resize/rotate/flip/grayscale/brightness/overlay/watermark, built-in GIF-LZW encoder. Async worker thread, never blocks the main message queue. Failed decode is skipped + logged (no crash).
- **config**: media_* keys in config/app_config.json (media_enabled, media_auto_reply, media_process_op, media_resize_width, media_watermark_text, media_out_dir, media_temp_cleanup_enabled). GUI group 媒体 / SOLO.
- **QQ send**: qq.cpp send_media uploads to /v2/{users|groups}/{id}/files with the correct MIME.
- **NOTE**: SOLO image understanding (baseline + local YOLO) and the local `<pic>`
  image path are complete and verified. The built-in GIF-LZW encoder was fixed and
  verified: `SOLO SMOKE PASS` (single-frame) and `GIF ANIM SMOKE PASS` (2-frame animated
  round-trip reloaded via GDI+). Fixes: code-size growth boundary (`==` not `>`),
  12-bit full → emit CLEAR + reset, and the logical-screen GCT size field (`0xF7` = 256
  colors, not `0xF0`).

## Auto-start local model + SOLO semantic image + local <pic> image

- **auto-start llama-server**: `BotCore::start()` calls `try_autostart_local_server()` —
  probes `http://127.0.0.1:<port>/health`; if down it spawns `llama-server.exe -m <gguf>
  -c 2048 --port <port> -ngl 0` hidden and waits for /health. Config: `autostart_local_server`,
  `local_server_path`, `local_server_port`. The offline model is genuinely usable —
  verified: llama-server + `<NAI_HOME>\models\nai.gguf` returns real replies
  (`/health` ok, `usage.cached_tokens` prefix-cache hits).
- **image -> SOLO -> LLM**: every received image runs SOLO semantic understanding
  (GDI+ baseline pixel statistics + local YOLO via the .venv python `tools/yolo_desc.py`).
  The Chinese description is re-injected as an ordinary user message
  (`vision.on_result -> handle -> append_and_dispatch`), so it flows to DeepSeek / local
  LLM as part of the two-line context. Verified: `VISION SMOKE PASS`
  ("…图中包含：bus,person").
- **local <pic> image**: if the AI replies with `<pic>caption</pic>`, `send_reply()`
  renders it locally (SOLO gradient background + caption text via
  `SoloImage::create`), encodes PNG, saves to `cache/pic/`, and pushes it through the
  media seam. Marker is stripped from the text. Verified: `PIC GEN SMOKE PASS`
  (create->encode_png->reload, 512×512 valid PNG).
