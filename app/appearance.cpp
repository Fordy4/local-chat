#include "interface.h"

#include <windows.h>
#include <filesystem>
#include <memory>

namespace ui {
namespace {
struct Close { void operator()(void* h) const noexcept { CloseHandle(h); } };
using Handle = std::unique_ptr<void, Close>;

// Hold each ancestor against rename/retarget until the font bytes have been read.
Handle open_local(const std::wstring& path, bool directory) {
    constexpr DWORD reject = FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE |
        FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS | FILE_ATTRIBUTE_DEVICE;
    const DWORD flags = FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OPEN_NO_RECALL |
        (directory ? FILE_FLAG_BACKUP_SEMANTICS : 0);
    auto h = CreateFileW(path.c_str(), directory ? FILE_READ_ATTRIBUTES : GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, flags, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    Handle owner(h);
    FILE_ATTRIBUTE_TAG_INFO info{};
    if (GetFileType(h) != FILE_TYPE_DISK ||
        !GetFileInformationByHandleEx(h, FileAttributeTagInfo, &info, sizeof(info)) ||
        (info.FileAttributes & reject) || bool(info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != directory)
        return {};
    return owner;
}

ImFont* font_file(const wchar_t* filename, bool merge = false) {
    wchar_t windows[MAX_PATH], volume[MAX_PATH];
    const UINT length = GetSystemWindowsDirectoryW(windows, MAX_PATH);
    if (!length || length >= MAX_PATH) return nullptr;
    std::filesystem::path folder(windows);
    const auto root = folder.root_path().native();
    if (root.size() != 3 || root[1] != L':' || GetDriveTypeW(root.c_str()) != DRIVE_FIXED ||
        !GetVolumeNameForVolumeMountPointW(root.c_str(), volume, MAX_PATH) ||
        GetDriveTypeW(volume) != DRIVE_FIXED) return nullptr;
    folder /= L"Fonts";
    std::filesystem::path path(volume);
    std::vector<Handle> parents;
    for (const auto& part : folder.relative_path()) {
        path /= part;
        auto dir = open_local(path.native(), true);
        if (!dir) return nullptr;
        parents.push_back(std::move(dir));
    }
    auto file = open_local((path / filename).native(), false);
    LARGE_INTEGER size{};
    if (!file || !GetFileSizeEx(file.get(), &size) || size.QuadPart <= 0 || size.QuadPart > 40 * 1024 * 1024)
        return nullptr;
    auto data = ImGui::MemAlloc(size.LowPart);
    DWORD read = 0;
    if (!data || !ReadFile(file.get(), data, size.LowPart, &read, nullptr) || read != size.LowPart) {
        ImGui::MemFree(data);
        return nullptr;
    }
    ImFontConfig config;
    config.MergeMode = merge;
    return ImGui::GetIO().Fonts->AddFontFromMemoryTTF(data, static_cast<int>(read), 16, &config);
}
ImVec4 color(unsigned value, float alpha = 1) {
    return {((value >> 16) & 255) / 255.f, ((value >> 8) & 255) / 255.f, (value & 255) / 255.f, alpha};
}
} // namespace

void App::load_fonts() {
    auto primary = font_file(L"seguisb.ttf");
    if (!primary) primary = font_file(L"segoeui.ttf");
    if (!primary) primary = ImGui::GetIO().Fonts->AddFontDefault();
    font_file(L"seguisym.ttf", true);
    font_file(L"msyh.ttc", true);
    font_file(L"seguiemj.ttf", true);
    secondary = font_file(L"segoeui.ttf");
    if (!secondary) secondary = primary;
    bold = font_file(L"segoeuib.ttf");
    italic = font_file(L"segoeuii.ttf");
    mono = font_file(L"consola.ttf");
}

void set_style(float dpi) {
    auto& s = ImGui::GetStyle();
    s = ImGuiStyle{};
    ImGui::StyleColorsDark(&s);
    s.FontSizeBase = 16;
    s.FontScaleMain = 1.20f;
    s.WindowPadding = {18, 16};
    s.FramePadding = {10, 7};
    s.ItemSpacing = {8, 7};
    s.WindowRounding = 12;
    s.PopupRounding = 9;
    s.FrameRounding = 7;
    s.GrabRounding = 6;
    s.ScrollbarSize = 8;
    s.ScrollbarRounding = 4;
    s.WindowBorderSize = s.PopupBorderSize = 1;
    s.ChildBorderSize = 0;
    s.DisabledAlpha = .60f;
    auto& c = s.Colors;
    c[ImGuiCol_Text] = color(0xf5f5f3);
    c[ImGuiCol_TextDisabled] = color(0xa19f9c);
    c[ImGuiCol_WindowBg] = c[ImGuiCol_ChildBg] = color(0x202122);
    c[ImGuiCol_PopupBg] = color(0x292a2b);
    c[ImGuiCol_Border] = c[ImGuiCol_Separator] = color(0x414243);
    c[ImGuiCol_FrameBg] = c[ImGuiCol_Button] = color(0x303132);
    c[ImGuiCol_FrameBgHovered] = c[ImGuiCol_HeaderHovered] = c[ImGuiCol_ButtonHovered] = color(0x393a3b);
    c[ImGuiCol_FrameBgActive] = c[ImGuiCol_HeaderActive] = c[ImGuiCol_ButtonActive] = color(0x454647);
    c[ImGuiCol_Header] = color(0x323334);
    c[ImGuiCol_TitleBg] = c[ImGuiCol_TitleBgActive] = c[ImGuiCol_TitleBgCollapsed] = color(0x292a2b);
    c[ImGuiCol_ScrollbarBg] = color(0x202122, 0);
    c[ImGuiCol_ScrollbarGrab] = color(0x494a4b);
    c[ImGuiCol_NavCursor] = color(0xbebcb7);
    c[ImGuiCol_CheckMark] = color(0xdad9d5);
    c[ImGuiCol_TextSelectedBg] = color(0x707783, .70f);
    c[ImGuiCol_ModalWindowDimBg] = color(0x090a0b, .63f);
    s.ScaleAllSizes(dpi);
    s.FontScaleDpi = dpi;
}
} // namespace ui
