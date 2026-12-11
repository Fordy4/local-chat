#pragma once
#include "chat.h"
#include <windows.h>
#include <shlobj.h>
#include <stdexcept>
#include <cwctype>

namespace ui {
inline bool drive_path(const Path& path) {
    const auto& s = path.native();
    return s.size() >= 3 && ((s[0] >= L'A' && s[0] <= L'Z') || (s[0] >= L'a' && s[0] <= L'z')) &&
        s[1] == L':' && s[2] == L'\\';
}
inline bool volume_for(const Path& root, wchar_t (&volume)[MAX_PATH]) {
    wchar_t device[1024]{};
    return QueryDosDeviceW(root.root_name().c_str(),device,1024) &&
        std::wstring_view(device).starts_with(L"\\Device\\HarddiskVolume") &&
        GetVolumeNameForVolumeMountPointW(root.c_str(),volume,MAX_PATH) &&
        std::wstring_view(volume).starts_with(L"\\\\?\\Volume{") && GetDriveTypeW(volume) == DRIVE_FIXED;
}

class DataDirectory {
    struct Close { void operator()(void* h) const { CloseHandle(h); } };
    std::vector<std::unique_ptr<void,Close>> pins;

    uint64_t pin(const Path& p, bool directory, bool owner = false) {
        DWORD flags = FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OPEN_NO_RECALL;
        if (directory) flags |= FILE_FLAG_BACKUP_SEMANTICS;
        HANDLE h = CreateFileW(p.c_str(),owner ? GENERIC_READ : FILE_READ_ATTRIBUTES,
            owner ? 0 : directory ? FILE_SHARE_READ : FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr,directory ? OPEN_EXISTING : OPEN_ALWAYS,flags,nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            if (owner && GetLastError() == ERROR_SHARING_VIOLATION)
                throw std::runtime_error("Another Local Chat window owns this data directory.");
            throw std::runtime_error("Cannot open the local data directory or its files.");
        }
        std::unique_ptr<void,Close> handle(h);
        BY_HANDLE_FILE_INFORMATION info{};
        constexpr DWORD unsafe = FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE |
            FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS | FILE_ATTRIBUTE_DEVICE;
        if (GetFileType(h) != FILE_TYPE_DISK || !GetFileInformationByHandle(h,&info) ||
            (info.dwFileAttributes & unsafe) || bool(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != directory ||
            (!directory && info.nNumberOfLinks != 1))
            throw std::runtime_error("Storage requires ordinary local directories and files.");
        pins.push_back(std::move(handle));
        return (uint64_t(info.nFileSizeHigh)<<32) | info.nFileSizeLow;
    }
public:
    Path database;
    bool empty_database = false;
    explicit DataDirectory(Path directory) {
        if (directory.empty()) {
            // An explicitly configured but invalid location must never fall back.
            wchar_t portable[32768];
            SetLastError(ERROR_SUCCESS);
            DWORD n = GetEnvironmentVariableW(L"LOCALCHAT_DATA_DIR",portable,32768);
            if (n && n < 32768) directory = portable;
            else if (n || GetLastError() != ERROR_ENVVAR_NOT_FOUND)
                throw std::runtime_error("Invalid LOCALCHAT_DATA_DIR.");
            else {
                PWSTR raw = nullptr;
                if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData,KF_FLAG_DONT_VERIFY | KF_FLAG_NO_ALIAS,nullptr,&raw)))
                    throw std::runtime_error("Cannot locate local application data.");
                std::unique_ptr<wchar_t,decltype(&CoTaskMemFree)> local(raw,CoTaskMemFree);
                directory = Path(local.get()) / L"LocalChat";
            }
        }
        directory.make_preferred();
        wchar_t volume[MAX_PATH]{};
        if (!drive_path(directory) || directory.relative_path().empty() || directory.native().size() > MAX_PATH-64 ||
            !volume_for(directory.root_path(),volume))
            throw std::runtime_error("Choose an absolute data directory on a fixed local drive.");
        Path path(volume);
        for (const auto& part : directory.relative_path()) {
            auto name = part.native();
            if (name.empty() || name == L"." || name == L".." || name.back()==L'.' || name.back()==L' ' ||
                name.find_first_of(L":*?<>|\"") != name.npos || name.find(L'\0') != name.npos)
                throw std::runtime_error("Invalid data directory component.");
        }
        pin(path,true);
        for (const auto& part : directory.relative_path()) {
            path /= part;
            if (!CreateDirectoryW(path.c_str(),nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
                throw std::runtime_error("Cannot create the local data directory.");
            pin(path,true);
        }
        pin(path/L"local-chat.lock",false,true);
        database = path/L"chat.sqlite3";
        for (auto suffix : {L"-wal",L"-shm"}) {
            Path side(database.native()+suffix);
            if (GetFileAttributesW(side.c_str()) != INVALID_FILE_ATTRIBUTES || GetLastError()!=ERROR_FILE_NOT_FOUND)
                throw std::runtime_error("Unexpected WAL files in the data directory.");
        }
        empty_database = pin(database,false)==0;
        pin(database.native()+L"-journal",false);
    }
};
} // namespace ui
