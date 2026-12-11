#pragma once
#include "chat-template.h"
#include "native-parse.h"
#include "render-limits.h"
#include "text-stream.h"
#include <algorithm>
#include <chrono>

namespace local_chat::detail {

// The PEG parser receives actual token identities at piece starts. Accumulate raw
// bytes before trimming stops or producing UTF-8 suitable for the UI.
class NativeOutput {
    common_chat_parser_params parser_;
    std::vector<std::string> stops_;
    common_chat_input raw_;
    std::vector<llama_token> ids_;
    common_chat_msg previous_;
    TextStream answer_, reasoning_;
    size_t visible_ = 0;
    size_t last_parsed_ = 0;
    std::chrono::steady_clock::time_point last_parse_time_{};
    bool stopped_ = false;
    bool bytes_complete_ = true;

    common_chat_msg read(bool partial, NativeParseStatus &status) const {
        if (visible_ == raw_.size())
            return common_chat_peg_parse_with_status(parser_.parser, raw_, partial, parser_, &status);
        return common_chat_peg_parse_with_status(parser_.parser, raw_.substr(0, visible_), partial, parser_, &status);
    }

    void publish(common_chat_msg current, const auto &emit) {
        if (!current.tool_calls.empty()) {
            current = {};
            current.content = raw_.text.substr(0, visible_);
        }
        auto channel = [&](TextStream &stream, EventType type, const std::string &last, const std::string &next) {
            const bool replace = !next.starts_with(last);
            if (replace) stream = {};
            auto text = stream.feed(replace ? std::string_view(next) : std::string_view(next).substr(last.size()));
            if (!text.empty() || replace) {
                Event event{type, 0, std::move(text)};
                event.replace_text = replace;
                emit(std::move(event));
            }
        };
        channel(reasoning_, EventType::reasoning, previous_.reasoning_content, current.reasoning_content);
        channel(answer_, EventType::answer, previous_.content, current.content);
        previous_ = std::move(current);
    }

    void provisional(const auto &emit) {
        NativeParseStatus status;
        common_chat_msg current;
        try { current = read(true, status); }
        catch (const std::bad_alloc &) { throw; }
        catch (const std::exception &) { return; }
        if (!current.empty() || status.matched) publish(std::move(current), emit);
    }

    bool faithful(const common_chat_msg &terminal, const NativeParseStatus &status) const {
        if (!status.needs_more_at_end) return status.matched;
        // After a completed delimiter the next text capture may still be empty.
        // A strict whole-input match can confirm the terminal fields at that boundary.
        NativeParseStatus strict{.strict = true};
        try {
            auto alternative = read(false, strict);
            // A fallback that newly echoes generation prefill into history
            // interprets a different text extent. Shared prefill still allows
            // a genuine conflict in the interpretation of sampled bytes.
            if (!strict.matched || (strict.captures_prefill && !status.captures_prefill))
                return status.text_at_end;
            return alternative == terminal;
        } catch (const std::bad_alloc &) { throw; }
        catch (const std::exception &) { return false; }
    }

public:
    NativeOutput(common_chat_params &params, const llama_vocab *vocab)
        : parser_(params), stops_(std::move(params.additional_stops)) {
        parser_.parser = std::move(params.parser);
        if (vocab) parser_.generation_prompt = common_chat_input_tokenize(vocab, params.generation_prompt);
    }

    bool feed(const std::string &piece, llama_token token, const auto &emit) {
        ids_.push_back(token);
        if (piece.size() > render_byte_limit - raw_.size()) {
            bytes_complete_ = false;
            throw std::length_error("Generated chat exceeds the parser byte limit");
        }
        raw_.append(piece, token);
        size_t end = raw_.size();
        size_t stop_at = end;
        // Previously visible bytes cannot be the start of a new stop match.
        for (const auto &stop : stops_) {
            if (stop.empty()) continue;
            auto match = raw_.text.find(stop, visible_);
            if (match != std::string::npos) stop_at = std::min(stop_at, match);
            else {
                const auto max_prefix = std::min(stop.size() - 1, raw_.size() - visible_);
                for (size_t n = max_prefix; n; --n) {
                    if (std::string_view(raw_.text).ends_with(std::string_view(stop).substr(0, n))) {
                        end = std::min(end, raw_.size() - n);
                        break;
                    }
                }
            }
        }
        stopped_ = stop_at < raw_.size();
        visible_ = stopped_ ? stop_at : end;
        // Scan stops on every piece. Amortize full-prefix native PEG parses
        // during bursts, with a wall-clock deadline for slow decoders.
        const auto now = std::chrono::steady_clock::now();
        if (visible_ > last_parsed_ && (last_parsed_ == 0 || stopped_ ||
            visible_ - last_parsed_ >= std::max<size_t>(64, last_parsed_ / 16) ||
            now - last_parse_time_ >= std::chrono::milliseconds(32))) {
            provisional(emit);
            last_parsed_ = visible_;
            last_parse_time_ = std::chrono::steady_clock::now();
        }
        return stopped_;
    }

