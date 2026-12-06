# ============================================================================
# start_local_ai.ps1 — One-click local AI bring-up for NAI_QQ_Cluster.
# ----------------------------------------------------------------------------
#   * Starts llama-server.exe with the user's own local model (nai.gguf) on
#     port 8080 as an OpenAI-compatible /v1/chat/completions endpoint. This is
#     the "original local model" that NAI_QQ_Cluster's local LLM mode (and
#     quota-degraded fallback) connects to.
#   * Detects whether a vision (VLM) model is present so SOLO image semantic
#     understanding can upgrade from (baseline + YOLO) to real VLM description.
#   * Usage:  powershell -ExecutionPolicy Bypass -File start_local_ai.ps1
# ============================================================================
$ErrorActionPreference = "Stop"

# Root of your local AI assets. Override with the NAI_HOME environment variable.
$NAI_HOME   = $env:NAI_HOME
if (-not $NAI_HOME) { $NAI_HOME = "C:\path\to\AI_Cluster\NAI" }
$LLAMA_DIR  = Join-Path $NAI_HOME "tools\llama.cpp"
$SERVER     = Join-Path $LLAMA_DIR "llama-server.exe"
$MODELS     = Join-Path $NAI_HOME "models"
$LOCAL_MODEL= Join-Path $MODELS "nai.gguf"
$PORT       = 8080
$VENV_PY    = Join-Path $NAI_HOME ".venv\Scripts\python.exe"
$YOLO_ONNX  = Join-Path $MODELS "yolov8n.onnx"

Write-Host ""
Write-Host "=== NAI_QQ_Cluster - Local AI bring-up ==="

# --- 1) original local text model server -------------------------------
if (-not (Test-Path -LiteralPath $SERVER)) {
    Write-Host "[FAIL] llama-server.exe not found at $SERVER" -ForegroundColor Red
    Write-Host "Put llama.cpp binaries under: $LLAMA_DIR" -ForegroundColor Yellow
} elseif (-not (Test-Path -LiteralPath $LOCAL_MODEL)) {
    Write-Host "[FAIL] local model nai.gguf not found at $LOCAL_MODEL" -ForegroundColor Red
} else {
    # Already running?
    $up = $false
    try { $up = (Invoke-RestMethod -Uri "http://127.0.0.1:$PORT/health" -TimeoutSec 2).status -eq "ok" } catch {}
    if ($up) {
        Write-Host "[OK] local model server already running on :$PORT" -ForegroundColor Green
    } else {
        Write-Host "[..] starting llama-server with $LOCAL_MODEL ..." -ForegroundColor Cyan
        $p = Start-Process -FilePath $SERVER -ArgumentList "-m","`"$LOCAL_MODEL`"","-c","2048","--port","$PORT","-ngl","0" `
              -WorkingDirectory $LLAMA_DIR -WindowStyle Hidden -PassThru
        # Wait for /health (model load can take a few seconds).
        $ready = $false
        for ($i=0; $i -lt 60; $i++) {
            Start-Sleep -Milliseconds 500
            try { if ((Invoke-RestMethod -Uri "http://127.0.0.1:$PORT/health" -TimeoutSec 2).status -eq "ok") { $ready = $true; break } } catch {}
            if ($p.HasExited) { break }
        }
        if ($ready) {
            Write-Host "[OK] local model server ready on :$PORT (OpenAI-compatible /v1/chat/completions)" -ForegroundColor Green
            Write-Host "     -> NAI_QQ_Cluster local_llm_base = http://127.0.0.1:$PORT" -ForegroundColor Cyan
        } else {
            Write-Host "[FAIL] llama-server did not become ready (see its log)." -ForegroundColor Red
        }
    }
}

# --- 2) SOLO image semantic understanding assets -------------------------
Write-Host ""
Write-Host "=== SOLO image understanding ==="
$pyOk = Test-Path -LiteralPath $VENV_PY
$yoloOk = Test-Path -LiteralPath $YOLO_ONNX
if ($pyOk) { Write-Host "[OK] .venv python: $VENV_PY" -ForegroundColor Green } else { Write-Host "[--] .venv python missing (SOLO YOLO disabled)" -ForegroundColor Yellow }
if ($yoloOk) { Write-Host "[OK] YOLO model: $YOLO_ONNX" -ForegroundColor Green } else { Write-Host "[--] yolov8n.onnx missing (YOLO disabled)" -ForegroundColor Yellow }
Write-Host "     SOLO description = GDI+ baseline (always) + YOLO objects (if above present)." -ForegroundColor Cyan

# --- 3) optional VLM (real semantic) --------------------------------------
Write-Host ""
$vlm = Get-ChildItem -LiteralPath $MODELS -Recurse -Include *.gguf,*mmproj* -ErrorAction SilentlyContinue | Where-Object { $_.Name -match 'moondream|llava|qwen.*vl|minicpm|mmproj' }
if ($vlm) {
    Write-Host "[OK] VLM weight found: $($vlm.FullName) -> SOLO can do real semantic understanding" -ForegroundColor Green
    Write-Host "     Launch: $SERVER -m <$($vlm.Name)> --mmproj <mmproj.gguf> --port $PORT" -ForegroundColor Cyan
} else {
    Write-Host "[--] No VLM weight present (network is offline, cannot auto-download)." -ForegroundColor Yellow
    Write-Host "     Place a Moondream2 / Qwen2-VL GGUF + mmproj under $MODELS to enable real semantic understanding." -ForegroundColor Yellow
    Write-Host "     Until then SOLO uses baseline + YOLO (fully local, works now)." -ForegroundColor Cyan
}
Write-Host ""
Write-Host "Done. NAI_QQ_Cluster local_llm_base -> http://127.0.0.1:$PORT" -ForegroundColor Green
