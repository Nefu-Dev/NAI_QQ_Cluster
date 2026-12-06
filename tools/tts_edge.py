"""tts_edge.py — fetch a neural voice clip from Microsoft Edge's free online
TTS endpoint (the same service the Edge browser "read aloud" feature uses).

Why this exists (and why it is a separate script instead of C++ code):
  * The endpoint requires a signed `Sec-MS-GEC` token whose algorithm changes
    every few months (it is currently an obfuscated v2 CS64+SHA256 digest).
    Re-implementing that in C++ means re-implementing a moving target; the
    edge-tts package already tracks it, so we borrow *only* the token + headers
    from it and keep the actual protocol/format control in our own hands.
  * The endpoint only reliably returns audio for an MP3 outputFormat; asking
    for `riff-*` yields zero audio frames (verified twice: turn.start +
    response, then silence). Media Foundation in the C++ side decodes the MP3
    straight to 16 kHz mono PCM, so MP3 is the default here.

Usage (called by tts.cpp, safe to run by hand):
    python tools/tts_edge.py --voice zh-CN-XiaoxiaoNeural \
        --rate 0 --pitch 0 --volume 100 --text-file tmp.txt --out out.mp3

Exit code 0 + "saved:<path> bytes=<n> format=<riff|mp3>" on success,
exit code 1 + "ERR: ..." on failure. Text is passed as a UTF-8 file so no
command-line quoting/encoding mishaps can corrupt Chinese.
"""
import argparse
import asyncio
import html
import json
import os
import sys
import uuid

import aiohttp

from edge_tts.constants import (
    SEC_MS_GEC_VERSION,
    TRUSTED_CLIENT_TOKEN,
    WSS_HEADERS,
    WSS_URL,
)
from edge_tts.drm import DRM

OUTPUT_FORMAT_RIFF = os.environ.get("TTS_EDGE_FORMAT", "audio-24khz-48kbitrate-mono-mp3")
OUTPUT_FORMAT_MP3 = "audio-24khz-48kbitrate-mono-mp3"
DEBUG = os.environ.get("TTS_EDGE_DEBUG", "") == "1"


def connect_id() -> str:
    return uuid.uuid4().hex


def timestamp() -> str:
    # Edge sends "Mon Jan 01 2024 00:00:00 GMT+0800 (China Standard Time)";
    # the service only checks that the header exists, any RFC-ish string works.
    import datetime

    return datetime.datetime.utcnow().strftime("%a %b %d %Y %H:%M:%S GMT+0000 (UTC)")


def build_ssml(voice: str, text: str, rate_pct: int, pitch_pct: int, volume_pct: int,
               lang: str) -> str:
    attrs = ""
    if rate_pct:
        sign = "+" if rate_pct > 0 else ""
        attrs += " rate='%s%d%%'" % (sign, rate_pct)
    if pitch_pct:
        sign = "+" if pitch_pct > 0 else ""
        attrs += " pitch='%s%d%%'" % (sign, pitch_pct)
    if volume_pct and volume_pct != 100:
        attrs += " volume='%+d%%'" % (volume_pct - 100)
    body = html.escape(text, quote=False)
    if attrs:
        body = f"<prosody{attrs}>{body}</prosody>"
    return (
        "<speak version='1.0' xmlns='http://www.w3.org/2001/10/synthesis' "
        f"xml:lang='{lang}'><voice name='{voice}'>{body}</voice></speak>"
    )


