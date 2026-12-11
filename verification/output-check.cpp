#include "native-output.h"
#include "chat-peg-parser.h"
#include <chrono>
#include <fstream>
#include <iostream>
#include <iterator>
#include <thread>

using namespace local_chat;
using namespace local_chat::detail;
namespace {
void check(bool ok, const char *message) {
    if (!ok) throw std::runtime_error(message);
}
void unicode(const ChatTemplate &chat) {
    for (bool partial : {false, true}) {
        auto verify = [&](const std::string &suffix, const char *error) {
            auto p = chat.render({{{Role::user, "Hello"}}});
            NativeOutput output(p.native, nullptr);
            auto emit = [](Event) { return true; };
            output.feed("ok", 6, emit);
            std::vector<int32_t> ids{6};
            for (char c : suffix) {
                ids.push_back(static_cast<int32_t>(ids.size()) + 6);
                output.feed(std::string(1, c), ids.back(), emit);
            }
            auto r = output.finish(partial, emit);
            if (r.bytes != "ok" + suffix || r.tokens != ids || !r.bytes_complete ||
                r.partial != partial || r.replayable != !error) {
                throw std::runtime_error("Unicode replay or raw identity mismatch, suffix bytes " +
                    std::to_string(suffix.size()) + ", partial " + std::to_string(partial) + ", " + r.parse_error);
            }
            if (error) check(r.parse_error.find(error) != std::string::npos, "Incorrect byte diagnostic");
            else check(r.assistant.reasoning == r.bytes, "Valid structured reasoning bytes differ");
        };
        for (const std::string scalar : {"¢", "€", "🧠"}) {
            for (size_t n = 1; n < scalar.size(); ++n) verify(scalar.substr(0, n), "incomplete");
            verify(scalar, nullptr);
        }
        verify("\xff", "malformed");
        verify("\xe2\x28\xa1", "malformed");
        verify("\xed\xa0\x80", "malformed");
    }
}
}
int main(int argc, char **argv) try {
    if (argc != 2) return 1;
    std::ifstream file(argv[1], std::ios::binary);
    if (!file) throw std::runtime_error("Missing template");
    ChatTemplate chat({std::istreambuf_iterator<char>(file), {}}, "", "");
    unicode(chat);
    // A longer prefix selects a different PEG alternative. The definitive
    // parse must retract the previously published answer, even if it is empty.
    for (bool partial : {false, true}) {
        common_chat_params revised;
        revised.parser = build_chat_peg_parser([](common_chat_peg_builder &p) {
            return (p.content(p.literal("AB")) + p.end()) | (p.literal("AB!") + p.end());
        });
        NativeOutput parser(revised, nullptr);
        std::string channel;
        bool replaced = false;
        auto publish = [&](Event e) {
            if (e.replace_text) { channel.clear(); replaced = true; }
            channel += e.text;
            return true;
        };
        parser.feed("AB", 1, publish);
        check(channel == "AB", "Initial PEG alternative did not publish");
        std::this_thread::sleep_for(std::chrono::milliseconds(45));
        parser.feed("!", 2, publish);
        check(replaced && channel.empty(), "Due empty revision was suppressed");
        auto r = parser.finish(partial, publish);
        check(replaced && channel.empty() && r.assistant.content.empty() && r.bytes == "AB!" &&
              r.replayable, "Definitive PEG correction was lost");
    }
    {
        common_chat_params p;
        p.parser = build_chat_peg_parser([](common_chat_peg_builder &b) {
            return (b.content(b.literal("AB")) + b.end()) |
                   (b.literal("AB!") + b.literal("CD") + b.end());
        });
        NativeOutput stream(p, nullptr);
        std::vector<Event> events;
        auto emit = [&](Event e) { events.push_back(std::move(e)); return true; };
        stream.feed("AB", 1, emit);
        std::this_thread::sleep_for(std::chrono::milliseconds(45));
        stream.feed("!", 2, emit);
        check(events.size() == 1 && events.front().text == "AB", "Transient empty AST cleared the display");
        std::this_thread::sleep_for(std::chrono::milliseconds(45));
        stream.feed("CD", 3, emit);
        check(events.size() == 2 && events.back().replace_text && events.back().text.empty(),
              "Completed empty alternative did not clear the display");
        check(stream.finish(false, emit).replayable && events.size() == 2, "Redundant terminal retraction");
    }
    {
        common_chat_params p;
        p.parser = build_chat_peg_parser([](common_chat_peg_builder &b) {
            return (b.reasoning(b.literal("A")) + b.content(b.literal("B")) + b.end()) |
                   (b.reasoning(b.literal("AB!")) + b.end());
        });
        NativeOutput stream(p, nullptr);
        std::vector<Event> events;
        auto emit = [&](Event e) { events.push_back(std::move(e)); return true; };
        stream.feed("AB", 1, emit);
        std::this_thread::sleep_for(std::chrono::milliseconds(45));
        stream.feed("!", 2, emit);
        check(events.size() == 4 && events[2].type == EventType::reasoning && !events[2].replace_text &&
              events[2].text == "B!" && events[3].type == EventType::answer && events[3].replace_text &&
              events[3].text.empty(), "Reasoning append and answer retraction order differed");
        auto r = stream.finish(true, emit);
        check(events.size() == 4 && r.partial && r.replayable && r.assistant.reasoning == "AB!" &&
              r.assistant.content.empty(), "Interrupted channel reconciliation differed");
    }
    for (bool partial : {true, false}) {
        {
            common_chat_params p;
            p.parser = build_chat_peg_parser([](common_chat_peg_builder &b) {
                return (b.reasoning(b.literal("A")) + b.literal("BX")) | (b.content(b.literal("AB")) + b.end());
            });
            NativeOutput stream(p, nullptr);
            auto emit = [](Event) { return true; };
            stream.feed("AB", 1, emit);
            auto r = stream.finish(partial, emit);
            check(!r.replayable && !r.parse_error.empty() && r.bytes == "AB" &&
                  r.assistant.reasoning == "A" && r.assistant.content.empty(),
                  "A strict match changed the interpretation of a pending delimiter");
        }
        {
            // Only strict parsing enters the second branch and hits the native recursion limit.
            const std::string input(80, 'A');
            common_chat_params p;
            p.parser = build_chat_peg_parser([&](common_chat_peg_builder &b) {
                auto nested = b.rule("nested", b.literal("A") + b.optional(b.ref("nested")));
                return b.reasoning(b.literal(input + "!")) | nested;
            });
            common_peg_parse_context ctx(input, {}, COMMON_PEG_PARSE_FLAG_COMPLETE);
            try {
                p.parser.parse(ctx);
                throw std::runtime_error("Expected strict corroboration to reach the native recursion limit");
            } catch (const common_peg_recursion_error &) {}
            NativeOutput stream(p, nullptr);
            auto emit = [](Event) { return true; };
            stream.feed(input, 1, emit);
            auto r = stream.finish(partial, emit);
            check(!r.replayable && !r.parse_error.empty() && r.bytes == input && r.tokens == std::vector<int32_t>{1} &&
                  r.assistant.reasoning == input && r.assistant.content.empty(),
                  "A corroboration error lost the native terminal fields");
        }
        for (bool prefilled : {false, true}) {
            common_chat_params ambiguous;
            ambiguous.generation_prompt = prefilled ? "X" : "";
            ambiguous.parser = build_chat_peg_parser([&](common_chat_peg_builder &b) {
                auto branches = b.content(b.literal("ABC")) | (b.reasoning(b.literal("AB")) + b.end());
                return prefilled ? b.reasoning(b.literal("X")) + branches : branches;
            });
            NativeOutput choices(ambiguous, nullptr);
            auto sink = [](Event) { return true; };
            choices.feed("AB", 10, sink);
            auto uncertain = choices.finish(partial, sink);
            check(!uncertain.replayable && !uncertain.parse_error.empty() && uncertain.assistant.content == "AB" &&
                  uncertain.bytes == "AB", "Competing terminal interpretations were certified");
        }
        for (bool trailing : {true, false}) {
            common_chat_params p;
            p.parser = build_chat_peg_parser([&](common_chat_peg_builder &b) {
                auto head = b.content(b.literal("AB"));
                return trailing ? head : head + b.literal("CD") + b.end();
            });
            NativeOutput stream(p, nullptr);
            auto emit = [](Event) { return true; };
            stream.feed("AB", 1, emit);
            stream.feed(trailing ? "extra" : "C", 2, emit);
            auto r = stream.finish(partial,emit);
            check(!r.replayable && !r.parse_error.empty() && r.tokens == std::vector<int32_t>{1,2} &&
                  r.bytes == (trailing ? "ABextra" : "ABC") && (!partial || r.assistant.content == "AB"),
                  "Partial capture or unconsumed suffix certified as structured history");
        }
    }
    for (int n : {512, 1024, 2048, 4096, 8192}) {
        auto prompt = chat.render({{{Role::user, "Hello"}}});
        NativeOutput output(prompt.native, nullptr);
        size_t publications = 0, visible = 0;
        auto emit = [&](Event e) {
            ++publications;
            visible = (e.replace_text ? 0 : visible) + e.text.size();
            return true;
        };
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < n; ++i) {
            output.feed("word ", 19, emit);
            if (!i) check(visible == 5, "First piece was not published");
        }
        auto r = output.finish(true, emit);
        const auto seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        check(r.replayable && visible == size_t(n * 5) && r.bytes.size() == visible &&
              r.assistant.reasoning == r.bytes && r.tokens.size() == size_t(n) && publications < size_t(n),
              "Coalesced publication or terminal parse mismatch");
        std::cout << n << " five-byte pieces, " << seconds << " seconds, publications " << publications << "\n";
    }
    common_chat_params plain;
    plain.additional_stops = {"STOP"};
    NativeOutput stream(plain, nullptr);
    std::string display;
    auto emit = [&](Event e) { if (e.replace_text) display.clear(); display += e.text; return true; };
    stream.feed("a", 1, emit);
    std::this_thread::sleep_for(std::chrono::milliseconds(45));
    stream.feed("bST", 2, emit);
    check(display == "ab", "Slow-decoder publication or stop prefix mismatch");
    check(stream.feed("OPignored\xff", 3, emit), "Stop delayed by coalescing");
    auto r = stream.finish(false, emit);
    check(display == "ab" && r.replayable && r.assistant.content == "ab" && r.bytes.ends_with("ignored\xff"),
          "Bytes after stop contaminated replay or were lost");
    std::cout << "complete and partial Unicode, timed publication and immediate stops passed\n";
    return 0;
} catch (const std::exception &e) { std::cerr << e.what() << "\n"; return 1; }
