// Independent, non-injecting window presenter for LarpFG.
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_3.h>
#include <dcomp.h>
#include <cstdlib>
#include <dwmapi.h>
#include <wrl/client.h>
#include <cstdint>
#include <cstring>
#include <algorithm>
#include <cstdio>
#include <memory>
#include <new>
#include "shared_frame.h"
#include "gpu_timer.h"
using Microsoft::WRL::ComPtr;

#define API extern "C" __declspec(dllexport)
namespace {
constexpr int stop_hotkey = 73;
constexpr wchar_t window_class[] = L"LarpFGRebornPresentation";
void message(char* out, int capacity, const char* text) {
    if (!out || capacity <= 0) return;
    size_t n = (std::min)(std::strlen(text), static_cast<size_t>(capacity - 1));
    std::memcpy(out, text, n);
    out[n] = 0;
}
LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (msg == WM_ERASEBKGND) return 1;
    if (msg == WM_CLOSE) { PostQuitMessage(0); return 0; }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
struct Presenter {
    HWND target = nullptr, window = nullptr;
    DWORD target_pid = 0;
    HINSTANCE instance = GetModuleHandleW(nullptr);
    bool hotkey = false, showing = false;
    UINT width = 1280, height = 720;
    RECT position{};
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGISwapChain1> swap;
    ComPtr<IDCompositionDevice> composition;
    ComPtr<IDCompositionTarget> composition_target;
    ComPtr<IDCompositionVisual> visual;
    ComPtr<IDCompositionScaleTransform> scale;
    HANDLE latency = nullptr;
    UINT swap_flags = 0;
    bool capture_excluded = false;
    bool composition_active = false;
    lf::GpuTimer copy_timer;
    void release_composition() {
        if (latency) { CloseHandle(latency); latency = nullptr; }
        if (composition_target) composition_target->SetRoot(nullptr);
        if (composition) composition->Commit();
        scale.Reset(); visual.Reset(); composition_target.Reset(); composition.Reset();
        swap.Reset(); swap_flags = 0; composition_active = false;
    }
    bool fit_visual() {
        if (!composition_active) return true;
        const float sx = float((std::max)(1L, position.right-position.left))/float(width);
        const float sy = float((std::max)(1L, position.bottom-position.top))/float(height);
        return SUCCEEDED(scale->SetScaleX(sx)) && SUCCEEDED(scale->SetScaleY(sy)) &&
               SUCCEEDED(composition->Commit());
    }
    bool init_composition(IDXGIFactory2* factory, IDXGIDevice* dxgi, DXGI_SWAP_CHAIN_DESC1 desc) {
        desc.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
        desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        if (FAILED(factory->CreateSwapChainForComposition(device.Get(), &desc, nullptr, &swap))) return false;
        ComPtr<IDXGISwapChain2> chain2;
        if (FAILED(swap.As(&chain2)) || FAILED(chain2->SetMaximumFrameLatency(1))) return false;
        latency = chain2->GetFrameLatencyWaitableObject();
        if (!latency) return false;
        if (FAILED(DCompositionCreateDevice(dxgi, IID_PPV_ARGS(&composition))) ||
            FAILED(composition->CreateTargetForHwnd(window, TRUE, &composition_target)) ||
            FAILED(composition->CreateVisual(&visual)) ||
            FAILED(composition->CreateScaleTransform(&scale)) ||
            FAILED(visual->SetContent(swap.Get())) ||
            FAILED(visual->SetTransform(scale.Get())) ||
            FAILED(composition_target->SetRoot(visual.Get()))) return false;
        swap_flags = desc.Flags; composition_active = true;
        return fit_visual();
    }
    ~Presenter() {
        if (window) ShowWindow(window, SW_HIDE);
        if (context) { context->ClearState(); context->Flush(); }
        release_composition();
        if (hotkey) UnregisterHotKey(window, stop_hotkey);
        if (window) DestroyWindow(window);
    }
    void hide() {
        if (showing) { ShowWindow(window, SW_HIDE); showing = false; }
    }
    int poll() {
        MSG m{};
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            if (m.message == WM_QUIT ||
                (m.message == WM_HOTKEY && m.wParam == stop_hotkey)) {
                hide(); return -1;
            }
            TranslateMessage(&m); DispatchMessageW(&m);
        }
        DWORD current_pid = 0;
        if (!IsWindow(target) || !GetWindowThreadProcessId(target, &current_pid) ||
            current_pid != target_pid) { hide(); return -1; }
        HWND fg = GetForegroundWindow();
        if (!IsWindowVisible(target) || IsIconic(target) ||
            !fg || GetAncestor(fg, GA_ROOT) != target) {
            hide(); return 0;
        }
        RECT r{};
        if (FAILED(DwmGetWindowAttribute(target, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r))) &&
            !GetWindowRect(target, &r)) { hide(); return 0; }
        const int w = r.right-r.left, h = r.bottom-r.top;
        if (w <= 0 || h <= 0) { hide(); return 0; }
        if (!EqualRect(&r, &position)) {
            if (!SetWindowPos(window, HWND_TOPMOST, r.left, r.top, w, h,
                              SWP_NOACTIVATE | SWP_NOOWNERZORDER)) { hide(); return -2; }
            position = r;
            if (!fit_visual()) { hide(); return -2; }
        }
        return 1;
    }
};
}

