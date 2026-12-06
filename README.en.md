# NAI_QQ_Cluster — NAI QQ Bot (C++17)

A lightweight, low-resource QQ bot written from scratch in C++17. The full
context-compression chain runs offline (zero DeepSeek tokens), and the bot
degrades gracefully to an embedded local model once the token quota is used up.

## Highlights

- **13 modules**: QQ API layer, two-line message format, offline context
  compression, packed binary cache, scheduler, TTS, quota degradation, vision
  (cloud + local YOLO), headless desktop, native GUI panel, LLM client,
  rate limiting, and desktop MCP.
- **Offline-first**: persona/phrase compression and the local LLM fallback need
  no network. Cloud vision and TTS are optional.
- **Windows native**: WinHTTP, Win32 GUI, GDI+ and Media Foundation; Linux
  builds use libcurl + Xvfb for headless mode.
- **Local AI**: works with any OpenAI-compatible server (`llama-server`,
  Ollama, ...) and can auto-start it; embedding llama.cpp is optional
  (`-DNAI_ENABLE_LOCAL_LLM=ON`).

## Build

```bash
# Requires CMake >= 3.16 and a C++17 compiler.
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build
```

`rebuild.py` is a direct MinGW build script. Override the toolchain with the
`GXX` / `WINDRES` environment variables:

```bash
GXX=g++ WINDRES=windres python rebuild.py
```

## Configure

Copy `config/app_config.json` next to the executable (or create it via the GUI)
and fill in your own values:

- `persona`, `system_prompt_fixed`
- `qq_app_id` / `qq_app_secret` / `qq_token`
- `deepseek_api_key`, `llm_mode` (`"api"` or `"local"`)
- `local_llm_base`, `local_model_path`, `local_server_path`
- vision / TTS / scheduler / rate-limit groups

Paths in this repository are relative or placeholders. Point the following at
your own installation:

| Setting | Meaning |
|---------|---------|
| `local_server_path` | `llama-server.exe` location (empty disables autostart) |
| `solo_python` | Python interpreter of your virtualenv (empty disables YOLO) |
| `solo_yolo_model` / `yolo_model_path` | `yolov8n.onnx` path |
| `YOLO_MODEL` (env) | overrides the model used by `tools/yolo_desc.py` |
| `NAI_HOME` (env) | root used by `start_local_ai.ps1` |

`config/app_config.json` contains credentials and is git-ignored. Never commit
real keys.

## Run

```bash
nai_qq_bot [--config config/app_config.json] [--headless]
```

## Notes

- See `README.md` for the full module map, desktop-MCP commands and the
  SOLO/media pipeline.
- `vdesktop/` contains the experimental virtual desktop component.
