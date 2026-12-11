#include "fixture-template.h"
#include "jinja/parser.h"
#include "json.h"
#include "llama.h"
#include <nlohmann/json.hpp>
#include <windows.h>
#include <bcrypt.h>
#include <array>
#include <cstdio>
#include <stdexcept>

namespace {
using json = nlohmann::json;
std::string checked_template(const llama_model * model) {
    const char * raw = llama_model_chat_template(model, nullptr);
    if (!raw) throw std::runtime_error("missing chat template");
    const std::string src(raw);
    std::array<unsigned char, 32> hash{};
    if (src.size() > 65536 || BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
            reinterpret_cast<PUCHAR>(const_cast<char *>(src.data())), static_cast<ULONG>(src.size()),
            hash.data(), static_cast<ULONG>(hash.size())) < 0) throw std::runtime_error("template hash failed");
    constexpr char digits[] = "0123456789abcdef";
    std::string hex;
    for (const auto byte : hash) {
        hex += digits[byte >> 4];
        hex += digits[byte & 15];
    }
    if (hex != "a4aee8afcf2e0711942cf848899be66016f8d14a889ff9ede07bca099c28f715")
        throw std::runtime_error("template outside verification fixture");
    return src;
}

std::string render(const std::string & src, const json & messages, bool thinking) {
    jinja::context ctx(src);
    const json args = {{"messages", messages}, {"add_generation_prompt", true}, {"enable_thinking", thinking}};
    jinja::global_from_json(ctx, common_json::parse(args.dump()), 0);
    const auto program = jinja::parse_from_tokens(jinja::lexer{}.tokenize(src));
    return jinja::render_string_parts(jinja::runtime::gather_string_parts(jinja::runtime(ctx).execute(program)));
}

json message(std::string role, std::string content) {
    return {{"role", role}, {"content", content}};
}
}

std::string render_prompt(const llama_model * model, std::string_view request, bool thinking) {
    return render(checked_template(model), json::array({message("user", std::string(request))}), thinking);
}

void check_template(const llama_model * model) {
    const auto src = checked_template(model);
    const auto single = json::array({message("user", "  Hello  ")});
    auto system = single;
    system.insert(system.begin(), message("system", "  Be brief. "));
    auto multi = system;
    multi.push_back(message("assistant", "<think>old reasoning</think> Hi."));
    multi.push_back(message("user", " Again? "));
    const std::string u = "<|im_start|>user\nHello<|im_end|>\n";
    const std::string s = "<|im_start|>system\nBe brief.<|im_end|>\n";
    // The template strips only newlines following the historical closing delimiter.
    const std::string history = "<|im_start|>assistant\n Hi.<|im_end|>\n<|im_start|>user\nAgain?<|im_end|>\n";
    llama_chat_message msg{"user", "Hello"};
    std::array<char, 1024> core{};
    int n = llama_chat_apply_template(src.c_str(), &msg, 1, true, core.data(), static_cast<int>(core.size()));
    for (bool thinking : {false, true}) {
        std::string suffix = thinking ? "<|im_start|>assistant\n<think>\n" :
                                        "<|im_start|>assistant\n<think>\n\n</think>\n\n";
        auto compare = [&](const json & messages, const std::string & expected) {
            auto actual = render(src, messages, thinking);
            if (actual != expected)
                throw std::runtime_error("template mismatch: expected " + json(expected).dump() +
                                         " got " + json(actual).dump());
        };
        compare(single, u + suffix);
        compare(system, s + u + suffix);
        compare(multi, s + u + history + suffix);
        bool match = n >= 0 && n < static_cast<int>(core.size()) && std::string(core.data(), n) == u + suffix;
        std::fprintf(stderr, "template: three Jinja goldens passed; core matches thinking=%d: %d\n", thinking, match);
    }
}

