// ============================================================================
// tts.cpp — TTSBackend / TTSManager
// ============================================================================
#include "tts.h"
#include "http.h"
#include "utils.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <cmath>
#include <memory>
#include <mutex>
#include <random>

namespace fs = std::filesystem;

namespace nai {

static const char* kTag = "tts";

// ---------------------------------------------------------------------------
// WAV writing (16-bit PCM mono, 22050 Hz) — lightweight, ESP32-friendly.
// ---------------------------------------------------------------------------
static bool write_wav(const std::string& path, const std::vector<int16_t>& samples,
                      uint32_t sample_rate, std::string* err) {
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) { if (err) *err = "cannot open wav: " + path; return false; }
    uint32_t data_bytes = static_cast<uint32_t>(samples.size()) * 2;
    uint32_t fmt_bytes = 16;
    uint16_t audio_fmt = 1;          // PCM
    uint16_t channels = 1;
    uint16_t bits = 16;

    auto wr = [&](const void* p, size_t n) { ofs.write(reinterpret_cast<const char*>(p), static_cast<std::streamsize>(n)); };
    char id[4];
    id[0]='R';id[1]='I';id[2]='F';id[3]='F'; wr(id,4);
    uint32_t riff = 36 + data_bytes; wr(&riff,4);
    id[0]='W';id[1]='A';id[2]='V';id[3]='E'; wr(id,4);
    id[0]='f';id[1]='m';id[2]='t';id[3]=' '; wr(id,4);
    wr(&fmt_bytes,4); wr(&audio_fmt,2); wr(&channels,2); wr(&sample_rate,4);
    uint32_t byte_rate = sample_rate*channels*(bits/8); wr(&byte_rate,4);
    uint16_t block_align = static_cast<uint16_t>(channels*(bits/8)); wr(&block_align,2);
    wr(&bits,2);
    id[0]='d';id[1]='a';id[2]='t';id[3]='a'; wr(id,4);
    wr(&data_bytes,4);
    ofs.write(reinterpret_cast<const char*>(samples.data()), static_cast<std::streamsize>(samples.size()*2));
    return static_cast<bool>(ofs);
}

// ---------------------------------------------------------------------------
// OfflineTTS
// ---------------------------------------------------------------------------
#if defined(_WIN32)
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <sapi.h>
#include <oleauto.h>
#include <atomic>

// Real speech via Windows SAPI (SAPI5): the same engine the OS ships with, so
// Chinese is spoken by "Microsoft Huihui Desktop" when installed. The previous
// implementation only wrote a placeholder sine tone, which is why voices "came
// through" but said nothing.
static bool sapi_speak_to_wav(const std::string& text, const std::string& out_path,
                              double speed, double volume, std::string* err) {
    if (text.empty()) { if (err) *err = "empty text"; return false; }
    static bool com_ready = false;
    if (!com_ready) {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        com_ready = true;
    }

    ISpVoice* voice = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_SpVoice, nullptr, CLSCTX_ALL,
                                  IID_ISpVoice, reinterpret_cast<void**>(&voice));
    if (FAILED(hr) || !voice) {
        if (err) *err = "SpVoice unavailable (hr=" + std::to_string(hr) + ")";
        return false;
    }

    // Prefer a Chinese voice; fall back to the system default token.
    ISpObjectTokenCategory* cat = nullptr;
    IEnumSpObjectTokens* toks = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_SpObjectTokenCategory, nullptr, CLSCTX_ALL,
                                   IID_ISpObjectTokenCategory,
                                   reinterpret_cast<void**>(&cat))) && cat) {
        cat->SetId(SPCAT_VOICES, FALSE);
        if (SUCCEEDED(cat->EnumTokens(L"Language=804", nullptr, &toks)) && toks) {
            ISpObjectToken* tok = nullptr;
            if (toks->Next(1, &tok, nullptr) == S_OK && tok) {
                voice->SetVoice(tok);
                tok->Release();
            }
            toks->Release();
        }
        cat->Release();
    }

    // Rate / volume: SAPI rate is -10..10, volume 0..100.
    voice->SetRate(static_cast<long>(std::clamp((speed - 1.0) * 5.0, -8.0, 8.0)));
    voice->SetVolume(static_cast<unsigned short>(std::clamp(volume, 0.0, 100.0)));

    ISpStream* stream = nullptr;
    hr = CoCreateInstance(CLSID_SpStream, nullptr, CLSCTX_ALL, IID_ISpStream,
                          reinterpret_cast<void**>(&stream));
    if (FAILED(hr) || !stream) {
        voice->Release();
        if (err) *err = "SpStream unavailable (hr=" + std::to_string(hr) + ")";
        return false;
    }
    std::wstring wpath(out_path.begin(), out_path.end());
    // mingw's sapi header only DECLARES SPDFID_WaveFormatEx (no definition in
    // libsapi), so supply the documented GUID locally.
    static const GUID kSpdfidWaveFormatEx = {
        0xC31ADBAE, 0x527F, 0x4FF5,
        {0xA2, 0x30, 0xF6, 0x2B, 0xB6, 0x1F, 0xF7, 0x0C}};
    // This SAPI header expects a format id + WAVEFORMATEX (not SPSTREAMFORMAT).
    WAVEFORMATEX wfx{};
    wfx.wFormatTag = WAVE_FORMAT_PCM;
    wfx.nChannels = 1;
    wfx.nSamplesPerSec = 22050;
    wfx.wBitsPerSample = 16;
    wfx.nBlockAlign = static_cast<WORD>(wfx.nChannels * wfx.wBitsPerSample / 8);
    wfx.nAvgBytesPerSec = wfx.nSamplesPerSec * wfx.nBlockAlign;
    hr = stream->BindToFile(wpath.c_str(), SPFM_CREATE_ALWAYS, &kSpdfidWaveFormatEx,
                            &wfx, 0);
    if (FAILED(hr)) {
        stream->Release(); voice->Release();
        if (err) *err = "BindToFile failed (hr=" + std::to_string(hr) + ")";
        return false;
    }
    voice->SetOutput(stream, FALSE);

    std::wstring wtext(text.begin(), text.end());
    hr = voice->Speak(wtext.c_str(), SPF_DEFAULT, nullptr);
    bool ok = SUCCEEDED(hr);
    // Order matters: finish speaking, detach the output (which flushes the
    // buffered audio), and only then close the stream file.
    voice->WaitUntilDone(30000);
    voice->SetOutput(nullptr, TRUE);
    stream->Close();

    stream->Release();
    voice->Release();
    if (!ok) {
        if (err) *err = "Speak failed (hr=" + std::to_string(hr) + ")";
        return false;
    }
    return true;
}

