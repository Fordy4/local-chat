#pragma once

#include "jinja/string.h"
#include "render-limits.h"
#include <algorithm>
#include <sstream>
#include <string_view>

namespace local_chat::detail::marked {

inline void append(jinja::string &out, uint32_t mark, std::string_view bytes) {
    if (bytes.empty()) return;
    const bool new_part = out.parts.empty() || out.parts.back().mark != mark;
    RenderScope::checkpoint(bytes.size() + (new_part ? sizeof(jinja::string_part) : 0));
    if (new_part) out.parts.push_back({mark, std::string(bytes), !out.parts.empty()});
    else out.parts.back().val.append(bytes);
}

inline void append(jinja::string &out, const jinja::string &text) {
    for (const auto &part : text.parts) append(out, part.mark, part.val);
}

// Keep the native serializer and its escaping/number formatting. Flush
// adjacent bytes from its stream whenever the origin changes.
struct Writer {
    std::ostringstream stream;
    jinja::string text;

    void flush(uint32_t mark = 0) {
        if (stream.view().empty()) return;
        append(text, mark, stream.view());
        stream.str(std::string{});
    }
    void write(const jinja::string &value) {
        flush();
        append(text, value);
    }
};

// Split, slice and replace visit byte ranges in order (or reverse order).
// Keep the current part so repeated small ranges need only one traversal.
class Cursor {
    const jinja::string &source_;
    size_t index_ = 0, offset_ = 0;
public:
    explicit Cursor(const jinja::string &source) : source_(source) {}
    void copy(jinja::string &out, size_t pos, size_t count) {
        while (count) {
            while (pos < offset_) offset_ -= source_.parts.at(--index_).val.size();
            const auto &part = source_.parts.at(index_);
            const size_t begin = pos - offset_;
            if (begin >= part.val.size()) {
                offset_ += part.val.size();
                ++index_;
                continue;
            }
            const size_t take = std::min(count, part.val.size() - begin);
            append(out, part.mark, std::string_view(part.val).substr(begin, take));
            pos += take;
            count -= take;
        }
    }
    jinja::string range(size_t pos, size_t count) {
        jinja::string out;
        copy(out, pos, count);
        return out;
    }
};

inline jinja::string replace(const jinja::string &input, const jinja::string &search,
                             const jinja::string &replacement, int64_t count) {
    auto unchanged = [&] {
        jinja::string out;
        append(out, input); // upstream replace returns one logical string even on a no-op
        return out;
    };
    if (!count || search.equals(replacement)) return unchanged();
    const std::string needle = search.str();
    const std::string flat = input.str();

    size_t matches = 0;
    if (needle.empty()) {
        if (flat.size() == SIZE_MAX) throw std::length_error("Replacement size overflow");
        matches = flat.size() + 1;
    } else {
        for (size_t pos = flat.find(needle); pos != flat.npos; pos = flat.find(needle, pos + needle.size())) {
            RenderScope::checkpoint();
            ++matches;
        }
    }
    if (!matches) return unchanged();
    const size_t insert_size = replacement.length();
    // Matches are disjoint, so removed bytes cannot exceed flat.size().
    const size_t kept = flat.size() - matches * needle.size();
    if (kept > render_byte_limit || insert_size > (render_byte_limit - kept) / matches)
        throw std::length_error("Chat replacement exceeds byte limit");
    RenderScope::checkpoint(kept + matches * insert_size);

    jinja::string out;
    Cursor cursor(input);
    size_t begin = 0;
    for (size_t i = 0; i < matches; ++i) {
        RenderScope::checkpoint();
        const auto pos = needle.empty() ? i : flat.find(needle, begin);
        cursor.copy(out, begin, pos - begin);
        append(out, replacement);
        begin = pos + needle.size();
    }
    cursor.copy(out, begin, flat.size() - begin);
    return out;
}
} // namespace local_chat::detail::marked
