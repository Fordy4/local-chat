#include "interface.h"
#include "data-directory.h"
#include "picker-ids.h"
#include <windows.h>
#include <shlobj.h>
#include <algorithm>
#include <array>
#include <stdexcept>

namespace ui {
namespace {
constexpr DWORD skip = FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE |
    FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS | FILE_ATTRIBUTE_DEVICE;
struct Close { void operator()(void* h) const { CloseHandle(h); } };
using Handle = std::unique_ptr<void,Close>;

struct Entry { Path name; bool directory; };
std::vector<Entry> folders_and_models(const Path& folder) {
    wchar_t volume[MAX_PATH]{};
    if (!drive_path(folder) || !volume_for(folder.root_path(),volume)) throw std::runtime_error("local");
    Path anchored(volume);
    std::vector<Handle> held;
    auto pin = [&] {
        HANDLE h = CreateFileW(anchored.c_str(),FILE_LIST_DIRECTORY,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OPEN_NO_RECALL,nullptr);
        if (h == INVALID_HANDLE_VALUE) throw std::runtime_error("open");
        Handle owner(h);
        FILE_ATTRIBUTE_TAG_INFO tag{};
        if (GetFileType(h) != FILE_TYPE_DISK ||
            !GetFileInformationByHandleEx(h,FileAttributeTagInfo,&tag,sizeof(tag)) ||
            (tag.FileAttributes & skip) || !(tag.FileAttributes & FILE_ATTRIBUTE_DIRECTORY))
            throw std::runtime_error("directory");
        held.push_back(std::move(owner));
    };
    pin();
    for (const auto& part : folder.relative_path()) {
        const auto& n = part.native();
        if (n.empty()) continue;
        if (n == L"." || n == L".." || n.back()==L' ' || n.back()==L'.' ||
            n.find_first_of(L":*?<>\"|") != n.npos) throw std::runtime_error("component");
        anchored /= part;
        pin();
    }
    // Read names directly from the validated handle, without shell extensions,
    // previews, shortcuts, or opening child entries.
    alignas(FILE_ID_BOTH_DIR_INFO) std::array<BYTE,32768> buffer;
    std::vector<Entry> entries;
    while (GetFileInformationByHandleEx(held.back().get(),FileIdBothDirectoryInfo,buffer.data(),DWORD(buffer.size()))) {
        DWORD offset = 0;
        for (;;) {
            auto& e = *reinterpret_cast<const FILE_ID_BOTH_DIR_INFO*>(buffer.data()+offset);
            Path name(std::wstring_view(e.FileName,e.FileNameLength/sizeof(wchar_t)));
            bool directory = (e.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            if (!(e.FileAttributes & (skip | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) &&
                name != L"." && name != L".." && (directory || !_wcsicmp(name.extension().c_str(),L".gguf")))
                entries.push_back({std::move(name),directory});
            if (!e.NextEntryOffset) break;
            offset += e.NextEntryOffset;
        }
    }
    if (GetLastError() != ERROR_NO_MORE_FILES) throw std::runtime_error("enumerate");
    std::sort(entries.begin(),entries.end(),[](const Entry& a,const Entry& b) {
        if (a.directory != b.directory) return a.directory;
        return CompareStringOrdinal(a.name.c_str(),-1,b.name.c_str(),-1,TRUE)==CSTR_LESS_THAN;
    });
    return entries;
}

Path known_place(const KNOWNFOLDERID& id) {
    PWSTR raw = nullptr;
    if (FAILED(SHGetKnownFolderPath(id,KF_FLAG_DONT_VERIFY | KF_FLAG_NO_ALIAS,nullptr,&raw))) return {};
    std::unique_ptr<wchar_t,decltype(&CoTaskMemFree)> name(raw,CoTaskMemFree);
    return Path(name.get());
}

struct Picker {
    Path folder, result;
    std::vector<Entry> entries;
    void show(HWND win, Path next) {
        std::vector<Entry> list;
        if (next.empty()) {
            for (wchar_t c=L'A'; c<=L'Z'; ++c) {
                wchar_t drive[]{c,L':',L'\\',0}, volume[MAX_PATH]{};
                if (volume_for(Path(drive),volume)) list.push_back({drive,true});
            }
        } else list = folders_and_models(next);
        folder = std::move(next);
        entries = std::move(list);
        HWND box = GetDlgItem(win,IDC_ENTRIES);
        SendMessageW(box,WM_SETREDRAW,FALSE,0);
        SendMessageW(box,LB_RESETCONTENT,0,0);
        for (const auto& entry : entries) {
            auto label = entry.name.native();
            if (entry.directory && !folder.empty()) label += L'\\';
            SendMessageW(box,LB_ADDSTRING,0,reinterpret_cast<LPARAM>(label.c_str()));
        }
        SendMessageW(box,WM_SETREDRAW,TRUE,0);
        InvalidateRect(box,nullptr,TRUE);
        SetDlgItemTextW(win,IDC_FOLDER,folder.empty() ? L"This PC" : folder.c_str());
        SetDlgItemTextW(win,IDC_FILENAME,L"");
        SetDlgItemTextW(win,IDC_ERROR,L"");
        EnableWindow(GetDlgItem(win,IDC_UP),!folder.empty());
    }
    void open(HWND win, bool from_list) {
        int index = int(SendDlgItemMessageW(win,IDC_ENTRIES,LB_GETCURSEL,0,0));
        wchar_t text[MAX_PATH+1]{};
        GetDlgItemTextW(win,IDC_FILENAME,text,MAX_PATH+1);
        if (from_list || !text[0]) {
            if (index < 0 || size_t(index)>=entries.size()) return;
            const auto& e=entries[index];
            if (e.directory) { show(win,folder/e.name); return; }
            result=folder/e.name;
        } else {
            Path path(text);
            path.make_preferred();
            if (!path.has_root_name() && !path.has_root_directory()) path=folder/path;
            wchar_t volume[MAX_PATH]{};
            if (!drive_path(path) || !volume_for(path.root_path(),volume)) throw std::runtime_error("local");
            if (_wcsicmp(path.extension().c_str(),L".gguf")) { show(win,path); return; }
            // Only the accepted engine opens the user-selected leaf.
            result=std::move(path);
        }
        EndDialog(win,IDOK);
    }
};
INT_PTR CALLBACK dialog(HWND win,UINT msg,WPARAM w,LPARAM l) {
    auto* p=reinterpret_cast<Picker*>(GetWindowLongPtrW(win,DWLP_USER));
    try {
        if (msg==WM_INITDIALOG) {
            p=reinterpret_cast<Picker*>(l);
            SetWindowLongPtrW(win,DWLP_USER,l);
            for (auto place : {L"This PC",L"Desktop",L"Documents"})
                SendDlgItemMessageW(win,IDC_PLACES,LB_ADDSTRING,0,reinterpret_cast<LPARAM>(place));
            SendDlgItemMessageW(win,IDC_FILENAME,EM_SETLIMITTEXT,MAX_PATH-1,0);
            wchar_t module[MAX_PATH]{};
            UINT n=GetModuleFileNameW(nullptr,module,MAX_PATH);
            if (!n || n>=MAX_PATH) throw std::runtime_error("location");
            p->show(win,Path(module).parent_path());
            return TRUE;
        }
        if (msg!=WM_COMMAND || !p) return FALSE;
        switch (LOWORD(w)) {
        case IDCANCEL: EndDialog(win,IDCANCEL); break;
        case IDOK: p->open(win,false); break;
        case IDC_UP: p->show(win,p->folder==p->folder.root_path() ? Path{} : p->folder.parent_path()); break;
        case IDC_PLACES:
            if (HIWORD(w)==LBN_SELCHANGE || HIWORD(w)==LBN_DBLCLK) {
                int i=int(SendDlgItemMessageW(win,IDC_PLACES,LB_GETCURSEL,0,0));
                if (i==0) p->show(win,{});
                else if (i==1 || i==2) {
                    auto path=known_place(i==1 ? FOLDERID_Desktop : FOLDERID_Documents);
                    if (path.empty()) throw std::runtime_error("place");
                    p->show(win,std::move(path));
                }
                SendDlgItemMessageW(win,IDC_PLACES,LB_SETCURSEL,WPARAM(-1),0);
            }
            break;
        case IDC_ENTRIES:
            if (HIWORD(w)==LBN_DBLCLK) p->open(win,true);
            else if (HIWORD(w)==LBN_SELCHANGE) {
                int i=int(SendDlgItemMessageW(win,IDC_ENTRIES,LB_GETCURSEL,0,0));
                if (i>=0 && size_t(i)<p->entries.size())
                    SetDlgItemTextW(win,IDC_FILENAME,p->entries[i].directory ? L"" : p->entries[i].name.c_str());
            }
            break;
        default: return FALSE;
        }
        return TRUE;
    } catch (...) {
        SetDlgItemTextW(win,IDC_ERROR,L"Choose an accessible folder on a fixed local drive. Redirected and offline locations are unavailable.");
        return TRUE;
    }
}
}

Path browse(App& app) {
    Picker p;
    if (DialogBoxParamW(GetModuleHandleW(nullptr),MAKEINTRESOURCEW(IDD_MODEL),
        static_cast<HWND>(app.window),dialog,reinterpret_cast<LPARAM>(&p))==-1)
        app.status_detail="Windows could not open the local model picker.";
    return p.result;
}
} // namespace ui
