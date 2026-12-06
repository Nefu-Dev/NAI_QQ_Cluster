// ============================================================================
// llm.cpp — DeepSeekClient / LocalModel
// ============================================================================
#include "llm.h"
#include "http.h"
#include "json_min.h"
#include "utils.h"

#include <algorithm>
#include <thread>
#include <vector>

namespace nai {

using nlohmann::json;

static const char* kTag = "llm";

// ---------------------------------------------------------------------------
// Shared helper: POST an OpenAI-compatible /chat/completions request.
//   * messages_array: full JSON message list (system/user/assistant/tool).
//   * tools_array:   optional function schemas (empty = no tools).
//   * the System prompt is FIXED and the two-line context is packed in a SINGLE
//     user.content (API-call spec). "thinking" disabled, max_tokens caps output.
// ---------------------------------------------------------------------------
static LLMResult post_chat_full(const std::string& base,
                                const std::string& model,
                                const std::string& bearer_key,
                                const json& messages_array,
                                const json& tools_array,
                                int max_tokens) {
    LLMResult res;
    json payload;
    payload["model"] = model;
    payload["messages"] = messages_array;
    payload["max_tokens"] = max_tokens;
    payload["stream"] = false;
    // Disable DeepSeek thinking mode: otherwise the model burns max_tokens on
    // reasoning_content and can return an EMPTY content after multi-round tool
    // loops (symptom: "发消息都没回" + <pic> never fires). v1 supports
    // {"thinking":{"type":"disabled"}} on thinking-capable models.
    json thinking;
    thinking["type"] = "disabled";
    payload["thinking"] = thinking;
    if (tools_array.is_array() && !tools_array.empty()) {
        payload["tools"] = tools_array;
        payload["tool_choice"] = "auto";
    }

    HttpOptions opt;
    if (!bearer_key.empty()) opt.bearer_token = bearer_key;
    // 60s cap per roundtrip. The WinHTTP layer now enforces this (previously it
    // blocked forever on a slow remote LLM — the "对话卡死" root cause).
    opt.timeout_ms = 60000;

    HttpResponse resp;
    std::string err;
    if (!HttpClient::post_json(base, payload.dump(), opt, resp, &err)) {
        Logger::error(kTag, "chat/completions request failed: " + err);
        return res;
    }
    if (!resp.ok()) {
        Logger::error(kTag, "chat/completions HTTP " + std::to_string(resp.status) +
                      ": " + resp.body);
        return res;
    }
    try {
        json r = json::parse(resp.body);
        if (r.contains("error")) {
            Logger::error(kTag, "LLM error: " + r["error"].dump());
            return res;
        }
        const auto& choices = r.at("choices");
        if (!choices.empty() && choices[0].is_object() && choices[0].contains("message")) {
            const json& m = choices[0]["message"];
            res.text = m.value("content", std::string());
            res.reasoning_content = m.value("reasoning_content", std::string());
            if (m.contains("tool_calls") && m["tool_calls"].is_array()) {
                const json& tcs = m["tool_calls"];
                for (size_t i = 0; i < tcs.size(); ++i) {
                    const json& tc = tcs[i];
                    LLMToolCall call;
                    call.id = tc.value("id", std::string());
                    const json* fn = tc.contains("function") ? &tc["function"] : nullptr;
                    if (fn) {
                        call.name = fn->value("name", std::string());
                        call.arguments = fn->value("arguments", std::string());
                    }
                    res.tool_calls.push_back(std::move(call));
                }
            }
            // DeepSeek-family models sometimes emit tool calls as INLINE markup
            // ("<｜｜ calls>…invoke name=…") inside content instead of the
            // structured tool_calls field. That markup used to be delivered to
            // the user verbatim ("MCP 调用直接输出出来了"). Salvage it into real
            // tool calls and strip it from the visible text.
            size_t mk = res.text.find("\xEF\xBC\xBC");   // fullwidth vertical bar
            if (res.text.find("<|") != std::string::npos ||
                res.text.find("｜") != std::string::npos ||
                (mk != std::string::npos && res.text.find("<") != std::string::npos)) {
                auto stripped = StringUtils::strip_tool_markup(res.text);
                // Best-effort execution: one invocation per markup block.
                size_t p = 0;
                while (true) {
                    size_t iv = res.text.find("invoke name=\"", p);
                    if (iv == std::string::npos) break;
                    size_t ns = iv + 13;
                    size_t ne = res.text.find('"', ns);
                    if (ne == std::string::npos || ne - ns > 60) break;
                    LLMToolCall call;
                    call.name = res.text.substr(ns, ne - ns);
                    // Collect parameter name/value pairs inside this block.
                    std::string args = "{";
                    bool first = true;
                    size_t pp = ne;
                    while (true) {
                        size_t pn = res.text.find("parameter name=\"", pp);
                        if (pn == std::string::npos) break;
                        size_t kv = pn + 16;
                        size_t ke = res.text.find('"', kv);
                        if (ke == std::string::npos || ke - kv > 40) break;
                        std::string key = res.text.substr(kv, ke - kv);
                        size_t gt = res.text.find('>', ke);
                        if (gt == std::string::npos) break;
                        size_t pe = res.text.find('<', gt + 1);
                        if (pe == std::string::npos) break;
                        std::string val = res.text.substr(gt + 1, pe - gt - 1);
                        // JSON-escape the value (quotes/backslashes/newlines).
                        std::string ev;
                        for (char c : val) {
                            if (c == '"' || c == '\\') ev += std::string("\\") + c;
                            else if (c == '\n') ev += "\\n";
                            else if (c == '\r') continue;
                            else ev += c;
                        }
                        if (!first) args += ",";
                        first = false;
                        args += "\"" + key + "\":\"" + ev + "\"";
                        pp = pe;
                    }
                    args += "}";
                    call.arguments = args;
                    call.id = "call_inline_" + std::to_string(res.tool_calls.size() + 1);
                    if (!call.name.empty()) res.tool_calls.push_back(std::move(call));
                    p = ne;
                }
                res.text = std::move(stripped);
            }
        }
        if (r.contains("usage")) {
            res.prompt_tokens = r["usage"].value("prompt_tokens", 0LL);
            res.completion_tokens = r["usage"].value("completion_tokens", 0LL);
            res.total_tokens = r["usage"].value("total_tokens", 0LL);
        }
        res.ok = !res.text.empty() || !res.tool_calls.empty();
    } catch (const std::exception& e) {
        Logger::error(kTag, std::string("LLM parse error: ") + e.what());
        return res;
    }
    return res;
}

// Strip bytes that make an OpenAI JSON payload invalid (DeepSeek rejects these
// with HTTP 400 "invalid unicode code point" — seen when image/desktop text
// contains isolated surrogates, noncharacters, or lone control bytes). Each
// invalid codepoint becomes a space so byte offsets stay meaningful.
static std::string sanitize_utf8(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    size_t i = 0, n = in.size();
    while (i < n) {
        unsigned char c = static_cast<unsigned char>(in[i]);
        if (c < 0x80) {
            unsigned char ch = c;
            if (ch < 0x20 && ch != '\t' && ch != '\n' && ch != '\r') {
                out += ' ';                    // control chars -> space
            } else {
                out += static_cast<char>(ch);
            }
            ++i;
            continue;
        }
        size_t len; unsigned cp = 0;
        if ((c & 0xE0) == 0xC0) { len = 2; cp = c & 0x1F; }
        else if ((c & 0xF0) == 0xE0) { len = 3; cp = c & 0x0F; }
        else if ((c & 0xF8) == 0xF0) { len = 4; cp = c & 0x07; }
        else { out += ' '; ++i; continue; }     // invalid lead byte
        if (i + len > n) { out += ' '; ++i; continue; }
        bool ok = true;
        for (size_t k = 1; k < len; ++k) {
            unsigned char cc = static_cast<unsigned char>(in[i + k]);
            if ((cc & 0xC0) != 0x80) { ok = false; break; }
            cp = (cp << 6) | (cc & 0x3F);
        }
        if (!ok) { out += ' '; ++i; continue; }
        // Isolated surrogates, noncharacters, out-of-range -> space.
        if ((len == 3 && cp >= 0xD800 && cp <= 0xDFFF) ||
            (cp >= 0xFFFE && cp <= 0xFFFF) || cp > 0x10FFFF) {
            out += ' ';
            i += len;
            continue;
        }
        out.append(in, i, len);
        i += len;
    }
    return out;
}

// Serialize a message vector into a JSON messages array (OpenAI protocol).
static json messages_to_json(const std::vector<LLMMessage>& messages) {
    json out = json::array();
    for (const auto& m : messages) {
        json j;
        j["role"] = m.role;
        if (m.role == "assistant" && !m.tool_calls.empty()) {
            j["content"] = nullptr;
            // DeepSeek thinking mode REQUIRES echoing reasoning_content back on
            // the assistant tool-request turn, else HTTP 400. Send it when held.
            if (!m.reasoning_content.empty()) {
                j["reasoning_content"] = sanitize_utf8(m.reasoning_content);
            }
            json tcs = json::array();
            int k = 0;
            for (const auto& tc : m.tool_calls) {
                json t;
                t["id"] = sanitize_utf8(tc.id);
                t["type"] = "function";
                t["function"]["name"] = sanitize_utf8(tc.name);
                t["function"]["arguments"] =
                    sanitize_utf8(tc.arguments.empty() ? std::string("{}") : tc.arguments);
                tcs[k] = t;
                ++k;
            }
            j["tool_calls"] = tcs;
        } else if (m.role == "tool") {
            j["tool_call_id"] = sanitize_utf8(m.tool_call_id);
            j["content"] = sanitize_utf8(m.content);
        } else {
            j["content"] = sanitize_utf8(m.content);
        }
        out[static_cast<int>(out.size())] = j;
    }
    return out;
}

// Serialize a tool vector into a JSON "tools" array (OpenAI function schemas).
static json tools_to_json(const std::vector<LLMTool>& tools) {
    json arr = json::array();
    for (size_t i = 0; i < tools.size(); ++i) {
        json j;
        j["type"] = "function";
        j["function"]["name"] = sanitize_utf8(tools[i].name);
        j["function"]["description"] = sanitize_utf8(tools[i].description);
        j["function"]["parameters"] = tools[i].parameters_json.empty()
            ? json::parse(std::string("{}"))
            : json::parse(sanitize_utf8(tools[i].parameters_json));
        arr[i] = j;
    }
    return arr;
}

// Plain single-user chat (no tools).
static LLMResult post_chat_completions(const std::string& base,
                                       const std::string& model,
                                       const std::string& bearer_key,
                                       const std::string& system_prompt,
                                       const std::string& user_content,
                                       int max_tokens) {
    json sys_msg; sys_msg["role"] = "system"; sys_msg["content"] = system_prompt;
    json usr_msg; usr_msg["role"] = "user";   usr_msg["content"] = user_content;
    json msgs = json::array();
    msgs[0] = sys_msg;
    msgs[1] = usr_msg;
    json tools = json::array();
    return post_chat_full(base, model, bearer_key, msgs, tools, max_tokens);
}

// Default tool-capable roundtrip: clients without real tool support just answer
// from the (last) user content via plain chat().
LLMResult LLMClient::chat_with_tools(const std::vector<LLMMessage>& messages,
                                     const std::vector<LLMTool>& tools) {
    (void)tools;
    std::string sys, user;
    for (const auto& m : messages) {
        if (m.role == "system") sys = m.content;
        else if (m.role == "user") user = m.content;
    }
    return chat(sys, user);
}

// ---------------------------------------------------------------------------
// DeepSeekClient (remote mode)
// ---------------------------------------------------------------------------
DeepSeekClient::DeepSeekClient(const AppConfig& cfg) { update_config(cfg); }

void DeepSeekClient::update_config(const AppConfig& cfg) {
    api_key_ = cfg.deepseek_api_key;
    base_    = cfg.deepseek_base;
    model_   = cfg.deepseek_model;
    max_tokens_ = cfg.deepseek_max_tokens;
}

LLMResult DeepSeekClient::chat(const std::string& system_prompt,
                               const std::string& user_content) {
    if (api_key_.empty()) {
        Logger::error(kTag, "DeepSeek API key is empty");
        return LLMResult{};
    }
    return post_chat_completions(base_, model_, api_key_, system_prompt,
                                 user_content, max_tokens_);
}

LLMResult DeepSeekClient::chat_with_tools(const std::vector<LLMMessage>& messages,
                                          const std::vector<LLMTool>& tools) {
    if (api_key_.empty()) {
        Logger::error(kTag, "DeepSeek API key is empty");
        return LLMResult{};
    }
    return post_chat_full(base_, model_, api_key_, messages_to_json(messages),
                          tools_to_json(tools), max_tokens_);
}

// ---------------------------------------------------------------------------
// LocalModel (degraded / real local AI mode)
// ---------------------------------------------------------------------------
LocalModel::LocalModel(const AppConfig& cfg) { update_config(cfg); }

void LocalModel::update_config(const AppConfig& cfg) {
    model_path_    = cfg.local_model_path;
    server_base_   = cfg.local_llm_base;
    server_model_  = cfg.local_llm_model;
    max_tokens_    = cfg.deepseek_max_tokens;
}

LLMResult LocalModel::chat(const std::string& system_prompt,
                           const std::string& user_content) {
    // Path 1: OpenAI-compatible local server (llama.cpp / Ollama).
    if (!server_base_.empty()) {
        return chat_via_server(system_prompt, user_content);
    }
#if defined(NAI_ENABLE_LOCAL_LLM) && NAI_ENABLE_LOCAL_LLM
    // Path 2: embedded llama.cpp inference on a local .gguf.
    if (!model_path_.empty()) {
        return chat_via_llamacpp(system_prompt, user_content);
    }
#endif
    // Path 3: fallback — keep the pipeline alive with a short line.
    Logger::warn(kTag, "no local AI configured; using fallback reply");
    LLMResult res;
    res.ok = true;
    res.text = "（本地小模型）我在离线降级模式下，暂时无法给出详细答复，请稍后再试。";
    return res;
}

LLMResult LocalModel::chat_via_server(const std::string& system_prompt,
                                      const std::string& user_content) {
    Logger::info(kTag, "local inference via server: " + server_base_);
    // Same two-line single user.content as remote; zero remote tokens.
    return post_chat_completions(server_base_, server_model_, std::string(),
                                 system_prompt, user_content, max_tokens_);
}

LLMResult LocalModel::chat_via_server_tools(const std::vector<LLMMessage>& messages,
                                            const std::vector<LLMTool>& tools) {
    Logger::info(kTag, "local inference (tools) via server: " + server_base_);
    return post_chat_full(server_base_, server_model_, std::string(),
                          messages_to_json(messages), tools_to_json(tools), max_tokens_);
}

LLMResult LocalModel::chat_with_tools(const std::vector<LLMMessage>& messages,
                                      const std::vector<LLMTool>& tools) {
    // Tool-capable only on the local-LLM-server path. Embedded llama.cpp and the
    // fallback have no function-calling support; answer from the plain chat.
    if (!server_base_.empty()) {
        return chat_via_server_tools(messages, tools);
    }
    std::string sys, user;
    for (const auto& m : messages) {
        if (m.role == "system") sys = m.content;
        else if (m.role == "user") user = m.content;
    }
    return chat(sys, user);
}

bool test_chat_completion(const std::string& base, const std::string& bearer_key,
                          const std::string& model, int max_tokens, std::string* out) {
    if (out) out->clear();
    if (base.empty() || model.empty()) {
        if (out) *out = "API base/model 未配置";
        return false;
    }
    if (bearer_key.empty()) {
        if (out) *out = "API Key 为空，请先填入 DeepSeek API Key";
        return false;
    }
    LLMResult r = post_chat_completions(
        base, model, bearer_key,
        "You are a connectivity probe. Reply with exactly: pong.",
        "ping", max_tokens > 0 ? max_tokens : 32);
    if (!r.ok) {
        if (out) *out = "连接失败：未收到有效回复（检查 Key / 网络）";
        return false;
    }
    std::string reply = StringUtils::trim(r.text);
    if (reply.size() > 60) reply = reply.substr(0, 60) + "...";
    if (out) *out = "连接成功，模型回复: " + reply;
    return true;
}

#if defined(NAI_ENABLE_LOCAL_LLM) && NAI_ENABLE_LOCAL_LLM
#include <llama.h>LLMResult LocalModel::chat_via_llamacpp(const std::string& system_prompt,
                                        const std::string& user_content) {
    LLMResult res;

    // Initialize the llama.cpp backend once.
    llama_backend_init();

    // Model params.
    llama_model_params mp = llama_model_default_params();
    mp.n_gpu_layers = 0;                 // CPU-only, minimal footprint
    llama_model* model = llama_load_model_from_file(model_path_.c_str(), mp);
    if (!model) {
        Logger::error(kTag, "failed to load local model: " + model_path_);
        return res;
    }

    // Context params.
    llama_context_params cp = llama_context_default_params();
    cp.n_ctx = 2048;                     // compact context
    cp.n_threads = std::max(1u, std::thread::hardware_concurrency() / 2);
    llama_context* ctx = llama_new_context_with_model(model, cp);
    if (!ctx) {
        llama_free_model(model);
        Logger::error(kTag, "failed to create llama context");
        return res;
    }

    // Build the prompt: system + user (the single two-line context).
    std::string prompt = "[INST] " + system_prompt + "\n" + user_content + " [/INST]";

    // Tokenize.
    const int n_prompt = -llama_tokenize(ctx, prompt.c_str(), prompt.size(), nullptr, 0, true, false);
    std::vector<llama_token> tokens(static_cast<size_t>(n_prompt));
    if (llama_tokenize(ctx, prompt.c_str(), prompt.size(), tokens.data(), tokens.size(), true, false) < 0) {
        llama_free(ctx);
        llama_free_model(model);
        Logger::error(kTag, "tokenize failed");
        return res;
    }

    // Sampler chain: greedy (deterministic, low resource).
    llama_sampler* smpl = llama_sampler_chain_init(llama_sampler_chain_default_params());
    llama_sampler_chain_add(smpl, llama_sampler_init_greedy());

    // Decode loop until EOS or max_tokens.
    int n_pos = 0;
    std::string out;
    for (int i = 0; i < max_tokens_ && i < 1024; ++i) {
        if (llama_decode(ctx, llama_batch_get_one(tokens.data() + n_pos, 1, n_pos, 0))) break;
        ++n_pos;
        llama_token id = llama_sampler_sample(smpl, ctx, -1);
        if (llama_token_is_eog(model, id)) break;
        char buf[16];
        int len = llama_token_to_piece(model, id, buf, sizeof(buf), 0, true);
        if (len > 0) out.append(buf, static_cast<size_t>(len));
    }
    llama_sampler_free(smpl);
    llama_free(ctx);
    llama_free_model(model);

    res.text = StringUtils::trim(out);
    res.prompt_tokens = n_prompt;
    res.completion_tokens = n_pos;
    res.total_tokens = n_prompt + n_pos;
    res.ok = !res.text.empty();
    return res;
}
#endif // NAI_ENABLE_LOCAL_LLM

} // namespace nai
