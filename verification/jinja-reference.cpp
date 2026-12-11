#include "chat.h"
#include <fstream>
#include <iterator>
#include "jinja/parser.h"
#include "jinja/caps.h"
#include "json.h"
#include <iostream>
#include <stdexcept>

int main(int argc, char **argv) try {
    if (argc > 1) {
        std::ifstream file(argv[1], std::ios::binary);
        if (!file) throw std::runtime_error("Missing template fixture");
        std::string source{std::istreambuf_iterator<char>(file), {}};
        auto native = common_chat_templates_init(nullptr, source, "<s>", "</s>");
        if (argc == 3) {
            common_chat_templates_inputs inputs;
            inputs.messages.push_back({"user", "Hello"});
            inputs.reasoning_format = COMMON_REASONING_FORMAT_AUTO;
            common_chat_session chat(native.get(), nullptr, inputs);
            const auto &msg = chat.finish(common_chat_input(argv[2]));
            inputs.messages.push_back(msg);
            inputs.messages.push_back({"user", "Continue."});
            auto next = common_chat_templates_apply(native.get(), inputs);
            std::cout << common_json::array({msg.reasoning_content, msg.content, next.prompt.str()}).dump() << "\n";
            return 0;
        }
        for (int history = 0; history < 3; ++history) {
            for (int thinking : {-1, 0, 1}) {
                common_chat_templates_inputs inputs;
                if (thinking >= 0) inputs.enable_thinking = thinking != 0;
                inputs.reasoning_format = COMMON_REASONING_FORMAT_AUTO;
                if (history) inputs.messages.push_back({"system", "Brief."});
                inputs.messages.push_back({"user", "  Hello  "});
                if (history == 2) {
                    common_chat_msg msg{"assistant", "Hi."};
                    msg.reasoning_content = "old thought";
                    inputs.messages.push_back(msg);
                    inputs.messages.push_back({"user", " Again? "});
                }
                auto result = common_chat_templates_apply(native.get(), inputs);
                common_json parts = common_json::array();
                for (const auto &p : result.prompt.parts) parts.push_back(common_json::array({p.text, p.mark}));
                std::cout << common_json::array({parts, result.generation_prompt, result.additional_stops}).dump() << "\n";
            }
        }
        return 0;
    }
    const std::string source =
        "{% macro label(m) %}{{ m['role'] | upper }}{% endmacro %}"
        "{% for m in messages %}{{ label(m) }}:{{ m.content | trim }}{% endfor %}"
        "{% if tools %}TOOLS{% endif %}{% if add_generation_prompt %}|A{% endif %}";
    auto program = jinja::parse_from_tokens(jinja::lexer{}.tokenize(source));
    const auto caps = jinja::caps_get(program);
    if (!caps.supports_string_content) throw std::runtime_error("caps string");
    jinja::context ctx(source);
    jinja::global_from_json(ctx, common_json::parse(R"({"messages":[{"role":"user","content":"  example  "}]})"), jinja::MARK_INPUT);
    ctx.set_val("add_generation_prompt", jinja::mk_val<jinja::value_bool>(true));
    auto parts = jinja::runtime::gather_string_parts(jinja::runtime(ctx).execute(program));
    auto prompt = jinja::render_string_parts(parts);
    if (prompt != "USER:example|A") throw std::runtime_error("render: " + prompt);
    bool input = false, literal = false;
    for (const auto & p : parts->val_str.parts) {
        input |= p.is_input() && p.val.find("example") != std::string::npos;
        literal |= !p.is_input() && p.val.find("|A") != std::string::npos;
    }
    if (!input || !literal) throw std::runtime_error("marks");
    std::cout << prompt << "\nmarked content and literal suffix verified\n" << caps.to_string() << "\n";
    const std::string plain = "{% for m in messages %}{{ m.content }}{% endfor %}|A";
    auto fixed = jinja::parse_from_tokens(jinja::lexer{}.tokenize(plain));
    auto msgs = jinja::mk_val<jinja::value_array>();
    for (size_t i = 0; i < 513; ++i) {
        auto msg = jinja::mk_val<jinja::value_object>();
        msg->insert("role", jinja::mk_val<jinja::value_string>(i % 2 ? "assistant" : "user"));
        msg->insert("content", jinja::mk_val<jinja::value_string>("x"));
        msgs->push_back(msg);
    }
    jinja::context small(plain);
    small.set_val("messages", msgs);
    for (bool generation : {false, true}) {
        small.set_val("add_generation_prompt", jinja::mk_val<jinja::value_bool>(generation));
        const auto text = jinja::render_string_parts(jinja::runtime::gather_string_parts(jinja::runtime(small).execute(fixed)));
        if (text != std::string(513, 'x') + "|A") return 1;
    }
    std::cout << "513 messages, 515 output bytes, identical generation flag variants\n";
} catch (const std::exception &e) { std::cerr << e.what() << "\n"; return 1; }