static uint64_t file_bytes(const std::string& p) {
    std::error_code ec;
    auto sz = std::filesystem::file_size(p, ec);
    return ec ? 0 : static_cast<uint64_t>(sz);
}

// Spawn a hidden child and wait for it. Used for the System.Speech fallback:
// on this class of machine the raw ISpStream redirect can produce a header-only
// wav, while System.Speech (same installed voices) renders correctly.
static bool run_hidden_wait_rc(const std::wstring& cmdline, unsigned wait_ms,
                               DWORD* exit_code) {
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    std::wstring cmd = cmdline;
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        return false;
    }
    DWORD w = WaitForSingleObject(pi.hProcess, wait_ms);
    DWORD rc = 1;
    if (w == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &rc);
    else TerminateProcess(pi.hProcess, 1);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (exit_code) *exit_code = rc;
    return w == WAIT_OBJECT_0;
}

static bool run_hidden_wait(const std::wstring& cmdline, unsigned wait_ms) {
    DWORD rc = 0;
    return run_hidden_wait_rc(cmdline, wait_ms, &rc);
}

// XML-escape text for SSML. The caption/text travels through a here-string fed
// to PowerShell, and an unescaped & or < makes SpeakSsml throw.
static std::string xml_escape(const std::string& s) {
    std::string o;
    o.reserve(s.size() + 16);
    for (char c : s) {
        switch (c) {
            case '&': o += "&amp;"; break;
            case '<': o += "&lt;"; break;
            case '>': o += "&gt;"; break;
            case '"': o += "&quot;"; break;
            case '\'': o += "&apos;"; break;
            default: o += c;
        }
    }
    return o;
}

