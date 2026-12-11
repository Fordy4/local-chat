#pragma once
#include "session.h"
#include <windows.h>
#include <string_view>

namespace local_chat::detail {
// Keeps only an incomplete UTF-8 scalar between presentation updates.
class TextStream {
    std::string pending_;
public:
    std::string feed(std::string_view fragment) {
        std::string bytes = std::move(pending_);
        pending_.clear();
        bytes += fragment;
        std::string text;
        for (size_t pos = 0; pos < bytes.size();) {
            const unsigned char lead = bytes[pos];
            const int width = lead < 0x80 ? 1 : lead >= 0xc2 && lead <= 0xdf ? 2 :
                lead >= 0xe0 && lead <= 0xef ? 3 : lead >= 0xf0 && lead <= 0xf4 ? 4 : 0;
            const auto remaining = bytes.size() - pos;
            if (width && remaining < static_cast<size_t>(width)) {
                bool prefix = true;
                for (size_t i = 1; i < remaining; ++i)
                    prefix = prefix && (static_cast<unsigned char>(bytes[pos + i]) & 0xc0) == 0x80;
                if (prefix) { pending_ = bytes.substr(pos); break; }
            }
            if (lead && width && remaining >= static_cast<size_t>(width) &&
                MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data() + pos, width, nullptr, 0)) {
                text.append(bytes, pos, width);
                pos += width;
            } else {
                text += "\xef\xbf\xbd";
                ++pos;
            }
        }
        return text;
    }

    std::string finish(bool partial) {
        const bool replace = !partial && !pending_.empty();
        pending_.clear();
        return replace ? "\xef\xbf\xbd" : "";
    }
};
}
