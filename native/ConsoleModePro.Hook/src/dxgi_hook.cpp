#include "dxgi_hook.h"
#include "ipc_client.h"
#include "consolemode/frame_pacer.h"

#include <MinHook.h>
#include <d3d11.h>
#include <d3d12.h>
#include <dxgi1_5.h>
#include <windows.h>

#include <atomic>
#include <mutex>

namespace consolemode::dxgi_hook {

namespace {

using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using ResizeBuffersFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
using Present1Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);

PresentFn g_orig_present = nullptr;
ResizeBuffersFn g_orig_resize_buffers = nullptr;
Present1Fn g_orig_present1 = nullptr;

std::mutex g_pacer_mutex;
FramePacer g_pacer;
IpcClient g_ipc;
uint32_t g_last_config_seq = 0;
std::atomic<bool> g_initialized{false};
std::atomic<uint32_t> g_detected_api{static_cast<uint32_t>(ipc::GraphicsApi::Unknown)};
std::atomic<uint32_t> g_active_flags{0};

ipc::GraphicsApi DetectSwapChainApi(IDXGISwapChain* swap_chain) {
    if (swap_chain == nullptr) {
        return ipc::GraphicsApi::Unknown;
    }

    ID3D12Device* d3d12_device = nullptr;
    if (SUCCEEDED(swap_chain->GetDevice(__uuidof(ID3D12Device), reinterpret_cast<void**>(&d3d12_device))) &&
        d3d12_device != nullptr) {
        d3d12_device->Release();
        return ipc::GraphicsApi::DirectX12;
    }

    ID3D11Device* d3d11_device = nullptr;
    if (SUCCEEDED(swap_chain->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&d3d11_device))) &&
        d3d11_device != nullptr) {
        d3d11_device->Release();
        return ipc::GraphicsApi::DirectX11;
    }

    return ipc::GraphicsApi::Unknown;
}

void OnPresentBoundary(IDXGISwapChain* swap_chain) {
    if (g_detected_api.load(std::memory_order_relaxed) == static_cast<uint32_t>(ipc::GraphicsApi::Unknown)) {
        const auto detected = DetectSwapChainApi(swap_chain);
        if (detected != ipc::GraphicsApi::Unknown) {
            g_detected_api.store(static_cast<uint32_t>(detected), std::memory_order_relaxed);
        }
    }

    std::lock_guard<std::mutex> lock(g_pacer_mutex);

    const HookConfigSnapshot cfg = g_ipc.ReadConfig();
    if (cfg.config_sequence != g_last_config_seq) {
        g_last_config_seq = cfg.config_sequence;
        if (cfg.applies_to_this_process) {
            g_pacer.Configure(cfg.target_fps_num, cfg.target_fps_den, cfg.pacing_mode);
        } else {
            g_pacer.Configure(0, 1, ipc::PacingMode::HybridWait);
        }
    }

    g_pacer.Pace();

    const PacerTelemetry telemetry = g_pacer.Telemetry();
    if (telemetry.frame_count == 1 || (telemetry.frame_count % 8) == 0) {
        g_ipc.WriteTelemetry(
            static_cast<ipc::GraphicsApi>(g_detected_api.load(std::memory_order_relaxed)),
            telemetry.frame_count,
            telemetry.last_frametime_us,
            telemetry.avg_fps_x100,
            g_active_flags.load(std::memory_order_relaxed));
    }
}

HRESULT STDMETHODCALLTYPE HookedPresent(IDXGISwapChain* self, UINT sync_interval, UINT flags) {
    OnPresentBoundary(self);
    return g_orig_present(self, sync_interval, flags);
}

HRESULT STDMETHODCALLTYPE HookedPresent1(
    IDXGISwapChain1* self,
    UINT sync_interval,
    UINT present_flags,
    const DXGI_PRESENT_PARAMETERS* present_parameters) {
    OnPresentBoundary(self);
    return g_orig_present1(self, sync_interval, present_flags, present_parameters);
}

HRESULT STDMETHODCALLTYPE HookedResizeBuffers(
    IDXGISwapChain* self,
    UINT buffer_count,
    UINT width,
    UINT height,
    DXGI_FORMAT new_format,
    UINT swap_chain_flags) {
    {
        std::lock_guard<std::mutex> lock(g_pacer_mutex);
        g_pacer.Reset();
    }
    return g_orig_resize_buffers(self, buffer_count, width, height, new_format, swap_chain_flags);
}

