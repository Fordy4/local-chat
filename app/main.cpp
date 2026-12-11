#include "interface.h"
#include "picker-ids.h"
#include "imgui_internal.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"

#include <windows.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <wrl/client.h>
#include <algorithm>
#include <stdexcept>
#include <string_view>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace {
using Microsoft::WRL::ComPtr;
constexpr wchar_t window_class[] = L"LocalChatMainWindow";

struct Host {
    HWND window = nullptr;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGISwapChain> chain;
    ComPtr<ID3D11RenderTargetView> target;
    ui::App app;
    bool platform = false, renderer = false;
    bool resize = true, sizing = false, occluded = false, drawing = false;
    bool render_failed = false, picking = false;
    UINT dpi = 0;
    ImGuiID caret_id = 0;
    ULONGLONG caret_epoch = 0, caret_deadline = 0;

    ~Host() {
        if (renderer) ImGui_ImplDX11_Shutdown();
        if (platform) ImGui_ImplWin32_Shutdown();
        if (ImGui::GetCurrentContext()) ImGui::DestroyContext();
        if (context) context->ClearState();
        target.Reset();
        chain.Reset();
        if (window) DestroyWindow(window);
    }

    void init() {
        DXGI_SWAP_CHAIN_DESC desc{};
        desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 2;
        desc.OutputWindow = window;
        desc.Windowed = TRUE;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        for (auto driver : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP}) {
            if (SUCCEEDED(D3D11CreateDeviceAndSwapChain(nullptr, driver, nullptr, 0, nullptr, 0,
                D3D11_SDK_VERSION, &desc, &chain, &device, nullptr, &context))) break;
        }
        if (!chain) throw std::runtime_error("Could not initialize DirectX 11 graphics.");
        ComPtr<IDXGIFactory> factory;
        if (FAILED(chain->GetParent(IID_PPV_ARGS(&factory))) ||
            FAILED(factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER)))
            throw std::runtime_error("Could not configure the windowed swap chain.");

        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        auto& io = ImGui::GetIO();
        io.IniFilename = io.LogFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        ImGui::GetPlatformIO().Platform_OpenInShellFn = nullptr;
        app.window = window;
        app.load_fonts();
        platform = ImGui_ImplWin32_Init(window);
        if (!platform) throw std::runtime_error("Could not initialize Windows input.");
        renderer = ImGui_ImplDX11_Init(device.Get(), context.Get());
        if (!renderer || !ImGui_ImplDX11_CreateDeviceObjects())
            throw std::runtime_error("Could not initialize the interface renderer.");
    }

    bool frame() {
        if (resize) {
            context->OMSetRenderTargets(0, nullptr, nullptr);
            target.Reset();
            ComPtr<ID3D11Texture2D> buffer;
            if (FAILED(chain->ResizeBuffers(0, 0, 0, DXGI_FORMAT_UNKNOWN, 0)) ||
                FAILED(chain->GetBuffer(0, IID_PPV_ARGS(&buffer))) ||
                FAILED(device->CreateRenderTargetView(buffer.Get(), nullptr, &target))) return false;
            resize = false;
        }
        const auto now_dpi = GetDpiForWindow(window);
        if (dpi != now_dpi) {
            dpi = now_dpi;
            ui::set_style(static_cast<float>(dpi) / 96);
        }
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        // The first frame after a long sleep is still one interactive frame.
        auto& io = ImGui::GetIO();
        io.DeltaTime = std::min(io.DeltaTime, .05f);
        ImGui::NewFrame();
        auto& g = *ImGui::GetCurrentContext();
        auto& input = g.InputTextState;
        const auto now = GetTickCount64();
        const UINT interval = GetCaretBlinkTime();
        io.ConfigInputTextCursorBlink = interval && interval != INFINITE;
        // Drive the pinned widget's visible/hidden phases from wall time. It
        // resets CursorAnim on an edit, selection change or cursor movement.
        if (io.ConfigInputTextCursorBlink && caret_id && input.ID == caret_id)
            input.CursorAnim = (((now-caret_epoch)/interval)%2 ? 1.0f : .1f) - io.DeltaTime;
        app.draw();
        const ImGuiID editing = GetFocus()==window && input.ID == g.ActiveId &&
            !(input.Flags & ImGuiInputTextFlags_ReadOnly) ? g.ActiveId : 0;
        if (editing != caret_id || input.CursorAnim < 0) caret_epoch = now;
        caret_id = editing;
        caret_deadline = editing && io.ConfigInputTextCursorBlink
            ? now + interval - (now-caret_epoch)%interval : 0;
        ImGui::Render();
        const float background[] = {.125f, .129f, .133f, 1};
        context->OMSetRenderTargets(1, target.GetAddressOf(), nullptr);
        context->ClearRenderTargetView(target.Get(), background);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        const HRESULT result = chain->Present(1, 0);
        occluded = result == DXGI_STATUS_OCCLUDED;
        return SUCCEEDED(result);
    }

    void paint() noexcept {
        if (!renderer || drawing || render_failed || IsIconic(window)) return;
        drawing = true;
        try {
            render_failed = !frame();
        } catch (...) { render_failed = true; }
        drawing = false;
        if (render_failed) PostQuitMessage(1);
    }

    // Native file dialogs and border dragging run nested Windows message loops.
    // Keep the same UI-thread consumer and residency deadline alive in both.
    void arm_modal_timer() {
        KillTimer(window,1);
        auto delay = app.wait_ms();
        if (delay != INFINITE) SetTimer(window,1,std::max(1UL,delay),nullptr);
    }

    void modal_tick() noexcept {
        try {
            app.drain();
            if (sizing) paint();
            arm_modal_timer();
        } catch (...) { PostQuitMessage(1); }
    }

    int run() {
        ui::Path picked;
        // A short burst drains ImGui's queued down/up events and settles popup layout.
        // Posted messages (including future worker notifications) wake an idle window.
        ULONGLONG active_until = GetTickCount64() + 240;
        for (;;) {
            MSG msg{};
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT) return static_cast<int>(msg.wParam);
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
                active_until = GetTickCount64() + 240;
            }
            app.drain();
            if (!picked.empty() && !app.busy()) app.choose(std::exchange(picked,{}));
            DWORD wait = INFINITE;
            if (!IsIconic(window)) {
                if (occluded) {
                    const auto result = chain->Present(0, DXGI_PRESENT_TEST);
                    if (FAILED(result)) return 1;
                    occluded = result == DXGI_STATUS_OCCLUDED;
                    wait = 300;
                }
                if (!occluded) {
                    paint();
                    if (occluded) wait = 300;
                    else if (GetTickCount64() < active_until || GetCapture() == window) wait = 12;
                    if (!occluded && caret_deadline) {
                        const auto now = GetTickCount64();
                        wait = std::min(wait, DWORD(caret_deadline > now ? caret_deadline-now : 0));
                    }
                }
            }
            if (std::exchange(app.browse_requested,false)) {
                picking = true;
                arm_modal_timer();
                picked = ui::browse(app);
                KillTimer(window,1);
                picking = false;
                continue;
            }
            wait = std::min(wait,app.wait_ms());
            if (MsgWaitForMultipleObjectsEx(0, nullptr, wait, QS_ALLINPUT, MWMO_INPUTAVAILABLE) == WAIT_FAILED)
                return 1;
        }
    }
};