static bool ps_speak_to_wav(const std::string& text, const std::string& out_path,
                            double speed, const std::string& voice_name,
                            int pitch_percent, int volume) {
    std::string txt_path = out_path + ".txt";
    std::ofstream ofs(txt_path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return false;
    ofs.write("\xEF\xBB\xBF", 3);            // BOM: Get-Content -Encoding UTF8 needs it
    ofs.write(text.data(), static_cast<std::streamsize>(text.size()));
    ofs.close();

    // Rate is expressed as an SSML percentage so the AI can ask for "a little
    // faster" without the coarse -10..10 SAPI integer step.
    int rate_pct = static_cast<int>(std::clamp((speed - 1.0) * 100.0, -40.0, 60.0));
    int pitch_pct = std::clamp(pitch_percent, -50, 50);
    int vol = std::clamp(volume, 0, 100);
    std::string voice_sel = voice_name.empty() ? std::string("Microsoft Huihui Desktop")
                                               : voice_name;
    // Only widen the prosody tag when something actually differs from neutral.
    // Two traps found the hard way:
    //   * an attribute-less <prosody> is ILLEGAL SSML ("prosody needs one of
    //     pitch/contour/range/rate/duration/volume") → SpeakSsml throws and
    //     every neutral clip silently degraded to plain (unstyled) Speak;
    //   * rate="+0%" is accepted by the parser but synthesized ~3x SLOWER,
    //     so a "neutral" clip must have NO rate attribute at all.
    // Therefore: no attributes → no prosody element.
    std::string attrs;
    if (rate_pct != 0) attrs += " rate=\"" + std::string(rate_pct > 0 ? "+" : "") +
                                std::to_string(rate_pct) + "%\"";
    if (pitch_pct != 0) attrs += " pitch=\"" + std::string(pitch_pct > 0 ? "+" : "") +
                                 std::to_string(pitch_pct) + "%\"";
    if (vol != 100) attrs += " volume=\"" + std::to_string(vol) + "\"";
    std::string body = xml_escape(text);
    if (!attrs.empty()) body = "<prosody" + attrs + ">" + body + "</prosody>";
    std::string ssml = std::string("<speak version=\"1.0\" xmlns=\"http://www.w3.org/2001/10/synthesis\" xml:lang=\"zh-CN\">") +
                       body + "</speak>";
    // The SSML body travels in the .txt sibling file (UTF-8) so no shell
    // quoting/encoding surprise can ever reach the synthesizer. The BOM is
    // mandatory: PowerShell 5.1's Get-Content -Raw decodes BOM-less files as
    // ANSI, which would turn every Chinese character into mojibake.
    std::string ssml_path = out_path + ".ssml";
    {
        std::ofstream sfs(ssml_path, std::ios::binary | std::ios::trunc);
        if (!sfs.is_open()) return false;
        sfs.write("\xEF\xBB\xBF", 3);
        sfs.write(ssml.data(), static_cast<std::streamsize>(ssml.size()));
    }
    std::string ssml_ps_path = ssml_path;
    for (auto& c : ssml_ps_path) if (c == '/') c = '\\';

    // Force 16 kHz / 16-bit / mono. System.Speech's default wave format is
    // 22.05 kHz, and the SILK encoder downstream is told "this is 16 kHz" —
    // feeding it 22.05 kHz samples makes the platform play the clip at the
    // wrong timebase, which is heard as slurred nonsense instead of speech.
    std::string ps =
        std::string("\"Add-Type -AssemblyName System.Speech; ") +
        "$s=New-Object System.Speech.Synthesis.SpeechSynthesizer; " +
        // A voice that cannot take this text (e.g. an English pack asked to read
        // Chinese) must not kill the whole script — that used to throw, fail the
        // System.Speech path and silently fall back to the 22.05 kHz SAPI route
        // with no prosody at all. Fall back to the Chinese pack instead.
        "try{$s.SelectVoice('" + voice_sel + "')}catch{"
        "try{$s.SelectVoice('Microsoft Huihui Desktop')}catch{}}; " +
        "$ssml=Get-Content -Raw -LiteralPath '" + ssml_ps_path + "'; " +
        "$f=New-Object System.Speech.AudioFormat.SpeechAudioFormatInfo("
        "16000,[System.Speech.AudioFormat.AudioBitsPerSample]::Sixteen,"
        "[System.Speech.AudioFormat.AudioChannel]::Mono); " +
        "$s.SetOutputToWaveFile('" + out_path + "',$f); " +
        "$t=Get-Content -Raw -LiteralPath '" + txt_path + "'; " +
        "try{$s.SpeakSsml($ssml)}catch{$s.Speak($t)}; $s.Dispose()\"";
    std::string full = "\"C:\\Windows\\System32\\WindowsPowerShell\\v1.0\\powershell.exe\" "
                       "-NoProfile -NonInteractive -ExecutionPolicy Bypass -Command " + ps;

    std::wstring wcmd(full.begin(), full.end());
    return run_hidden_wait(wcmd, 25000) && file_bytes(out_path) > 4000;
}

// ---------------------------------------------------------------------------
// Online neural voices — Microsoft Edge "read aloud" endpoint
// ---------------------------------------------------------------------------
// This machine only installs two System.Speech packs (Huihui zh-CN, Zira en-US),
// so local "male"/"loli" can only be pitch-shaped versions of one woman's voice.
// The online endpoint exposes entire speaker *models*; these eight are the
// zh-CN ones and each is a genuinely different person. They are fetched by a
// small Python helper (it owns the rotating Sec-MS-GEC signature), decoded by
// Media Foundation into 16 kHz mono PCM, then packed into SILK like any local
// clip.
struct EdgeVoiceInfo { const char* key; const char* short_name; const char* desc; };
static const EdgeVoiceInfo kEdgeVoices[] = {
    {"xiaoxiao", "zh-CN-XiaoxiaoNeural",           "温柔女声（默认）"},
    {"xiaoyi",   "zh-CN-XiaoyiNeural",             "活泼少女"},
    {"yunxi",    "zh-CN-YunxiNeural",               "阳光少年"},
    {"yunyang",  "zh-CN-YunyangNeural",            "播音男声（正播）"},
    {"yunjian",  "zh-CN-YunjianNeural",            "激情男声"},
    {"yunxia",   "zh-CN-YunxiaNeural",             "可爱男孩"},
    {"xiaobei",  "zh-CN-liaoning-XiaobeiNeural",   "东北口音女声"},
    {"xiaoni",   "zh-CN-shaanxi-XiaoniNeural",     "陕西口音女声"},
    {"female",   "zh-CN-XiaoxiaoNeural",           "温柔女声（默认）"},
    {"male",     "zh-CN-YunxiNeural",              "阳光少年"},
    {"young",    "zh-CN-YunxiaNeural",             "可爱男孩"},
    {"loli",     "zh-CN-XiaoyiNeural",             "活泼少女"},
    {"deep",     "zh-CN-YunjianNeural",            "激情男声"},
};

static std::string exe_dir() {
    wchar_t buf[MAX_PATH * 2];
    GetModuleFileNameW(nullptr, buf, MAX_PATH * 2);
    std::wstring w(buf);
    size_t p = w.find_last_of(L"\\/");
    std::string a(w.begin(), w.end());
    return p == std::wstring::npos ? std::string(".") : a.substr(0, p);
}

// The helper needs a Python that can `import edge_tts`. `python` is NOT on PATH
// on this machine (the shells only work because the desktop injects one), so
// CreateProcess("python ...") silently produced nothing. Resolve a real
// interpreter once, verify it can import edge_tts, and cache the winner.
static std::vector<std::string> python_candidates() {
    std::vector<std::string> v;
    auto quoted = [](const std::string& p) { return std::string("\"") + p + "\""; };
    if (const char* e = std::getenv("NAI_TTS_PYTHON"); e && *e) v.push_back(quoted(e));
    if (const char* la = std::getenv("LOCALAPPDATA"); la && *la) {
        std::string base = std::string(la) + "\\Programs\\Python";
        std::error_code ec;
        std::vector<std::string> found;
        for (auto& it : std::filesystem::directory_iterator(base, ec)) {
            std::string exe = (it.path() / "python.exe").string();
            if (std::filesystem::exists(exe)) found.push_back(exe);
        }
        std::sort(found.begin(), found.end(), std::greater<std::string>());
        for (auto& f : found) v.push_back(quoted(f));
        v.push_back(quoted(std::string(la) + "\\Programs\\Python\\Python311\\python.exe"));
    }
    v.push_back("\"C:\\WINDOWS\\py.exe\" -3");
    v.push_back("python");
    return v;
}

static std::string edge_python() {
    static std::string cached;
    static std::once_flag once;
    std::call_once(once, []() {
        for (auto& cand : python_candidates()) {
            std::string probe = cand + " -c \"import edge_tts\"";
            std::wstring wp(probe.begin(), probe.end());
            DWORD rc = 1;
            if (run_hidden_wait_rc(wp, 20000, &rc) && rc == 0) {
                cached = cand;
                Logger::info(kTag, "edge tts interpreter: " + cand);
                return;
            }
        }
        Logger::warn(kTag, "edge tts unavailable: no python with edge_tts installed");
    });
    return cached;
}

static bool is_edge_key(const std::string& raw, std::string& short_name) {
    std::string k;
    k.reserve(raw.size());
    for (char c : raw) k += static_cast<char>(::tolower(static_cast<unsigned char>(c)));
    // The AI may also hand us the raw voice id straight from the voice list.
    if (raw.size() > 6 && raw.find("Neural") != std::string::npos) { short_name = raw; return true; }
    for (const auto& v : kEdgeVoices) {
        if (k == v.key) { short_name = v.short_name; return true; }
    }
    return false;
}

// Online voice used when no style override is active (follows the config
// colour so an existing config keeps meaning something).
static const char* default_edge_voice_for(const std::string& colour) {
    if (colour == "male") return "zh-CN-YunxiNeural";
    if (colour == "young") return "zh-CN-YunxiaNeural";
    if (colour == "loli") return "zh-CN-XiaoyiNeural";
    if (colour == "huihui" || colour == "local") return "";   // force local pack
    return "zh-CN-XiaoxiaoNeural";
}

// Decode MP3 -> 16 kHz mono 16-bit WAV through Media Foundation. The online
// endpoint emits MP3 only (a riff-* outputFormat yields zero audio frames —
// verified), and MF ships with Windows, so no extra binary is needed.
static bool mf_mp3_to_wav16k(const std::string& mp3_path, const std::string& out_wav,
                             std::string* err) {
    static std::once_flag mf_once;
    std::call_once(mf_once, []() {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        MFStartup(MF_VERSION, MFSTARTUP_LITE);
    });
    std::wstring wpath(mp3_path.begin(), mp3_path.end());
    IMFSourceReader* reader = nullptr;
    HRESULT hr = MFCreateSourceReaderFromURL(wpath.c_str(), nullptr, &reader);
    if (FAILED(hr) || !reader) { if (err) *err = "MF source reader failed"; return false; }
    reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
    reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), TRUE);
    IMFMediaType* mt = nullptr;
    if (FAILED(MFCreateMediaType(&mt)) || !mt) {
        reader->Release();
        if (err) *err = "MFCreateMediaType failed";
        return false;
    }
    mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    mt->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
    mt->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    mt->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 16000);
    mt->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 1);
    hr = reader->SetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM),
                                     nullptr, mt);
    mt->Release();
    if (FAILED(hr)) {
        reader->Release();
        if (err) *err = "MF refuses mp3->pcm (hr=" + std::to_string(static_cast<long long>(hr)) + ")";
        return false;
    }
    std::vector<int16_t> pcm;
    for (;;) {
        DWORD flags = 0;
        LONGLONG ts = 0;
        IMFSample* sample = nullptr;
        hr = reader->ReadSample(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), 0,
                                nullptr, &flags, &ts, &sample);
        if (FAILED(hr)) { if (err) *err = "MF ReadSample failed"; break; }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) { if (sample) sample->Release(); break; }
        if (sample) {
            IMFMediaBuffer* buf = nullptr;
            if (SUCCEEDED(sample->ConvertToContiguousBuffer(&buf)) && buf) {
                BYTE* data = nullptr; DWORD len = 0;
                if (SUCCEEDED(buf->Lock(&data, nullptr, &len)) && len) {
                    size_t n = pcm.size() + len / 2;
                    pcm.resize(n);
                    std::memcpy(&pcm[pcm.size() - len / 2], data, len);
                    buf->Unlock();
                }
                buf->Release();
            }
            sample->Release();
        }
    }
    reader->Release();
    if (pcm.size() < 8000) {   // < 0.5 s means the decode fell over
        if (err) *err = "mp3 decoded to " + std::to_string(pcm.size()) + " bytes";
        return false;
    }
    return write_wav(out_wav, pcm, 16000, err);
}

