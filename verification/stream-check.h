#pragma once
#include <windows.h>
#include <stdexcept>
#include <string>
#include <string_view>

// Only complete UTF-8 scalars and confirmed non-delimiter text reach either channel.
class streamed_text {
    std::string bytes;
    std::string prefix;
    bool in_reasoning;
    void route(std::string_view scalar) {
        prefix += scalar;
        std::string_view marker = in_reasoning ? "</think>" : "<think>";
        while (!prefix.empty() && !marker.starts_with(prefix)) {
            auto & out = in_reasoning ? reasoning : answer;
            if (prefix.front() != '<') {
                // A mismatch can include another '<' that begins the real delimiter.
                const auto next = prefix.find('<');
                out.append(prefix, 0, next);
                prefix.erase(0, next);
            } else {
                out += '<';
                prefix.erase(0, 1);
            }
        }
        if (prefix == marker) {
            in_reasoning = !in_reasoning;
            prefix.clear();
        }
    }
public:
    explicit streamed_text(bool thinking = false) : in_reasoning(thinking) {}
    std::string reasoning, answer;
    void feed(std::string_view piece) {
        bytes += piece;
        size_t offset = 0;
        while (offset < bytes.size()) {
            const unsigned char lead = bytes[offset];
            const int n = lead < 0x80 ? 1 : lead >= 0xc2 && lead <= 0xdf ? 2 :
                          lead >= 0xe0 && lead <= 0xef ? 3 : lead >= 0xf0 && lead <= 0xf4 ? 4 : 0;
            if (n == 0) throw std::runtime_error("invalid UTF-8 lead");
            if (bytes.size() - offset < static_cast<size_t>(n)) break;
            wchar_t scratch[2];
            if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data() + offset, n, scratch, 2))
                throw std::runtime_error("invalid UTF-8 sequence");
            route(std::string_view(bytes).substr(offset, n));
            offset += n;
        }
        bytes.erase(0, offset);
    }
    void finish(bool truncated) {
        if (!bytes.empty() && !truncated) throw std::runtime_error("incomplete UTF-8 at EOG");
        // A token cap or stop can bisect a scalar. Keep the last complete prefix.
        bytes.clear();
        (in_reasoning ? reasoning : answer) += prefix;
        prefix.clear();
    }
};

inline void check_stream() {
    const std::string input = "é<<think>🧠漢</think>✓</thi";
    for (size_t cut = 0; cut <= input.size(); ++cut) {
        streamed_text stream;
        stream.feed(std::string_view(input).substr(0, cut));
        stream.feed(std::string_view(input).substr(cut));
        stream.finish(false);
        if (stream.reasoning != "🧠漢" || stream.answer != "é<✓</thi")
            throw std::runtime_error("stream split mismatch");
    }
    streamed_text split(true);
    for (char c : std::string("β</think>答")) split.feed(std::string_view(&c, 1));
    if (split.reasoning != "β" || split.answer != "答") throw std::runtime_error("stream did not update incrementally");
    split.feed("\xf0\x9f");
    split.finish(true);
    if (split.reasoning != "β" || split.answer != "答") throw std::runtime_error("fragmented stream mismatch");
    try {
        streamed_text bad;
        bad.feed("\xed\xa0\x80");
    } catch (const std::runtime_error &) { return; }
    throw std::runtime_error("malformed UTF-8 accepted");
}