LRESULT CALLBACK procedure(HWND hwnd, UINT msg, WPARAM w, LPARAM l) {
    auto host = reinterpret_cast<Host*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        host = static_cast<Host*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
        host->window = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(host));
    }
    if (host && host->platform && ImGui_ImplWin32_WndProcHandler(hwnd, msg, w, l)) return 1;
    switch (msg) {
    case WM_GETMINMAXINFO: {
        auto info = reinterpret_cast<MINMAXINFO*>(l);
        const auto dpi = GetDpiForWindow(hwnd);
        info->ptMinTrackSize = {MulDiv(640, dpi, 96), MulDiv(465, dpi, 96)};
        return 0;
    }
    case WM_DPICHANGED: {
        auto r = reinterpret_cast<RECT*>(l);
        SetWindowPos(hwnd, nullptr, r->left, r->top, r->right-r->left, r->bottom-r->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_SIZE:
        if (host && w != SIZE_MINIMIZED) {
            host->resize = true;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_ENTERSIZEMOVE:
        if (host) {
            host->sizing = true;
            host->arm_modal_timer();
        }
        return 0;
    case WM_TIMER:
        if (w == 1 && host && (host->sizing || host->picking)) {
            host->modal_tick();
            return 0;
        }
        break;
    case WM_EXITSIZEMOVE:
        KillTimer(hwnd,1);
        if (host) host->sizing = false;
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        BeginPaint(hwnd, &ps);
        if (host && host->sizing) host->paint();
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_CLOSE: ShowWindow(hwnd,SW_HIDE); PostQuitMessage(0); return 0;
    case WM_NCDESTROY:
        if (host) host->window = nullptr;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        break;
    }
    return DefWindowProcW(hwnd, msg, w, l);
}

int open_window(HINSTANCE instance, int show) {
    Host host;
    host.app.new_chat();
    RECT work{};
    if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0))
        throw std::runtime_error("Could not determine the display work area.");
    const int dpi = GetDpiForSystem();
    const int width = std::min<int>(work.right-work.left, MulDiv(1160, dpi, 96));
    const int height = std::min<int>(work.bottom-work.top, MulDiv(810, dpi, 96));
    if (!CreateWindowExW(0, window_class, L"Local Chat",
        WS_OVERLAPPEDWINDOW, work.left+(work.right-work.left-width)/2, work.top+(work.bottom-work.top-height)/2,
        width, height, nullptr, nullptr, instance, &host))
        throw std::runtime_error("Could not create the application window.");
    BOOL dark = TRUE;
    DwmSetWindowAttribute(host.window, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    host.init();
    host.app.open_storage({},[window=host.window]{ PostMessageW(window,WM_APP,0,0); });
    ShowWindow(host.window, show);
    const int result = host.run();
    bool storage_was_available = host.app.storage_error.empty();
    host.app.shutdown();
    if (storage_was_available && !host.app.storage_error.empty()) throw std::runtime_error(host.app.storage_error);
    if (result) throw std::runtime_error("The interface could not continue rendering. Please restart Local Chat.");
    return 0;
}
} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR args, int show) {
    WNDCLASSEXW wc{sizeof(WNDCLASSEXW)};
    wc.hInstance = instance;
    wc.lpfnWndProc = procedure;
    wc.lpszClassName = window_class;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_LOCAL_CHAT));
    wc.hIconSm = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(IDI_LOCAL_CHAT), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED));
    int result = 1;
    try {
        if (!RegisterClassExW(&wc)) throw std::runtime_error("Could not register the application window.");
        ui::configure_logging(std::wstring_view(args) == L"--diagnostics");
        result = open_window(instance, show);
    } catch (const std::exception& error) {
        MessageBoxA(nullptr, error.what(), "Local Chat", MB_OK | MB_ICONERROR);
    } catch (...) {
        MessageBoxW(nullptr, L"Could not start Local Chat.", L"Local Chat", MB_OK | MB_ICONERROR);
    }
    UnregisterClassW(window_class, instance);
    return result;
}
