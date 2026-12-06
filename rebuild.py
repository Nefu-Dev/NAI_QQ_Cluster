# ============================================================================
# rebuild.py - direct mingw build script for NAI_QQ_Cluster
# Usage: python rebuild.py [out_exe]   (default: nai_qq_bot.exe)
# Override the toolchain via the GXX / WINDRES environment variables.
# ============================================================================
import subprocess, sys, os, time

ROOT = os.path.dirname(os.path.abspath(__file__))
GXX = os.environ.get("GXX", "g++")
WINDRES = os.environ.get("WINDRES", "windres")

SOURCES = [
    "main.cpp", "core.cpp",
    "utils.cpp", "tokens.cpp", "config.cpp", "format.cpp", "context.cpp",
    "cache.cpp", "rate.cpp", "scheduler.cpp", "token_manager.cpp",
    "holiday.cpp", "lunar.cpp",
    "chat.cpp", "media.cpp", "solo.cpp", "headless.cpp", "desktop.cpp",
    "vscreen.cpp",
    "qq.cpp", "llm.cpp", "tts.cpp", "vision.cpp", "http.cpp", "ws.cpp",
    "web.cpp", "browser.cpp", "gui.cpp",
]
LIBS = ["-lwinhttp", "-lgdiplus", "-lgdi32", "-luser32", "-lole32",
        "-loleaut32", "-lcomctl32", "-lshell32", "-lwinmm", "-lsapi", "-luuid",
        # Media Foundation: decodes the MP3 that the online neural-voice
        # endpoint returns and resamples it to 16 kHz mono PCM.
        "-lmfplat", "-lmfreadwrite", "-lmfuuid"]

OUT = sys.argv[1] if len(sys.argv) > 1 else "nai_qq_bot.exe"

def run(cmd, cwd):
    print(">> " + " ".join(cmd)[:400])
    t0 = time.time()
    p = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True,
                       encoding="utf-8", errors="replace")
    dt = time.time() - t0
    if p.stdout.strip():
        print(p.stdout[-6000:])
    if p.stderr.strip():
        print("STDERR:", p.stderr[-6000:])
    print(f"rc={p.returncode} in {dt:.1f}s")
    return p.returncode

def main():
    os.chdir(ROOT)
    # 1) compile windows resources
    rc_res = os.path.join(ROOT, "obj_check", "main_windows.res.o")
    if run([WINDRES, "main_windows.rc", "-O", "coff", "-o", rc_res], ROOT) != 0:
        print("windres failed")
        return 1
    # 2) compile all sources to obj_check/*.o (incremental by mtime)
    objs = []
    for s in SOURCES:
        src = os.path.join(ROOT, s)
        obj = os.path.join(ROOT, "obj_check", s.replace("/", "_").replace(".cpp", ".o"))
        needs = (not os.path.exists(obj)) or os.path.getmtime(src) > os.path.getmtime(obj)
        if not needs:
            objs.append(obj)
            continue
        cmd = [GXX, "-std=c++17", "-O2", "-fstack-protector-all",
               "-DWIN32_LEAN_AND_MEAN", "-DNOMINMAX",
               "-DNAI_BUILD_GUI=1", "-DNAI_ENABLE_NETWORK=1",
               "-c", s, "-o", obj]
        if run(cmd, ROOT) != 0:
            print("compile failed:", s)
            return 1
        objs.append(obj)
    objs.append(rc_res)
    # 3) link
    out_path = os.path.join(ROOT, OUT)
    cmd = [GXX, "-std=c++17", "-O2", "-fstack-protector-all", "-o", out_path] + objs + LIBS + \
          ["-static-libgcc", "-static-libstdc++"]
    if run(cmd, ROOT) != 0:
        print("link failed")
        return 1
    print("BUILD OK ->", out_path, os.path.getsize(out_path), "bytes")
    return 0

if __name__ == "__main__":
    sys.exit(main())
