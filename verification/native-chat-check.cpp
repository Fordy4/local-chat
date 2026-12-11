#include "native-output.h"
#include "model-files.h"
#include "llama-model.h"
#include <fstream>
#include <iostream>

using namespace local_chat;
using namespace local_chat::detail;

namespace {
void check(bool ok, const char *error) {
    if (!ok) throw std::runtime_error(error);
}

void check_stops() {
    const std::string text = "x🧠STOPz";
    for (size_t cut = 1; cut < text.size(); ++cut) {
        common_chat_params params;
        params.additional_stops = {"STOP", "SLOW"};
        NativeOutput stream(params, nullptr);
        std::string display;
        auto emit = [&](Event event) { display += event.text; return true; };
        auto first = text.substr(0, cut);
        bool done = stream.feed(first, 17, emit);
        if (!done) done = stream.feed(text.substr(cut), 18, emit);
        auto result = stream.finish(false, emit);
        check(done && result.assistant.content == "x🧠" && display == result.assistant.content &&
            result.replayable && !result.partial && result.bytes == (cut >= text.size()-1 ? first : text),
            "Fragmented stop, UTF-8 or native bytes differed");
    }

    const std::string raw("A\0\xff\xf0\x9f", 5);
    {
        common_chat_params params;
        NativeOutput bounded(params, nullptr);
        auto emit = [](Event) { return true; };
        bool limited = false;
        try { bounded.feed(std::string(render_byte_limit + 1, 'x'), 17, emit); }
        catch (const std::length_error &) { limited = true; }
        auto cut = bounded.finish(true, emit);
        check(limited && cut.tokens == std::vector<int32_t>{17} && !cut.bytes_complete &&
              !cut.replayable && cut.partial, "Oversized piece lost token identity or truncation state");
    }
    common_chat_params params;
    NativeOutput stream(params, nullptr);
    std::string display;
    auto emit = [&](Event event) { display += event.text; return true; };
    stream.feed(raw, 7, emit);
    auto result = stream.finish(true, emit);
    check(result.bytes == raw && result.tokens == std::vector<int32_t>{7} &&
          result.partial && !result.replayable && display == "A��", "Lossless partial byte contract failed");
    ChatTemplate plain("{{ messages[0].content }}");
    try { plain.render({{result.assistant}}); }
    catch (const std::invalid_argument &) { return; }
    throw std::runtime_error("Malformed native history entered the text boundary");
}

// Compare complete rendered token sequences with native literal/control entry
// points. Joining tokenized fragments is used only at a known control ID.
void transformed_tokens(const llama_vocab *vocab) {
    const auto eos = llama_vocab_eos(vocab);
    const auto marker = common_token_to_piece(vocab, eos, true);
    auto render = [&](const std::string &source, const std::string &input, const std::string &expected) {
        auto p = ChatTemplate(source).render({{{Role::user, input}}});
        check(p.text == expected, "Marked transformation changed native text");
        return tokenize_marked(*vocab, p.text, p.input);
    };
    const auto literal = common_tokenize(vocab, marker, false, false);
    for (const char *expr : {"[m.content] | join('')", "m.content.split('!')[0]", "m.content.rsplit('!')[-1]",
             "m.content[:]", "m.content | trim", "'{}'.format(m.content)", "'X'.replace('X',m.content)"}) {
        std::string input = marker;
        if (std::string_view(expr).find(".split") != std::string_view::npos) input += "!suffix";
        if (std::string_view(expr).find(".rsplit") != std::string_view::npos) input = "prefix!" + input;
        auto ids = render("{% for m in messages %}{{ " + std::string(expr) + " }}{% endfor %}", input, marker);
        check(ids == literal, "Literal control ID changed under transformation");
    }
    for (const char *src : {"{% for c in messages[0].content %}{{ c }}{% endfor %}",
            "{% set s=messages[0].content %}{% for i in range(s|length) %}{{ s[i] }}{% endfor %}"})
        check(render(src, marker, marker) == literal, "Character indexing or iteration lost origin");

    const auto joined = render("{{ [messages[0].content, messages[0].content] | join('" + marker + "') }}",
                               marker, marker + marker + marker);
    auto expected = literal;
    expected.push_back(eos);
    expected.insert(expected.end(), literal.begin(), literal.end());
    check(joined == expected, "Template separator or user element origin changed");
    expected = {eos};
    expected.insert(expected.end(), literal.begin(), literal.end());
    expected.push_back(eos);
    check(render("{{ ['" + marker + "','" + marker + "'] | join(messages[0].content) }}",
                 marker, marker + marker + marker) == expected, "Input separator or template element origin changed");
    check(render("{{ ['H',messages[0].content] | join('') }}", "ello", "Hello") ==
          common_tokenize(vocab, "Hello", false, true), "Marked join split an ordinary BPE merge");
    check(render("{{ ['a',messages[0].content] | join('') | capitalize }}", "BC", "Abc") ==
          common_tokenize(vocab, "Abc", false, true), "Origin runs changed native capitalization");
    const auto json = "\"" + marker + "\"";
    check(render("{{ messages[0].content | tojson }}", marker, json) == common_tokenize(vocab, json, false, false),
          "JSON serialization lost literal origin");
    for (auto serializer : {"tojson", "tojson(ensure_ascii=true)", "string"}) {
        const std::string expr = "{{ ['" + marker + "',messages[0].content] | " + serializer + " }}";
        auto p = ChatTemplate(expr).render({{{Role::user, marker + "\xc3\xa9"}}});
        // Same spelling occurs twice. Only the one originating in the literal
        // template element may become a control, even in the ASCII JSON path.
        auto first = p.text.find(marker), second = p.text.find(marker, first + marker.size());
        check(first != p.text.npos && second != p.text.npos, "Aggregate rendering lost elements");
        check(tokenize_marked(*vocab, p.text, p.input) ==
              tokenize_marked(*vocab, p.text, {{second,second + marker.size()}}), "Mixed serialized origin differs");
    }
    check(render("{{ messages[0].content | indent(2, true) }}", marker, "  " + marker) ==
          common_tokenize(vocab, "  " + marker, false, false), "Indented literal acquired control meaning");
    std::cout << "rendered literal, template, mixed join/separator and transformed token IDs passed\n";
}

void check_vocab(const std::filesystem::path &path, bool bos, bool eos) {
    ModelFiles files(path);
    auto stream = files.open();
    auto params = llama_model_default_params();
    params.vocab_only = true;
    params.n_gpu_layers = 0;
    llama_model_kv_override edges[3]{};
    strcpy_s(edges[0].key, "tokenizer.ggml.add_bos_token");
    strcpy_s(edges[1].key, "tokenizer.ggml.add_eos_token");
    edges[0].tag = edges[1].tag = LLAMA_KV_OVERRIDE_TYPE_BOOL;
    edges[0].val_bool = bos;
    edges[1].val_bool = eos;
    params.kv_overrides = edges;
    std::unique_ptr<llama_model, decltype(&llama_model_free)> model(
        llama_model_load_from_file_ptr(stream.get(), params), llama_model_free);
    check(model != nullptr, "Vocab load failed");
    auto *vocab = llama_model_get_vocab(model.get());
    check(llama_vocab_get_add_bos(vocab) == bos && llama_vocab_get_add_eos(vocab) == eos, "Edge flag override failed");
    std::string word = "Hello";
    auto native = common_tokenize(vocab, word, true, true);
    check(tokenize_marked(*vocab, word, {{1,3}}) == native, "Origin boundary split an ordinary BPE merge");

    const std::string special = common_token_to_piece(vocab, llama_vocab_eos(vocab), true);
    const auto text = "hello" + special + "world";
    auto literal = common_tokenize(vocab, text, true, false);
    auto control = common_tokenize(vocab, text, true, true);
    check(literal != control && tokenize_marked(*vocab, text, {{6,7}}) == literal &&
          tokenize_marked(*vocab, text, {}) == control, "Literal control spelling or automatic edge ID differed");

    ChatTemplate chat(*model);
    Conversation conversation{{{Role::user, "Hello"}}};
    auto prompt = chat.render(conversation);
    auto reference = common_chat_templates_init(model.get(), "");
    common_chat_templates_inputs input;
    input.messages.push_back({"user", "Hello"});
    input.reasoning_format = COMMON_REASONING_FORMAT_AUTO;
    auto upstream = common_chat_templates_apply(reference.get(), input);
    check(prompt.text == upstream.prompt.str() &&
          tokenize_marked(*vocab, prompt.text, prompt.input) == common_tokenize(vocab, upstream.prompt.str(), true, true),
          "Template-to-token reference mismatch");
    if (!bos && !eos) {
        transformed_tokens(vocab);
        // Change only this in-memory vocabulary model. Exercise native template
        // precedence independently of the authorized fixture's metadata.
        auto &metadata = model->gguf_kv;
        metadata["tokenizer.chat_template.tool_use"] = "{{ messages[0].content }}|named";
        for (const char *source : {"{{ messages[0].content }}|default", "chatml", ""}) {
            metadata["tokenizer.chat_template"] = source;
            auto selected = common_chat_templates_init(model.get(), "");
            check(ChatTemplate(*model).render(conversation).text ==
                  common_chat_templates_apply(selected.get(), input).prompt.str(),
                  "Embedded template precedence differs from native application");
        }
    }
    std::cout << "vocab-only BOS " << bos << " EOS " << eos << " token IDs verified\n";
}
}