// Fetch one clip with the given online voice. Keeps the text in a UTF-8 file
// (never on the command line) so Chinese can't be mangled by quoting.
static bool edge_speak_to_wav(const std::string& text, const std::string& short_name,
                              double speed, int pitch_percent, int volume,
                              const std::string& out_wav, std::string* err) {
    if (text.empty()) { if (err) *err = "empty text"; return false; }
    std::string txt_path = out_wav + ".etxt";
    {
        std::ofstream ofs(txt_path, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) { if (err) *err = "cannot write edge text"; return false; }
        ofs.write(text.data(), static_cast<std::streamsize>(text.size()));  // UTF-8, no BOM
    }
    std::string mp3_path = out_wav + ".mp3";
    std::remove(mp3_path.c_str());
    int rate_pct = static_cast<int>(std::clamp((speed - 1.0) * 100.0, -40.0, 60.0));
    int pitch = std::clamp(pitch_percent, -50, 50);
    int vol = std::clamp(volume, 0, 100);
    auto q = [](const std::string& s) { return std::string("\"") + s + "\""; };
    std::string py = edge_python();
    if (py.empty()) { if (err) *err = "no python with edge_tts (set NAI_TTS_PYTHON)"; return false; }
    std::string script = exe_dir() + "\\tools\\tts_edge.py";
    if (!std::filesystem::exists(script)) {
        // Probes live in logs\ and tests\, so look one level up as well.
        std::string up = exe_dir() + "\\..\\tools\\tts_edge.py";
        if (std::filesystem::exists(up)) script = up;
        else if (std::filesystem::exists("tools\\tts_edge.py")) script = "tools\\tts_edge.py";
    }
    std::string cmd = py + " " + q(script) +
                      " --voice " + short_name +
                      " --rate " + std::to_string(rate_pct) +
                      " --pitch " + std::to_string(pitch) +
                      " --volume " + std::to_string(vol) +
                      " --text-file " + q(txt_path) +
                      " --out " + q(mp3_path);
    std::wstring wcmd(cmd.begin(), cmd.end());
    std::remove((mp3_path + ".err").c_str());     // stale reason from a past run
    auto t0 = std::chrono::steady_clock::now();
    bool ran = run_hidden_wait(wcmd, 30000);
    long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::steady_clock::now() - t0).count();
    if (!ran || file_bytes(mp3_path) < 800) {
        std::string why = "edge helper failed (ran=" + std::string(ran ? "1" : "0") +
                          " mp3=" + std::to_string(file_bytes(mp3_path)) + "B " +
                          std::to_string(ms) + "ms)";
        // The helper runs hidden, so it leaves its reason in a sidecar file.
        std::ifstream ef(mp3_path + ".err", std::ios::binary);
        if (ef.is_open()) {
            std::string body((std::istreambuf_iterator<char>(ef)), std::istreambuf_iterator<char>());
            if (body.size() > 240) body.resize(240);
            if (!body.empty()) why += " " + body;
            ef.close();
            std::remove((mp3_path + ".err").c_str());
        }
        if (err) *err = why;
        return false;
    }
    std::string derr;
    if (!mf_mp3_to_wav16k(mp3_path, out_wav, &derr)) {
        if (err) *err = "edge mp3 decode failed: " + derr;
        return false;
    }
    std::remove(txt_path.c_str());
    std::remove(mp3_path.c_str());
    Logger::info(kTag, "edge tts ok (voice=" + short_name + ", " + std::to_string(ms) +
                      "ms -> " + std::to_string(file_bytes(out_wav)) + "B wav)");
    return true;
}
#else
// Non-Windows stub: the online neural path is Windows-only (it needs Media
// Foundation to decode the mp3 the endpoint returns).
static bool is_edge_key(const std::string&, std::string&) { return false; }
static const char* default_edge_voice_for(const std::string&) { return ""; }
#endif

