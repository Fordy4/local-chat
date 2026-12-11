#include "model-files.h"

#include "gguf.h"

#include <windows.h>
#include <algorithm>
#include <cwctype>
#include <io.h>
#include <fcntl.h>
#include <stdexcept>

namespace local_chat::detail {
namespace {
using Path = std::filesystem::path;
constexpr DWORD rejected_attributes = FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE |
    FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS | FILE_ATTRIBUTE_DEVICE;

void validate_component(const std::wstring & part) {
    if (part.empty() || part == L"." || part == L".." || part.back() == L' ' || part.back() == L'.' ||
        part.find_first_of(L":*?<>|\"") != std::wstring::npos || part.find(L'\0') != std::wstring::npos)
        throw std::runtime_error("Invalid model path component");
    auto stem = part.substr(0, part.find(L'.'));
    std::transform(stem.begin(), stem.end(), stem.begin(), towupper);
    if (stem == L"CON" || stem == L"PRN" || stem == L"AUX" || stem == L"NUL" ||
        (stem.size() == 4 && (stem.starts_with(L"COM") || stem.starts_with(L"LPT")) &&
         std::wstring_view(L"123456789¹²³").find(stem.back()) != std::wstring_view::npos))
        throw std::runtime_error("Device names cannot be used as model paths");
}


}

void ModelFiles::pin(const Path & path, bool directory) {
    // Once the drive root is resolved, all component opens use its local
    // volume name even if the caller's drive-letter mapping changes.
    const auto rooted = volume_root_ + path.relative_path().native();
    const auto attrs = GetFileAttributesW(rooted.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & rejected_attributes) ||
        bool(attrs & FILE_ATTRIBUTE_DIRECTORY) != directory)
        throw std::runtime_error("Model path is missing, redirected, or offline");
    const HANDLE h = CreateFileW(rooted.c_str(), directory ? FILE_LIST_DIRECTORY : GENERIC_READ,
        FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OPEN_NO_RECALL | (directory ? FILE_FLAG_BACKUP_SEMANTICS : 0), nullptr);
    if (h == INVALID_HANDLE_VALUE) throw std::runtime_error("Cannot lock model path for reading");
    struct HandleCloser { void operator()(void * p) const { CloseHandle(p); } };
    std::unique_ptr<void, HandleCloser> guard(h);
    FILE_ATTRIBUTE_TAG_INFO info{};
    if (GetFileType(h) != FILE_TYPE_DISK ||
        !GetFileInformationByHandleEx(h, FileAttributeTagInfo, &info, sizeof(info)) ||
        (info.FileAttributes & rejected_attributes) ||
        bool(info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != directory)
        throw std::runtime_error("Model path is redirected or offline");
    // Normalized DOS resolution also rejects drive aliases that lead elsewhere.
    wchar_t normalized[MAX_PATH];
    const auto length = GetFinalPathNameByHandleW(h, normalized, MAX_PATH, FILE_NAME_NORMALIZED);
    const auto full = L"\\\\?\\" + path.native();
    if (!length || length >= MAX_PATH ||
        CompareStringOrdinal(normalized, static_cast<int>(length), full.c_str(), -1, TRUE) != CSTR_EQUAL)
        throw std::runtime_error("Model path does not resolve to its validated local name");
    wchar_t volume[MAX_PATH];
    const auto n = GetFinalPathNameByHandleW(h, volume, MAX_PATH, VOLUME_NAME_GUID);
    if (!n || n >= MAX_PATH ||
        CompareStringOrdinal(volume, static_cast<int>(n), rooted.c_str(), -1, TRUE) != CSTR_EQUAL)
        throw std::runtime_error("Could not establish opened local volume and component identity");
    handles_.push_back(guard.get());
    guard.release();
}

ModelFiles::ModelFiles(const Path & path) {
    try {
        const auto &native = path.native();
        if (native.size() < 8 || native.size() > MAX_PATH - 5 ||
            !((native[0] >= L'A' && native[0] <= L'Z') || (native[0] >= L'a' && native[0] <= L'z')) ||
            native[1] != L':' || (native[2] != L'\\' && native[2] != L'/'))
            throw std::runtime_error("Select an absolute local GGUF path");
        Path normalized(path);
        normalized.make_preferred();
        auto extension = normalized.extension().native();
        std::transform(extension.begin(), extension.end(), extension.begin(), towlower);
        if (extension != L".gguf" || GetDriveTypeW(normalized.root_path().c_str()) != DRIVE_FIXED)
            throw std::runtime_error("Select a GGUF file on a fixed local drive");

        wchar_t root[MAX_PATH];
        if (!GetVolumeNameForVolumeMountPointW(normalized.root_path().c_str(), root, MAX_PATH) ||
            !std::wstring_view(root).starts_with(L"\\\\?\\Volume{") || GetDriveTypeW(root) != DRIVE_FIXED)
            throw std::runtime_error("Cannot establish a fixed local drive root");
        volume_root_ = root;

        for (const auto & part : normalized.relative_path()) validate_component(part.native());
        auto directory = normalized.root_path();
        for (const auto & part : normalized.parent_path().relative_path()) {
            directory /= part;
            pin(directory, true);
        }
        pin(normalized, false);

        auto file = open();
        std::unique_ptr<gguf_context, decltype(&gguf_free)> meta(
            gguf_init_from_file_ptr(file.get(), {true, nullptr}), gguf_free);
        if (!meta) throw std::runtime_error("Invalid GGUF metadata");
        const auto key = gguf_find_key(meta.get(), "split.count");
        const auto index = gguf_find_key(meta.get(), "split.no");
        if ((key >= 0 && (gguf_get_kv_type(meta.get(), key) != GGUF_TYPE_UINT16 ||
                          gguf_get_val_u16(meta.get(), key) != 1)) ||
            (index >= 0 && (gguf_get_kv_type(meta.get(), index) != GGUF_TYPE_UINT16 ||
                            gguf_get_val_u16(meta.get(), index) != 0)))
            throw std::runtime_error("Split GGUF loading is unsupported");
    } catch (...) {
        for (auto h : handles_) CloseHandle(h);
        throw;
    }
}

ModelFiles::~ModelFiles() {
    for (auto h : handles_) CloseHandle(h);
}

File ModelFiles::open() const {
    HANDLE independent = ReOpenFile(handles_.back(), GENERIC_READ, FILE_SHARE_READ, 0);
    if (independent == INVALID_HANDLE_VALUE) throw std::runtime_error("Cannot reopen validated file object");
    int fd = _open_osfhandle(reinterpret_cast<intptr_t>(independent), _O_RDONLY | _O_BINARY);
    if (fd < 0) {
        CloseHandle(independent);
        throw std::runtime_error("Cannot adopt model file handle");
    }
    File result(_fdopen(fd, "rb"), std::fclose);
    if (!result) {
        _close(fd);
        throw std::runtime_error("Cannot create native model stream");
    }
    return result;
}

} // namespace local_chat::detail
