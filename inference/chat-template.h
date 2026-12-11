#pragma once
#include "session.h"
#include "chat.h"
#include "prompt-tokens.h"
#include <atomic>

namespace local_chat::detail {

struct Prompt {
    common_chat_params native;
    std::string text;
    InputSpans input;
    bool thinking_enabled = true;
};

class ChatTemplate {
public:
    explicit ChatTemplate(const llama_model &, const std::atomic_bool *stop = nullptr);
    explicit ChatTemplate(std::string source, std::string bos = {}, std::string eos = {});
    Prompt render(const Conversation &, const std::atomic_bool *stop = nullptr) const;
    bool thinking_control() const { return thinking_control_; }

private:
    void init(const llama_model *, const std::string &, const std::string &, const std::string &,
              const std::atomic_bool *);
    common_chat_templates_ptr templates_;
    bool thinking_control_ = false;
    bool system_role_ = true, typed_only_ = false;
};

} // namespace local_chat::detail