bool OfflineTTS::synthesize(const SynthRequest& req, std::string* err) {
#if defined(_WIN32)
    // An English voice pack cannot pronounce Chinese at all (SAPI then throws
    // "language not supported" and the clip ends up empty). Detect that up front
    // instead of letting the whole System.Speech path fail silently.
    std::string vn = req.voice_name;
    // Online neural voice requested ("edge:zh-CN-YunxiNeural"). Try it first;
    // network/DNS failures must degrade to the local pack, never to silence.
    if (vn.rfind("edge:", 0) == 0) {
        std::string short_name = vn.substr(5);
        std::string eerr;
        if (edge_speak_to_wav(req.text, short_name, req.speed, req.pitch_percent,
                              req.volume, req.out_path, &eerr)) return true;
        Logger::warn(kTag, "edge voice unavailable (" + eerr + "); local pack fallback");
        vn.clear();     // local default below
    }
    if (!vn.empty() && vn.find("Zira") != std::string::npos) {
        bool cjk = false;
        for (size_t i = 0; i < req.text.size(); ++i) {
            unsigned char c = static_cast<unsigned char>(req.text[i]);
            if (c >= 0xE4 && c <= 0xE9) { cjk = true; break; }   // U+4E00..U+9FFF
        }
        if (cjk) {
            Logger::info(kTag, "english voice requested for Chinese text; switching to Huihui");
            vn = "Microsoft Huihui Desktop";
        }
    }
    // Real speech first; the tone below is only a last-resort fallback so the
    // feature never hard-fails (e.g. no SAPI voice installed).
    // System.Speech first: its WAV output is what the platform actually renders
    // as intelligible speech. The raw SAPI (ISpVoice) path produced files the
    // platform played back as garbled, so it is now only the second choice.
    if (ps_speak_to_wav(req.text, req.out_path, req.speed, vn,
                        req.pitch_percent, req.volume)) {
        Logger::info(kTag, "windows tts ok (system.speech): " +
                          std::to_string(req.text.size()) + " chars" +
                          (vn.empty() ? std::string() : " voice=" + vn) +
                          (req.pitch_percent ? " pitch=" + std::to_string(req.pitch_percent) + "%"
                                             : "") +
                          " -> " + req.out_path);
        return true;
    }
    if (sapi_speak_to_wav(req.text, req.out_path, req.speed, req.volume, err) &&
        file_bytes(req.out_path) > 4000) {
        Logger::info(kTag, "sapi tts ok: " + std::to_string(req.text.size()) + " chars -> " +
                          req.out_path);
        return true;
    }
    Logger::warn(kTag, std::string("sapi tts failed, falling back to tone: ") +
                      (err ? *err : "?"));
#endif
    uint32_t rate = 22050;
    // Voice pitch bias per voice type.
    double pitch = 0.0;
    if (req.voice == "female") pitch = +0.06;
    else if (req.voice == "male") pitch = -0.06;
    else if (req.voice == "loli") pitch = +0.12;
    else if (req.voice == "young") pitch = +0.02;

    double speed = std::clamp(req.speed, 0.5, 2.0);
    double amp = std::clamp(req.volume, 0, 100) / 100.0;

    // Produce a short, valid low-resource tone so the file is playable. Real
    // engines replace this with phonetic synthesis of req.text.
    size_t n = static_cast<size_t>(rate * std::clamp(0.6 / speed, 0.1, 2.0));
    std::vector<int16_t> samples(n);
    std::mt19937 rng{0};
    std::uniform_real_distribution<double> u(-1.0, 1.0);
    for (size_t i = 0; i < n; ++i) {
        double t = static_cast<double>(i) / rate;
        double carrier = std::sin(2.0 * 3.14159265 * (220.0 * (1.0 + pitch)) * t);
        double env = std::exp(-t * 3.0);
        double noise = u(rng) * 0.05;
        double s = (carrier * env + noise) * amp * 12000.0;
        samples[i] = static_cast<int16_t>(std::clamp(s, -32000.0, 32000.0));
    }
    return write_wav(req.out_path, samples, rate, err);
}

