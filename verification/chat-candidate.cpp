#include "native-output.h"
#include <fstream>
#include <iostream>
#include <iterator>

int main(int argc, char **argv) try {
    using namespace local_chat;
    if (argc < 2 || argc > 3) throw std::invalid_argument("Supply a template fixture");
    std::ifstream file(argv[1], std::ios::binary);
    if (!file) throw std::runtime_error("Missing template fixture");
    detail::ChatTemplate chat({std::istreambuf_iterator<char>(file), {}}, "<s>", "</s>");
    if (argc == 3) {
        auto prompt = chat.render(Conversation{{{Role::user, "Hello"}}});
        detail::NativeOutput output(prompt.native, nullptr);
        const std::string raw = argv[2];
        std::string visible, reasoning;
        auto emit = [&](Event event) {
            auto &channel = event.type == EventType::reasoning ? reasoning : visible;
            if (event.replace_text) channel.clear();
            channel += event.text;
            return true;
        };
        for (char byte : raw) output.feed(std::string(1, byte), LLAMA_TOKEN_NULL, emit);
        auto result = output.finish(false, emit);
        if (!result.replayable || result.bytes != raw || visible != result.assistant.content ||
            reasoning != result.assistant.reasoning.value_or("")) throw std::runtime_error("Stream replay mismatch " + result.parse_error);
        Conversation next{{{Role::user, "Hello"}, result.assistant, {Role::user, "Continue."}}};
        std::cout << common_json::array({reasoning, visible, chat.render(next).text}).dump() << "\n";
        return 0;
    }
    for (int history = 0; history < 3; ++history) {
        for (int thinking : {-1, 0, 1}) {
            Conversation conversation;
            if (thinking >= 0) conversation.thinking = thinking != 0;
            if (history) conversation.messages.push_back({Role::system, "Brief."});
            conversation.messages.push_back({Role::user, "  Hello  "});
            if (history == 2) {
                conversation.messages.push_back({Role::assistant, "Hi.", "old thought"});
                conversation.messages.push_back({Role::user, " Again? "});
            }
            auto result = chat.render(conversation);
            common_json parts = common_json::array();
            for (const auto &p : result.native.prompt.parts) parts.push_back(common_json::array({p.text, p.mark}));
            std::cout << common_json::array({parts, result.native.generation_prompt, result.native.additional_stops}).dump() << "\n";
        }
    }
    return 0;
} catch (const std::exception &e) { std::cerr << e.what() << "\n"; return 1; }