API void* lf_present_create(uintptr_t target, uint32_t pid, char* info, int capacity) {
    std::unique_ptr<Presenter> p(new (std::nothrow) Presenter());
    if (!p) { message(info, capacity, "Presenter allocation failed"); return nullptr; }
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    p->target = reinterpret_cast<HWND>(target);
    p->target_pid = pid;
    DWORD current_pid = 0;
    if (!IsWindow(p->target) || !GetWindowThreadProcessId(p->target, &current_pid) ||
        current_pid != pid) { message(info, capacity, "Game window no longer exists"); return nullptr; }

    WNDCLASSW wc{};
    wc.hInstance = p->instance;
    wc.lpfnWndProc = window_proc;
    wc.lpszClassName = window_class;
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        message(info, capacity, "Window class registration failed"); return nullptr;
    }
    p->window = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE |
                               WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
                               window_class, L"LarpFG X2", WS_POPUP,
                               0, 0, 1, 1, nullptr, nullptr, p->instance, nullptr);
    if (!p->window || !SetLayeredWindowAttributes(p->window, 0, 255, LWA_ALPHA)) {
        message(info, capacity, "Overlay window creation failed"); return nullptr;
    }
    if (!RegisterHotKey(p->window, stop_hotkey, MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT, VK_F11)) {
        message(info, capacity, "Ctrl+Shift+F11 hotkey is busy; overlay not started"); return nullptr;
    }
    p->hotkey = true;
    // Exclude only this application's own overlay.
    p->capture_excluded = SetWindowDisplayAffinity(p->window, WDA_EXCLUDEFROMCAPTURE) != FALSE;

    // Hardware D3D11 only. A software renderer is not adequate for live FG.
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                  D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                                  D3D11_SDK_VERSION, &p->device, nullptr, &p->context);
    if (FAILED(hr)) { message(info, capacity, "D3D11 GPU creation failed"); return nullptr; }
    ComPtr<IDXGIDevice1> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(p->device.As(&dxgi)) || FAILED(dxgi->GetAdapter(&adapter)) ||
        FAILED(adapter->GetParent(IID_PPV_ARGS(&factory)))) {
        message(info, capacity, "DXGI factory creation failed"); return nullptr;
    }
    dxgi->SetMaximumFrameLatency(1);
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = p->width;
    desc.Height = p->height;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    RECT initial{};
    if (GetWindowRect(p->target, &initial)) p->position = initial;
    bool composition_ok = false;
    if (!std::getenv("LARPFG_LEGACY_PRESENT")) composition_ok = p->init_composition(factory.Get(), dxgi.Get(), desc);
    p->position = RECT{};
    if (composition_ok) {
        message(info, capacity, p->capture_excluded ? "DirectComposition + waitable DXGI | overlay excluded" :
                                                   "DirectComposition + waitable DXGI | capture exclusion unavailable");
        return p.release();
    }
    p->release_composition();
    hr = factory->CreateSwapChainForHwnd(p->device.Get(), p->window, &desc,
                                        nullptr, nullptr, &p->swap);
    if (FAILED(hr)) {
        // Some drivers reject flip presentation on layered windows.
        desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        desc.BufferCount = 1;
        hr = factory->CreateSwapChainForHwnd(p->device.Get(), p->window, &desc,
                                            nullptr, nullptr, &p->swap);
    }
    if (FAILED(hr)) {
        char err[96]; std::snprintf(err, sizeof(err), "DXGI swap chain failed: 0x%08lx", static_cast<unsigned long>(hr));
        message(info, capacity, err); return nullptr;
    }
    factory->MakeWindowAssociation(p->window, DXGI_MWA_NO_ALT_ENTER);
    message(info, capacity, p->capture_excluded ? "Legacy D3D11 | overlay excluded" : "Legacy D3D11 | capture exclusion unavailable");
    return p.release();
}
API int lf_present_poll(void* handle) {
    return handle ? static_cast<Presenter*>(handle)->poll() : -2;
}
API void lf_present_hide(void* handle) {
    if (handle) static_cast<Presenter*>(handle)->hide();
}
API int lf_present_frame_gpu(void* handle, const uint8_t* rgba, int width, int height, size_t length,
                             const void* shared, int* gpu_used, double* copy_ms) {
    if (!handle || !rgba || width <= 0 || height <= 0 || width > 1920 || height > 1080 ||
        length != static_cast<size_t>(width) * height * 4) return -2;
    if(!gpu_used || !copy_ms) return -2;
    *gpu_used=0;
    auto* p = static_cast<Presenter*>(handle);
    *copy_ms=p->copy_timer.poll(p->context.Get());
    int active = p->poll();
    if (active <= 0) return active;
    if (p->width != static_cast<UINT>(width) || p->height != static_cast<UINT>(height)) {
        p->context->ClearState();
        if (FAILED(p->swap->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, p->swap_flags))) {
            p->hide(); return -2;
        }
        p->width = width; p->height = height;
        if (!p->fit_visual()) { p->hide(); return -2; }
    }
    if (p->latency) {
        const DWORD ready = WaitForSingleObject(p->latency, 3);
        if (ready == WAIT_TIMEOUT) return 3;
        if (ready != WAIT_OBJECT_0) { p->hide(); return -2; }
    }
    ComPtr<ID3D11Texture2D> back;
    if (FAILED(p->swap->GetBuffer(0, IID_PPV_ARGS(&back)))) { p->hide(); return -2; }
    const int q=p->copy_timer.begin(p->device.Get(),p->context.Get());
    // Same-adapter GPU transfer for real frames. No blocking mutex wait.
    // The retained RAM image is a compatibility fallback, not a strict GPU path.
    if(shared) {
        const auto& f=*static_cast<const lf::SharedRef*>(shared);
        if(f && f->width==UINT(width) && f->height==UINT(height)) {
            ComPtr<IDXGIDevice> dxgi;
            ComPtr<IDXGIAdapter> adapter;
            DXGI_ADAPTER_DESC desc{};
            if(SUCCEEDED(p->device.As(&dxgi)) && SUCCEEDED(dxgi->GetAdapter(&adapter)) &&
               SUCCEEDED(adapter->GetDesc(&desc)) && desc.AdapterLuid.LowPart==f->luid.LowPart &&
               desc.AdapterLuid.HighPart==f->luid.HighPart) {
                ComPtr<ID3D11Texture2D> texture;
                ComPtr<IDXGIKeyedMutex> mutex;
                if(SUCCEEDED(p->device->OpenSharedResource(f->handle,IID_PPV_ARGS(&texture))) &&
                   SUCCEEDED(texture.As(&mutex)) && mutex->AcquireSync(1,0)==S_OK) {
                    p->context->CopyResource(back.Get(),texture.Get());
                    p->context->Flush();
                    if(mutex->ReleaseSync(1)==S_OK) *gpu_used=1;
                }
            }
        }
    }
    if(!*gpu_used) p->context->UpdateSubresource(back.Get(), 0, nullptr, rgba, width * 4, 0);
    p->copy_timer.end(p->context.Get(),q);
    back.Reset();
    if (!p->showing) {
        ShowWindow(p->window, SW_SHOWNOACTIVATE);
        SetWindowPos(p->window, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        p->showing = true;
    }
    HRESULT hr = p->swap->Present(1, DXGI_PRESENT_DO_NOT_WAIT);
    if (hr == DXGI_ERROR_WAS_STILL_DRAWING) { return 2; }
    if (hr == DXGI_STATUS_OCCLUDED) { p->hide(); return 0; }
    if (FAILED(hr)) { p->hide(); return -2; }
    return 1;
}
API int lf_present_frame(void* handle,const uint8_t* rgba,int w,int h,size_t len){int used=0;double ms=-1;return lf_present_frame_gpu(handle,rgba,w,h,len,nullptr,&used,&ms);}
API void lf_present_destroy(void* handle) { delete static_cast<Presenter*>(handle); }