// ---------------------------------------------------------------------------
// OnlineTTS
// ---------------------------------------------------------------------------
bool OnlineTTS::synthesize(const SynthRequest& req, std::string* err) {
    // Stub: post text to the configured online TTS endpoint and save bytes.
    // Configure endpoint_ via the GUI; uncomment when an endpoint is set.
    if (endpoint_.empty()) {
        if (err) *err = "online TTS endpoint not configured";
        return false;
    }
    HttpOptions opt;
    opt.timeout_ms = 15000;
    HttpResponse resp;
    std::string body = req.text;
    if (!HttpClient::post_bytes(endpoint_, "text/plain", body, opt, resp, err)) return false;
    if (!resp.ok()) { if (err) *err = "online TTS http " + std::to_string(resp.status); return false; }
    std::ofstream ofs(req.out_path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) { if (err) *err = "cannot write online audio"; return false; }
    ofs.write(resp.body.data(), static_cast<std::streamsize>(resp.body.size()));
    return static_cast<bool>(ofs);
}

// ---------------------------------------------------------------------------
// TTSManager
// ---------------------------------------------------------------------------
TTSManager::TTSManager() = default;
TTSManager::~TTSManager() {
    running_.store(false);
    if (worker_.joinable()) worker_.join();
}

void TTSManager::set_config(const TTSConfig& cfg) {
    std::lock_guard<std::mutex> lock(m_);
    cfg_ = cfg;
    if (cfg.enabled && !running_.load()) {
        running_.store(true);
        worker_ = std::thread(&TTSManager::worker_loop, this);
    } else if (!cfg.enabled) {
        running_.store(false);
        if (worker_.joinable()) worker_.join();
    }
}