    GeneratedOutput finish(bool partial, const auto &emit) {
        if (!stopped_) visible_ = raw_.size();
        // Cancellation and token limits end the byte stream just as EOG does.
        // Only the definitive interpretation can certify the next turn.
        NativeParseStatus status;
        std::string parse_error;
        common_chat_msg terminal;
        try {
            terminal = read(false, status);
            if (!faithful(terminal, status)) parse_error = "Native parser could not establish unambiguous history for the complete visible output";
            else if (!terminal.tool_calls.empty()) parse_error = "Structured tool output is available as inert native text";
        } catch (const std::bad_alloc &) { throw; }
        catch (const std::exception &e) {
            parse_error = e.what();
            terminal.content = raw_.text.substr(0, visible_);
            if (partial) {
                // Keep available native presentation even when replay is ambiguous.
                try {
                    NativeParseStatus provisional_status;
                    auto capture = read(true, provisional_status);
                    if (!capture.empty()) terminal = std::move(capture);
                } catch (const std::bad_alloc &) { throw; }
                catch (const std::exception &) {} // raw display fallback
            }
        }
        publish(std::move(terminal), emit);
        for (auto type : {EventType::reasoning, EventType::answer}) {
            auto tail = (type == EventType::reasoning ? reasoning_ : answer_).finish(partial);
            if (!tail.empty()) emit({type, 0, std::move(tail)});
        }
        GeneratedOutput out;
        out.bytes = std::move(raw_.text);
        out.tokens = std::move(ids_);
        out.partial = partial;
        out.assistant.content = std::move(previous_.content);
        if (!previous_.reasoning_content.empty()) out.assistant.reasoning = std::move(previous_.reasoning_content);
        auto valid = [](std::string_view s) {
            return s.empty() || (s.find('\0') == s.npos && MultiByteToWideChar(
                CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), nullptr, 0));
        };
        const auto visible = std::string_view(out.bytes).substr(0, visible_);
        if (!valid(visible)) {
            parse_error = "Visible native output contains NUL or malformed UTF-8";
            // Classify a final incomplete scalar only when the preceding text
            // and the scalar's existing bytes can both be decoded losslessly.
            for (size_t n = 1; n <= std::min<size_t>(3, visible.size()); ++n) {
                const auto tail = visible.substr(visible.size() - n);
                const unsigned char lead = tail.front();
                const size_t width = lead >= 0xf0 && lead <= 0xf4 ? 4 : lead >= 0xe0 && lead <= 0xef ? 3 :
                                     lead >= 0xc2 && lead <= 0xdf ? 2 : 0;
                if (width <= n) continue;
                std::string completed(tail);
                completed.resize(width, static_cast<char>(0x80));
                if (n == 1 && lead == 0xe0) completed[1] = static_cast<char>(0xa0);
                if (n == 1 && lead == 0xf0) completed[1] = static_cast<char>(0x90);
                if (valid(completed) && valid(visible.substr(0, visible.size() - n)))
                    parse_error = "Visible native output ends in incomplete UTF-8";
                break;
            }
        } else if (!valid(out.assistant.content) || (out.assistant.reasoning && !valid(*out.assistant.reasoning)))
            parse_error = "Structured history contains NUL or malformed UTF-8";
        out.parse_error = std::move(parse_error);
        out.bytes_complete = bytes_complete_;
        out.replayable = out.bytes_complete && out.parse_error.empty();
        return out;
    }
};
}