async def synth(voice: str, text: str, rate_pct: int, pitch_pct: int, volume_pct: int,
                lang: str) -> tuple[bytes, str]:
    url = (
        f"{WSS_URL}&ConnectionId={connect_id()}"
        f"&Sec-MS-GEC={DRM.generate_sec_ms_gec()}"
        f"&Sec-MS-GEC-Version={SEC_MS_GEC_VERSION}"
    )
    headers = DRM.headers_with_muid(WSS_HEADERS)
    timeout = aiohttp.ClientTimeout(total=25, sock_connect=10, sock_read=20)
    audio = bytearray()
    saw_end = False
    async with aiohttp.ClientSession(timeout=timeout) as session:
        async with session.ws_connect(url, headers=headers, compress=15,
                                      max_msg_size=0) as ws:
            cfg_json = json.dumps({
                "context": {"synthesis": {"audio": {
                    "metadataoptions": {"sentenceBoundaryEnabled": "false",
                                        "wordBoundaryEnabled": "false"},
                    "outputFormat": OUTPUT_FORMAT_RIFF,
                }}},
            }, separators=(",", ":"))
            cfg = (
                f"X-Timestamp:{timestamp()}\r\n"
                "Content-Type:application/json; charset=utf-8\r\n"
                "Path:speech.config\r\n\r\n"
            ) + cfg_json + "\r\n"
            await ws.send_str(cfg)
            rid = connect_id()
            ssml_headers = (
                f"X-RequestId:{rid}\r\n"
                "Content-Type:application/ssml+xml\r\n"
                f"X-Timestamp:{timestamp()}\r\n"
                "Path:ssml\r\n\r\n"
            )
            await ws.send_str(ssml_headers + build_ssml(voice, text, rate_pct,
                                                        pitch_pct, volume_pct, lang))
            async for msg in ws:
                if DEBUG:
                    print(f"  frame type={msg.type} len={len(msg.data) if msg.data else 0}",
                          file=sys.stderr)
                    if msg.type == aiohttp.WSMsgType.TEXT:
                        print("  text=" + msg.data[:3000].replace("\r\n", " | "),
                              file=sys.stderr)
                if msg.type == aiohttp.WSMsgType.BINARY:
                    # [2-byte header length][headers][audio]
                    hlen = int.from_bytes(msg.data[:2], "big")
                    if b"Path:audio" in msg.data[2:2 + hlen]:
                        audio.extend(msg.data[2 + hlen:])
                elif msg.type == aiohttp.WSMsgType.TEXT:
                    if "Path:turn.end" in msg.data:
                        saw_end = True
                        break
                elif msg.type in (aiohttp.WSMsgType.CLOSED, aiohttp.WSMsgType.ERROR):
                    if DEBUG:
                        print(f"  closed code={ws.close_code} err={msg.data}",
                              file=sys.stderr)
                    break
            if DEBUG:
                print(f"  audio_bytes={len(audio)} saw_end={saw_end}", file=sys.stderr)
    if not audio:
        raise RuntimeError("service returned no audio (turn.end=%s)" % saw_end)
    head = bytes(audio[:4])
    if head[:4] == b"RIFF":
        return bytes(audio), "riff"
    return bytes(audio), "mp3"


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--voice", required=True)
    ap.add_argument("--rate", type=int, default=0)
    ap.add_argument("--pitch", type=int, default=0)
    ap.add_argument("--volume", type=int, default=100)
    ap.add_argument("--lang", default="zh-CN")
    ap.add_argument("--text-file", required=True)
    ap.add_argument("--out", required=True)
    args = ap.parse_args()

    with open(args.text_file, "r", encoding="utf-8") as f:
        text = f.read().strip()
    if not text:
        print("ERR: empty text")
        return 1

    try:
        data, fmt = asyncio.run(synth(args.voice, text, args.rate, args.pitch,
                                      args.volume, args.lang))
    except Exception as e:                                    # noqa: BLE001
        msg = f"ERR: {type(e).__name__}: {e}"
        print(msg)
        # The caller (tts.cpp) runs us hidden and cannot read our stdout, so
        # leave the reason in a sidecar file for the bot log.
        try:
            with open(args.out + ".err", "w", encoding="utf-8") as f:
                f.write(msg)
        except OSError:
            pass
        return 1

    with open(args.out, "wb") as f:
        f.write(data)
    try:
        os.remove(args.out + ".err")
    except OSError:
        pass
    size = os.path.getsize(args.out)
    print(f"saved:{args.out} bytes={size} format={fmt}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