// Only normal chat content is voiced. System-config statements, daily-reset
// notices and parameter-setting texts are filtered out.
bool TTSManager::should_voice(const std::string& text) {
    if (text.empty()) return false;
    // Filter markers that denote non-chat content.
    const std::string blocked[] = {
        "【P:】", "【S:】", "PHR:", "[phrase:", "【定时】",
        "系统配置", "参数设置", "每日重置", "重置完成", "降级",
        "（本地小模型）"
    };
    for (auto& b : blocked) {
        if (text.find(b) != std::string::npos) return false;
    }
    return true;
}

void TTSManager::synthesize_async(const std::string& text,
                                  const std::string& target, bool is_private) {
    std::lock_guard<std::mutex> lock(m_);
    if (!cfg_.enabled) return;
    if (!should_voice(text)) return;
    // Cap queue to avoid memory buildup (low-resource guarantee).
    if (queue_.size() >= 8) queue_.pop_front();
    SynthRequest req;
    req.text = text;
    req.voice = cfg_.voice;
    req.speed = cfg_.speed;
    req.volume = cfg_.volume;
    // AI-chosen voice colour wins over the config default; a "once" style is
    // consumed by this clip and then reverts to the configured voice.
    if (style_.active) {
        req.speed = style_.rate;
        req.volume = style_.volume;
        req.pitch_percent = style_.pitch;
        req.voice_name = style_.edge_voice.empty() ? style_.voice_name
                                                   : ("edge:" + style_.edge_voice);
        if (style_.once) style_.active = false;
    } else if (cfg_.engine == "edge") {
        // No override: follow the configured colour on the online voices, which
        // is what makes the bot sound like a person instead of a 2005 robot.
        const char* d = default_edge_voice_for(cfg_.voice);
        if (d && *d) req.voice_name = std::string("edge:") + d;
    }
    req.target = target;
    req.is_private = is_private;
    // Unique temp path.
    uint64_t h = StringUtils::fnv1a(text);
    req.out_path = temp_dir_ + "/tts_" + std::to_string(h) + "_" +
                   std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".wav";
    queue_.push_back(std::move(req));
}

// Map the AI-facing voice colour to an installed System.Speech voice + pitch
// bias. Only two voice packs exist on this machine (Huihui zh-CN, Zira en-US),
// so "male"/"loli" are the same pack with a pitch shift — the honest limit.
// Online neural voices are handled before this (see is_edge_key).
static void resolve_style_kind(const std::string& kind, std::string& voice_name,
                               int& pitch_bias) {
    std::string k;
    k.reserve(kind.size());
    for (char c : kind) k += static_cast<char>(::tolower(static_cast<unsigned char>(c)));
    if (k == "zira" || k == "english" || k == "en") {
        voice_name = "Microsoft Zira Desktop";
        pitch_bias = 0;
    } else if (k == "male" || k == "deep" || k == "低沉" || k == "成熟") {
        voice_name = "Microsoft Huihui Desktop";
        pitch_bias = -20;
    } else if (k == "loli" || k == "young" || k == "元气" || k == "少女") {
        voice_name = "Microsoft Huihui Desktop";
        pitch_bias = +28;
    } else {
        voice_name = "Microsoft Huihui Desktop";
        pitch_bias = 0;
    }
}

