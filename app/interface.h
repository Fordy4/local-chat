#pragma once
#include "chat.h"
#include "imgui.h"
#include <array>
#include <string_view>
#include <unordered_map>

namespace ui {
struct App : Chat {
    struct Selection {
        ImGuiID owner = 0;
        size_t anchor = 0, caret = 0;
        std::string prefix; // Readable bytes through the far endpoint on the previous frame.
        int frame = 0;
    } selection;
    struct MessageSize {
        float width = 0, font_size = 0, height = 0;
        std::string source;
    };
    std::unordered_map<ImGuiID,MessageSize> message_sizes;
    int viewed_chat = 0;
    bool jump_to_latest = false;
    bool advanced = false;
    int editing = 0;
    std::array<char,512> name{};
    ImFont* secondary = nullptr;
    ImFont *bold = nullptr, *italic = nullptr, *mono = nullptr;
    void* window = nullptr;
    bool browse_requested = false;
    Preferences edit_settings;
    int edit_timeout = 5;
    bool edit_restore = false;
    std::string settings_error;
    void load_fonts();
    void draw();
};
void markdown(App& app, const char* channel, std::string_view source, float width, bool user = false);
void settings(App& app);
Path browse(App& app);
void set_style(float dpi);
int resize_string(ImGuiInputTextCallbackData* data);
} // namespace ui