void check_native_chat(const std::filesystem::path &path) {
    check_stops();
    for (bool bos : {false,true}) for (bool eos : {false,true}) check_vocab(path,bos,eos);
}

namespace {
void check_materialized_tokens(const llama_vocab *v) {
    const auto eos = llama_vocab_eos(v);
    const auto marker = common_token_to_piece(v, eos, true);
    auto render = [](const std::string &expr, const std::string &input) {
        return ChatTemplate("{% set s=messages[0].content %}" + expr).render({{{Role::user, input}}});
    };
    const auto json = "{\"" + marker + "\": 1}";
    for (auto expr : {"{{ {s:1} | tojson }}", "{{ dict(**{s:1}) | tojson }}",
                      "{{ dict(namespace(**dict(**{s:1}))) | tojson }}"}) {
        auto p = render(expr, marker);
        auto ids = tokenize_marked(*v, p.text, p.input);
        check(p.text == json && ids == common_tokenize(v, json, true, false), "Dictionary key gained control ID");
        std::cout << expr << " IDs " << common_json(ids).dump() << "\n";
    }
    for (auto expr : {"{{ strftime_now(s) }}", "{% macro f(value) %}{{ value }}{% endmacro %}{{ f(**{'value':s}) }}",
                      "{{ dict(**{s:s})[s] }}", "{{ [s] | join('') }}",
                      "{{ [{}[s]] | string }}", "{{ [s.upper] | string }}"}) {
        auto p = render(expr, marker);
        check(p.text.find(marker) != p.text.npos && tokenize_marked(*v, p.text, p.input) ==
              common_tokenize(v, p.text, true, false), "Materialized message spelling gained control ID");
    }
    // Template-owned EOS is a native token boundary. Compare both ordinary runs
    // independently with native literal tokenization, adding the fixture's edges once.
    auto mixed = [&](const std::string &expr, const std::string &input, const std::string &before, const std::string &after) {
        auto p = render(expr, input);
        auto expected = common_tokenize(v, before, false, false);
        if (llama_vocab_get_add_bos(v)) expected.insert(expected.begin(), llama_vocab_bos(v));
        expected.push_back(eos);
        auto tail = common_tokenize(v, after, false, false);
        expected.insert(expected.end(), tail.begin(), tail.end());
        if (llama_vocab_get_add_eos(v)) expected.push_back(eos);
        check(p.text == before + marker + after && tokenize_marked(*v, p.text, p.input) == expected,
              "Mixed-origin keyword or format token IDs differed");
    };
    mixed("{{ dict(**dict(**{s ~ '" + marker + "':s}))|tojson }}", marker,
          "{\"" + marker, "\": \"" + marker + "\"}");
    mixed("{{ strftime_now(s ~ '" + marker + "') }}", marker + "%%", marker + "%", "");
    mixed("{{ (s ~ '" + marker + "').replace(s,'unused',0) }}", marker, marker, "");
    mixed("{{ (s ~ '" + marker + "').replace(s,'" + marker + "') }}", marker, marker, "");
    for (auto expr : {"{{ dict(**{('a' ~ s):1}).keys()[0] | capitalize }}",
                      "{{ ('a' ~ s).replace('a','b',0) | capitalize }}",
                      "{{ ('a' ~ s).replace('a','a') | capitalize }}"}) {
        auto p = render(expr, "BC");
        check(p.text == "Abc" && tokenize_marked(*v, p.text, p.input) == common_tokenize(v,"Abc",true,false),
              "A no-op or spread changed logical casing");
    }
    auto merge = render("{{ strftime_now('H' ~ s) }}", "ello");
    check(merge.text == "Hello" && tokenize_marked(*v, merge.text, merge.input) == common_tokenize(v,"Hello",true,false),
          "Date format split an ordinary BPE merge");
    auto date = render("{{ strftime_now(s ~ 'Y') }}", marker + "%");
    check(date.text.starts_with(marker) && date.text.size() == marker.size() + 4 &&
          date.text.find_first_not_of("0123456789", marker.size()) == date.text.npos &&
          date.input == InputSpans{{0,marker.size()}} &&
          tokenize_marked(*v, date.text, date.input) == common_tokenize(v,date.text,true,false),
          "A split date directive lost literal origin or tagged a generated year");
}

void check_terminal_turns(const llama_vocab *v, const ChatTemplate &chat, bool alternate) {
    Conversation c{{{Role::user,"Hello"}}};
    c.thinking = true;
    struct Case { std::string raw; bool special = false; bool replayable = true; };
    std::vector<Case> cases{{"Use <"}, {"Use <x"}, {"why</thX"}, {"hello"}, {"why</think>Hello"}};
    std::string closer = "</think>";
    for (size_t n = 1; n < closer.size(); ++n) cases.push_back({"why" + closer.substr(0,n)});
    const auto format = chat.render(c).native.format;
    const std::string open = "<|channel>thought\nwhy";
    const std::string closed = open + "<channel|>";
    const std::string structured = format == COMMON_CHAT_FORMAT_PEG_GEMMA4
        ? closed + "Hello" : "why</think>\n\nHello";
    cases.push_back({structured, true});
    if (format == COMMON_CHAT_FORMAT_PEG_GEMMA4) {
        cases.push_back({open, true});
        cases.push_back({closed, true});
        cases.push_back({"<|channel>th", true, false});
        cases.push_back({"hello<channel|>discarded", true, false});
    }
    for (const auto &[raw, special, replayable] : cases) {
        auto ids = common_tokenize(v, raw, false, special);
        common_chat_input input;
        for (auto id : ids) input.append(common_token_to_piece(v,id,true),id);
        auto ref = chat.render(c);
        common_chat_parser_params parser(ref.native);
        parser.parser = ref.native.parser;
        parser.generation_prompt = common_chat_input_tokenize(v, ref.native.generation_prompt);
        auto native = common_chat_parse(input, false, parser);
        if (raw == open || raw == closed)
            check(native.reasoning_content == "why" && native.content.empty(), "Expected reasoning with empty answer");
        if (raw == structured && (native.reasoning_content != "why" || native.content != (alternate ? "\n\nHello" : "Hello")))
            throw std::runtime_error(std::string(alternate ? "Ling" : "Embedded") + " native transition " +
                common_json(ids).dump() + " " + common_json(native.reasoning_content).dump() + " " +
                common_json(native.content).dump());
        if (alternate && raw != structured && raw != "why</think>Hello") check(native.reasoning_content == raw,
            "Ling control failed to retain literal reasoning");
        Message expected{Role::assistant, native.content};
        if (!native.reasoning_content.empty()) expected.reasoning = native.reasoning_content;
        auto next = [&](const Message &assistant) {
            auto history = c;
            history.messages.push_back(assistant);
            history.messages.push_back({Role::user,"Continue."});
            return chat.render(history).text;
        };
        for (bool partial : {true,false}) {
            auto p = chat.render(c);
            NativeOutput stream(p.native, v);
            auto emit = [](Event) { return true; };
            for (auto id : ids) stream.feed(common_token_to_piece(v,id,true),id,emit);
            auto out = stream.finish(partial,emit);
            if (out.bytes != raw || out.tokens != ids || !out.bytes_complete || out.partial != partial ||
                out.replayable != replayable || out.parse_error.empty() != replayable ||
                out.assistant.content != expected.content || out.assistant.reasoning != expected.reasoning ||
                (replayable && next(out.assistant) != next(expected)))
                throw std::runtime_error("Terminal fields or next prompt differed for " + raw +
                    (alternate ? " (Ling) " : " (embedded) ") + out.parse_error);
        }
    }
}
}

// Runs with each fixture's actual automatic vocabulary boundaries.
void check_fixture_fidelity(const std::filesystem::path &path, const std::filesystem::path &ling_path) {
    ModelFiles files(path);
    auto file = files.open();
    auto params = llama_model_default_params();
    params.vocab_only = true;
    params.n_gpu_layers = 0;
    std::unique_ptr<llama_model, decltype(&llama_model_free)> model(
        llama_model_load_from_file_ptr(file.get(), params), llama_model_free);
    check(model != nullptr, "Fixture vocabulary load failed");
    const auto *v = llama_model_get_vocab(model.get());
    check_materialized_tokens(v);
    check_terminal_turns(v, ChatTemplate(*model), false);

    std::ifstream source(ling_path, std::ios::binary);
    check(source.good(), "Missing Ling verification template");
    model->gguf_kv["tokenizer.chat_template"] = std::string(std::istreambuf_iterator<char>(source), {});
    check_terminal_turns(v, ChatTemplate(*model), true);
    std::cout << "Mixed prompt IDs, native delimiters and subsequent prompts passed\n";
}
