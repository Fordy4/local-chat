#include "chat-template.h"
#include "render-limits.h"
#include "llama-model.h"
#include <windows.h>

namespace local_chat::detail {
namespace {
void check_text(const std::string &text, size_t limit) {
    if (text.size() > limit) throw std::length_error("Chat text exceeds byte limit");
    if (text.find('\0') != text.npos || (!text.empty() && !MultiByteToWideChar(
            CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0)))
        throw std::invalid_argument("Chat template input requires NUL-free UTF-8");
}

const std::string &source_for(const llama_model &model) {
    const auto main = model.gguf_kv.find("tokenizer.chat_template");
    const auto named = model.gguf_kv.find("tokenizer.chat_template.tool_use");
    const bool has_main = main != model.gguf_kv.end() && !main->second.empty();
    if (has_main && main->second != "chatml") return main->second;
    if (named != model.gguf_kv.end() && !named->second.empty()) return named->second;
    if (has_main) return main->second;
    throw std::runtime_error("GGUF has no embedded text chat template");
}

const char *role_name(Role role) {
    switch (role) {
        case Role::system: return "system";
        case Role::user: return "user";
        case Role::assistant: return "assistant";
    }
    throw std::invalid_argument("Invalid conversation role");
}
}

ChatTemplate::ChatTemplate(const llama_model &model, const std::atomic_bool *stop) {
    init(&model, source_for(model), {}, {}, stop);
}
ChatTemplate::ChatTemplate(std::string source, std::string bos, std::string eos) {
    init(nullptr, source, bos, eos, nullptr);
}

void ChatTemplate::init(const llama_model *model, const std::string &source, const std::string &bos,
                        const std::string &eos, const std::atomic_bool *stop) {
    check_text(source, 1u << 20);
    if (source.empty()) throw std::invalid_argument("Empty chat template");
    RenderScope scope(stop);
    templates_ = common_chat_templates_init(model, source, bos, eos);
    const auto caps = common_chat_templates_get_caps(templates_.get());
    system_role_ = caps.at("supports_system_role").get<bool>();
    typed_only_ = caps.at("supports_typed_content").get<bool>() && !caps.at("supports_string_content").get<bool>();
    // Advisory only. A template can support real histories this probe cannot render.
    common_chat_templates_inputs probe;
    probe.messages.push_back({"user", "test"});
    probe.reasoning_format = COMMON_REASONING_FORMAT_AUTO;
    try {
        const auto enabled = common_chat_templates_apply(templates_.get(), probe);
        probe.enable_thinking = false;
        const auto disabled = common_chat_templates_apply(templates_.get(), probe);
        thinking_control_ = enabled.prompt.str() != disabled.prompt.str();
    } catch (const std::runtime_error &) {
        RenderScope::checkpoint();
    } catch (const std::logic_error &) {
        RenderScope::checkpoint();
    }
}

Prompt ChatTemplate::render(const Conversation &conversation, const std::atomic_bool *stop) const {
    RenderScope scope(stop);
    if (conversation.messages.empty()) throw std::invalid_argument("Empty conversation");
    common_chat_templates_inputs inputs;
    inputs.reasoning_format = COMMON_REASONING_FORMAT_AUTO;
    if (conversation.thinking) inputs.enable_thinking = *conversation.thinking;
    size_t remaining = render_byte_limit;
    for (const auto &message : conversation.messages) {
        RenderScope::checkpoint();
        // Include one message descriptor in the envelope even for empty turns.
        if (sizeof(common_chat_msg) > remaining) throw std::length_error("Conversation exceeds byte limit");
        remaining -= sizeof(common_chat_msg);
        check_text(message.content, remaining);
        remaining -= message.content.size();
        common_chat_msg next{role_name(message.role), message.content};
        if (!system_role_ && message.role == Role::system &&
                (!inputs.messages.empty() || conversation.messages.size() == 1))
            throw std::invalid_argument("Template requires a leading system instruction followed by a message");
        if (message.reasoning) {
            if (message.role != Role::assistant) throw std::invalid_argument("Only assistants carry reasoning");
            check_text(*message.reasoning, remaining);
            remaining -= message.reasoning->size();
            next.reasoning_content = *message.reasoning;
        }
        inputs.messages.push_back(std::move(next));
    }
    // b13065 performs its leading-system string merge after normalizing typed content.
    // Merge the two canonical strings before that normalization for this capability combination.
    if (typed_only_ && !system_role_ && inputs.messages.front().role == "system") {
        auto &messages = inputs.messages;
        messages[1].content = messages[0].content + "\n" + messages[1].content;
        messages.erase(messages.begin());
    }
    Prompt prompt;
    prompt.thinking_enabled = inputs.enable_thinking;
    prompt.native = common_chat_templates_apply(templates_.get(), inputs);
    for (const auto &part : prompt.native.prompt.parts) {
        const auto start = prompt.text.size();
        if (part.text.size() > render_byte_limit - start) throw std::length_error("Rendered chat exceeds byte limit");
        prompt.text += part.text;
        if (part.is_input() && !part.text.empty()) {
            if (!prompt.input.empty() && prompt.input.back().second == start)
                prompt.input.back().second = prompt.text.size();
            else
                prompt.input.emplace_back(start, prompt.text.size());
        }
    }
    check_text(prompt.text, render_byte_limit);
    return prompt;
}

} // namespace local_chat::detail