void TTSManager::set_style(const std::string& kind, double rate, int pitch_percent,
                           int volume, bool once) {
    // An online neural voice is a whole different speaker, so it needs no pitch
    // bias — the timbre already differs. Local packs keep the pitch shaping.
    std::lock_guard<std::mutex> lock(m_);
    std::string k;
    for (char c : kind) k += static_cast<char>(::tolower(static_cast<unsigned char>(c)));
    std::string edge_voice;
    bool is_edge = is_edge_key(kind, edge_voice) && cfg_.engine != "local";
    // Calling tts_style with only rate/pitch/volume (no voice) — or with a name
    // we don't recognise — must NOT silently drop the bot back to the thin local
    // pack. Only these two keys really mean "use the local voice".
    if (!is_edge && cfg_.engine == "edge" && k != "huihui" && k != "local" &&
        k != "zira" && k != "english" && k != "en") {
        const char* d = default_edge_voice_for(cfg_.voice);
        if (d && *d) { edge_voice = d; is_edge = true; }
    }
    std::string voice_name;
    int bias = 0;
    if (!is_edge) resolve_style_kind(kind, voice_name, bias);
    int pitch = (pitch_percent != 0) ? pitch_percent : bias;
    style_.active = true;
    style_.once = once;
    style_.kind = kind.empty() ? "default" : kind;
    style_.edge_voice = is_edge ? edge_voice : std::string();
    style_.voice_name = is_edge ? edge_voice : voice_name;
    style_.rate = std::clamp(rate, 0.6, 1.6);
    style_.pitch = std::clamp(pitch, -50, 50);
    style_.volume = std::clamp(volume, 0, 100);
}

std::string TTSManager::style_state() const {
    std::lock_guard<std::mutex> lock(m_);
    if (!style_.active) {
        return "voice=config default (kind=" + cfg_.voice + ", speed=" +
               std::to_string(cfg_.speed).substr(0, 4) + ", volume=" +
               std::to_string(cfg_.volume) + ", engine=" + cfg_.engine + ")";
    }
    std::string p = style_.pitch > 0 ? "+" + std::to_string(style_.pitch)
                                     : std::to_string(style_.pitch);
    return "voice=" + style_.voice_name +
           (style_.edge_voice.empty() ? " [local pack]" : " [online neural]") +
           " kind=" + style_.kind + " rate=" +
           std::to_string(style_.rate).substr(0, 4) + " pitch=" + p + "% volume=" +
           std::to_string(style_.volume) + (style_.once ? " (next clip only)" : " (sustained)");
}

void TTSManager::reset_style() {
    std::lock_guard<std::mutex> lock(m_);
    style_.active = false;
    style_.once = false;
}

void TTSManager::worker_loop() {
    Logger::info(kTag, "tts worker started");
    std::unique_ptr<TTSBackend> backend;
    while (running_.load()) {
        SynthRequest req;
        {
            std::lock_guard<std::mutex> lock(m_);
            if (!queue_.empty()) { req = std::move(queue_.front()); queue_.pop_front(); }
        }
        if (!req.out_path.empty()) {
            // Snapshot the config under the lock so worker decisions never race
            // with set_config() (fix: cfg_ was read outside the mutex).
            TTSConfig snap;
            {
                std::lock_guard<std::mutex> lock(m_);
                snap = cfg_;
            }
            // Rebuild backend if the mode changed.
            bool online = (snap.backend == "online");
            if ((online && !dynamic_cast<OnlineTTS*>(backend.get())) ||
                (!online && !dynamic_cast<OfflineTTS*>(backend.get()))) {
                if (online) backend = std::make_unique<OnlineTTS>("");
                else backend = std::make_unique<OfflineTTS>();
            }
            std::string err;
            if (backend && backend->synthesize(req, &err)) {
                if (on_audio_ready_) on_audio_ready_(req.out_path, req.target, req.is_private);
            } else {
                Logger::warn(kTag, "tts synthesize failed: " + err);
            }
        }
        // Periodic temp-audio cleanup.
        if (cfg_.audio_cleanup_enabled) cleanup_old_audio();
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    Logger::info(kTag, "tts worker stopped");
}

void TTSManager::cleanup_old_audio() {
    // Best-effort: delete temp wav files older than the configured window to
    // avoid long-term memory/disk buildup. Runs on a timer inside the worker.
    std::error_code ec;
    std::string dir = temp_dir_;
    auto cutoff = std::chrono::system_clock::now() -
                  std::chrono::hours(std::max(1, cfg_.audio_cleanup_hours));
    if (!fs::exists(dir, ec)) return;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (ec) break;
        const auto& p = entry.path();
        if (p.extension() != ".wav") continue;
        auto ftime = fs::last_write_time(p, ec);
        if (ec) continue;
        auto sctime = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
            ftime - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
        if (sctime < cutoff) {
            fs::remove(p, ec);
            Logger::debug(kTag, "cleaned old audio: " + p.string());
        }
    }
}

} // namespace nai