bool ResolveDxgiVtable(void*& out_present, void*& out_resize_buffers, void*& out_present1) {
    out_present = nullptr;
    out_resize_buffers = nullptr;
    out_present1 = nullptr;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"ConsoleModeProDummyDxgiWnd";
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(
        0,
        wc.lpszClassName,
        L"",
        WS_OVERLAPPEDWINDOW,
        0, 0, 100, 100,
        nullptr,
        nullptr,
        wc.hInstance,
        nullptr);
    if (hwnd == nullptr) {
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
        return false;
    }

    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    IDXGISwapChain* swap_chain = nullptr;
    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    D3D_FEATURE_LEVEL feature_level = D3D_FEATURE_LEVEL_11_0;

    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        nullptr,
        D3D_DRIVER_TYPE_HARDWARE,
        nullptr,
        0,
        nullptr,
        0,
        D3D11_SDK_VERSION,
        &sd,
        &swap_chain,
        &device,
        &feature_level,
        &context);

    if (FAILED(hr)) {
        hr = D3D11CreateDeviceAndSwapChain(
            nullptr,
            D3D_DRIVER_TYPE_WARP,
            nullptr,
            0,
            nullptr,
            0,
            D3D11_SDK_VERSION,
            &sd,
            &swap_chain,
            &device,
            &feature_level,
            &context);
    }

    if (SUCCEEDED(hr) && swap_chain != nullptr) {
        void** vtable = *reinterpret_cast<void***>(swap_chain);
        // IDXGISwapChain::Present = vtable slot 8, ResizeBuffers = vtable slot 13
        out_present = vtable[8];
        out_resize_buffers = vtable[13];

        IDXGISwapChain1* swap_chain1 = nullptr;
        if (SUCCEEDED(swap_chain->QueryInterface(__uuidof(IDXGISwapChain1), reinterpret_cast<void**>(&swap_chain1))) &&
            swap_chain1 != nullptr) {
            void** vtable1 = *reinterpret_cast<void***>(swap_chain1);
            // IDXGISwapChain1::Present1 = vtable slot 22
            out_present1 = vtable1[22];
            swap_chain1->Release();
        }
    }

    if (swap_chain != nullptr) swap_chain->Release();
    if (context != nullptr) context->Release();
    if (device != nullptr) device->Release();

    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);

    return out_present != nullptr;
}

} // namespace

bool Initialize() {
    if (g_initialized.exchange(true)) {
        return true;
    }

    g_ipc.Connect();

    if (MH_Initialize() != MH_OK) {
        g_initialized.store(false);
        return false;
    }

    void* present_addr = nullptr;
    void* resize_addr = nullptr;
    void* present1_addr = nullptr;
    if (!ResolveDxgiVtable(present_addr, resize_addr, present1_addr)) {
        MH_Uninitialize();
        g_initialized.store(false);
        return false;
    }

    if (MH_CreateHook(present_addr, reinterpret_cast<void*>(&HookedPresent), reinterpret_cast<void**>(&g_orig_present)) != MH_OK) {
        MH_Uninitialize();
        g_initialized.store(false);
        return false;
    }

    if (resize_addr != nullptr) {
        MH_CreateHook(resize_addr, reinterpret_cast<void*>(&HookedResizeBuffers), reinterpret_cast<void**>(&g_orig_resize_buffers));
    }

    if (present1_addr != nullptr) {
        MH_CreateHook(present1_addr, reinterpret_cast<void*>(&HookedPresent1), reinterpret_cast<void**>(&g_orig_present1));
    }

    if (MH_EnableHook(MH_ALL_HOOKS) != MH_OK) {
        MH_Uninitialize();
        g_initialized.store(false);
        return false;
    }

    return true;
}

void Shutdown() {
    if (!g_initialized.exchange(false)) {
        return;
    }

    MH_DisableHook(MH_ALL_HOOKS);
    MH_Uninitialize();
    g_ipc.Disconnect();
}

} // namespace consolemode::dxgi_hook
