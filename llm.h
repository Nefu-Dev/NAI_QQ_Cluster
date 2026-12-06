// ============================================================================
// llm.h — LLMClient / DeepSeekClient / LocalModel
// ----------------------------------------------------------------------------
// API call specification (DeepSeek v1 /chat/completions):
//   * the System prompt is FIXED and unchanged (to preserve prefix caching)
//   * ALL two-line context + 【P:persona】 are packed into a SINGLE
//     user.content — never split across multiple messages
//   * "thinking" is disabled, max_tokens caps the output
//
// DeepSeekClient implements the remote mode; LocalModel implements the
// degraded (quota-exhausted) mode using an embedded small local model, so the
// pipeline keeps running without the remote API.
// ============================================================================
#ifndef NAI_LLM_H
#define NAI_LLM_H

#include <string>
#include <vector>

#include "config.hpp"

namespace nai {

// A tool the model may call (OpenAI function schema).
struct LLMTool {
    std::string name;
    std::string description;
    std::string parameters_json;  // JSON object as string
};

// A function call the model requested.
struct LLMToolCall {
    std::string id;
    std::string name;
    std::string arguments;        // JSON args as string
};

// One message in the roundtrip used for tool loops. For an assistant tool-request
// turn, tool_calls is populated (content may be empty). For a tool result turn,
// tool_call_id + content carry the result. reasoning_content holds DeepSeek's
// thinking-mode text, which MUST be echoed back on the next assistant turn.
struct LLMMessage {
    std::string role;                        // system | user | assistant | tool
    std::string content;
    std::vector<LLMToolCall> tool_calls;
    std::string tool_call_id;
    std::string reasoning_content;           // DeepSeek thinking-mode text
};

struct LLMResult {
    bool ok = false;
    std::string text;                 // assistant reply
    std::vector<LLMToolCall> tool_calls;
    std::string reasoning_content;    // DeepSeek thinking-mode text (echo back)
    long long prompt_tokens = 0;
    long long completion_tokens = 0;
    long long total_tokens = 0;
};

class LLMClient {
public:
    virtual ~LLMClient() = default;
    // system_prompt is fixed; user_content is the single packed two-line
    // context (including 【P:persona】).
    virtual LLMResult chat(const std::string& system_prompt,
                           const std::string& user_content) = 0;
    // Tool-capable roundtrip: 'messages' holds system/user plus any accumulated
    // assistant tool-requests and tool results. Returns the assistant reply,
    // possibly with tool_calls for the caller to execute. The default
    // implementation (no tool support) just answers from the last user content.
    virtual LLMResult chat_with_tools(const std::vector<LLMMessage>& messages,
                                      const std::vector<LLMTool>& tools);
    // Refresh runtime config (called when the GUI edits LLM settings).
    virtual void update_config(const AppConfig& cfg) { (void)cfg; }
};

class DeepSeekClient : public LLMClient {
public:
    explicit DeepSeekClient(const AppConfig& cfg);
    void update_config(const AppConfig& cfg) override;

    LLMResult chat(const std::string& system_prompt,
                   const std::string& user_content) override;
    LLMResult chat_with_tools(const std::vector<LLMMessage>& messages,
                              const std::vector<LLMTool>& tools) override;

private:
    std::string api_key_;
    std::string base_;
    std::string model_;
    int         max_tokens_;
};

// Embedded local model (degraded mode). Runs REAL local inference through two
// pluggable paths, chosen automatically:
//   1) local-LLM-server path (always available): talks OpenAI-compatible
//      /chat/completions on a localhost server (llama.cpp `llama-server` or
//      Ollama). Zero remote tokens, full two-line context preserved.
//   2) embedded-llama.cpp path (built with NAI_ENABLE_LOCAL_LLM=ON): loads the
//      .gguf model directly via the llama.cpp C API.
//   3) fallback stub (model not configured): keeps the pipeline alive.
class LocalModel : public LLMClient {
public:
    explicit LocalModel(const AppConfig& cfg);

    void update_config(const AppConfig& cfg) override;

    LLMResult chat(const std::string& system_prompt,
                   const std::string& user_content) override;
    LLMResult chat_with_tools(const std::vector<LLMMessage>& messages,
                              const std::vector<LLMTool>& tools) override;

private:
    LLMResult chat_via_server(const std::string& system_prompt,
                              const std::string& user_content);
    LLMResult chat_via_server_tools(const std::vector<LLMMessage>& messages,
                                    const std::vector<LLMTool>& tools);
#if defined(NAI_ENABLE_LOCAL_LLM) && NAI_ENABLE_LOCAL_LLM
    LLMResult chat_via_llamacpp(const std::string& system_prompt,
                                const std::string& user_content);
#endif

    std::string model_path_;
    std::string server_base_;
    std::string server_model_;
    int max_tokens_;
};

// Minimal one-shot connectivity check against an OpenAI-compatible
// /chat/completions endpoint (used by the GUI "Test connection" button for
// DeepSeek v1). Fills *out with a short human-readable result and returns true
// when a model reply is actually received.
bool test_chat_completion(const std::string& base,
                          const std::string& bearer_key,
                          const std::string& model,
                          int max_tokens,
                          std::string* out);

} // namespace nai
#endif // NAI_LLM_H
