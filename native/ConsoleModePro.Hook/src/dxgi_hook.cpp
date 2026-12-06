#include "dxgi_hook.h"
#include "ipc_client.h"
#include "overlay_renderer.h"
#include "consolemode/frame_pacer.h"
#include "consolemode/overlay_state.h"
#include "consolemode/swapchain_policy.h"

#include <windows.h>
#include <d3d11.h>
#include <d3d12.h>
#include <dxgi1_5.h>
#include <MinHook.h>

#include <atomic>
#include <mutex>
#include <unordered_map>

namespace consolemode::dxgi_hook {

namespace {

using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using ResizeBuffersFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
using Present1Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
using CreateSwapChainFn = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory*, IUnknown*, DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**);
using CreateSwapChainForHwndFn = HRESULT(STDMETHODCALLTYPE*)(
    IDXGIFactory2*,
    IUnknown*,
    HWND,
    const DXGI_SWAP_CHAIN_DESC1*,
    const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*,
    IDXGIOutput*,
    IDXGISwapChain1**);
using ExecuteCommandListsFn = void(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);

struct SwapChainTrackInfo {
    uint32_t injected_flags = 0;
    bool has_allow_tearing = false;
    bool flip_upgraded = false;
    bool owns_waitable_object = false;
    HANDLE waitable_handle = nullptr;
};

PresentFn g_orig_present = nullptr;
ResizeBuffersFn g_orig_resize_buffers = nullptr;
Present1Fn g_orig_present1 = nullptr;
CreateSwapChainFn g_orig_create_swapchain = nullptr;
CreateSwapChainForHwndFn g_orig_create_swapchain_for_hwnd = nullptr;
ExecuteCommandListsFn g_orig_execute_command_lists = nullptr;

std::mutex g_pacer_mutex;
FramePacer g_pacer;
OverlayState g_overlay_state;
IpcClient g_ipc;
uint32_t g_last_config_seq = 0;

std::mutex g_track_mutex;
std::unordered_map<IDXGISwapChain*, SwapChainTrackInfo> g_tracked_swapchains;

std::atomic<bool> g_initialized{false};
std::atomic<bool> g_in_internal_create{false};
std::atomic<uint32_t> g_detected_api{static_cast<uint32_t>(ipc::GraphicsApi::Unknown)};
std::atomic<uint32_t> g_active_flags{0};
std::atomic<uint32_t> g_current_pacing_mode{static_cast<uint32_t>(ipc::PacingMode::HybridWait)};
std::atomic<bool> g_want_allow_tearing{false};

bool IsFlipCompatibleFormat(DXGI_FORMAT fmt, bool& out_is_srgb) {
    out_is_srgb = false;
    switch (fmt) {
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
            out_is_srgb = true;
            return false;

        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_R10G10B10A2_UNORM:
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
            return true;

        default:
            return false;
    }
}

bool IsDirectX11Device(IUnknown* device) {
    if (device == nullptr) {
        return false;
    }

    ID3D11Device* d3d11_device = nullptr;
    if (SUCCEEDED(device->QueryInterface(__uuidof(ID3D11Device), reinterpret_cast<void**>(&d3d11_device))) &&
        d3d11_device != nullptr) {
        d3d11_device->Release();
        return true;
    }

    return false;
}

void TryRegisterD3D12QueueIfPresent(IUnknown* maybe_queue) {
    if (maybe_queue == nullptr) {
        return;
    }

    ID3D12CommandQueue* queue = nullptr;
    if (SUCCEEDED(maybe_queue->QueryInterface(__uuidof(ID3D12CommandQueue), reinterpret_cast<void**>(&queue))) &&
        queue != nullptr) {
        if (queue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT) {
            ID3D12Device* dev = nullptr;
            if (SUCCEEDED(queue->GetDevice(__uuidof(ID3D12Device), reinterpret_cast<void**>(&dev))) && dev != nullptr) {
                overlay::RegisterD3D12CommandQueue(dev, queue);
                dev->Release();
            }
        }
        queue->Release();
    }
}

bool QueryTearingSupport(IUnknown* factory_unk) {
    if (factory_unk == nullptr) {
        return false;
    }

    IDXGIFactory5* factory5 = nullptr;
    if (FAILED(factory_unk->QueryInterface(__uuidof(IDXGIFactory5), reinterpret_cast<void**>(&factory5))) ||
        factory5 == nullptr) {
        return false;
    }

    BOOL allow_tearing = FALSE;
    HRESULT hr = factory5->CheckFeatureSupport(
        DXGI_FEATURE_PRESENT_ALLOW_TEARING,
        &allow_tearing,
        sizeof(allow_tearing));
    factory5->Release();

    return SUCCEEDED(hr) && allow_tearing != FALSE;
}

void TrackSwapChain(IDXGISwapChain* swap_chain, const policy::SwapChainUpgradeDecision& decision, uint32_t final_flags) {
    if (swap_chain == nullptr) {
        return;
    }

    SwapChainTrackInfo info{};
    info.injected_flags = decision.injected_flags_mask;
    info.has_allow_tearing = (final_flags & policy::kDxgiFlagAllowTearing) != 0u;
    info.flip_upgraded = decision.use_flip_discard;
    info.owns_waitable_object = (decision.injected_flags_mask & policy::kDxgiFlagFrameLatencyWaitableObject) != 0u;

    if (info.owns_waitable_object) {
        IDXGISwapChain2* swap_chain2 = nullptr;
        if (SUCCEEDED(swap_chain->QueryInterface(__uuidof(IDXGISwapChain2), reinterpret_cast<void**>(&swap_chain2))) &&
            swap_chain2 != nullptr) {
            swap_chain2->SetMaximumFrameLatency(1);
            info.waitable_handle = swap_chain2->GetFrameLatencyWaitableObject();
            swap_chain2->Release();
        }
        if (info.waitable_handle == nullptr) {
            info.owns_waitable_object = false;
        }
    }

    uint32_t active_mask = 0;
    if (info.flip_upgraded) {
        active_mask |= ipc::FlagForceFlipModel;
    }
    if (info.has_allow_tearing) {
        active_mask |= ipc::FlagAllowTearing;
    }
    if (active_mask != 0u) {
        g_active_flags.fetch_or(active_mask, std::memory_order_relaxed);
    }

    std::lock_guard<std::mutex> lock(g_track_mutex);
    auto it = g_tracked_swapchains.find(swap_chain);
    if (it != g_tracked_swapchains.end() && it->second.waitable_handle != nullptr) {
        CloseHandle(it->second.waitable_handle);
    }
    g_tracked_swapchains[swap_chain] = info;
}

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
    ipc::GraphicsApi api = static_cast<ipc::GraphicsApi>(g_detected_api.load(std::memory_order_relaxed));
    if (api == ipc::GraphicsApi::Unknown) {
        api = DetectSwapChainApi(swap_chain);
        if (api != ipc::GraphicsApi::Unknown) {
            g_detected_api.store(static_cast<uint32_t>(api), std::memory_order_relaxed);
        }
    }

    std::lock_guard<std::mutex> lock(g_pacer_mutex);

    const HookConfigSnapshot cfg = g_ipc.ReadConfig();
    if (cfg.config_sequence != g_last_config_seq) {
        g_last_config_seq = cfg.config_sequence;
        if (cfg.applies_to_this_process) {
            g_pacer.Configure(cfg.target_fps_num, cfg.target_fps_den, cfg.pacing_mode);
            g_current_pacing_mode.store(static_cast<uint32_t>(cfg.pacing_mode), std::memory_order_relaxed);
            g_want_allow_tearing.store((cfg.flags & ipc::FlagAllowTearing) != 0u, std::memory_order_relaxed);

            const bool overlay_enabled = (cfg.flags & ipc::FlagEnableOverlay) != 0u;
            g_overlay_state.SyncFromHostConfig(
                cfg.config_sequence,
                cfg.target_fps_num,
                cfg.target_fps_den,
                cfg.pacing_mode,
                overlay_enabled);
            if (overlay_enabled) {
                g_active_flags.fetch_or(ipc::FlagEnableOverlay, std::memory_order_relaxed);
            } else {
                g_active_flags.fetch_and(~ipc::FlagEnableOverlay, std::memory_order_relaxed);
            }
        } else {
            g_pacer.Configure(0, 1, ipc::PacingMode::HybridWait);
            g_current_pacing_mode.store(static_cast<uint32_t>(ipc::PacingMode::HybridWait), std::memory_order_relaxed);
            g_want_allow_tearing.store(false, std::memory_order_relaxed);
            g_overlay_state.SyncFromHostConfig(cfg.config_sequence, 0, 1, ipc::PacingMode::HybridWait, false);
            g_active_flags.fetch_and(~ipc::FlagEnableOverlay, std::memory_order_relaxed);
        }
    }

    g_pacer.Pace();

    const PacerTelemetry telemetry = g_pacer.Telemetry();
    if (telemetry.last_frametime_us > 0) {
        g_overlay_state.PushFrameTimeMs(static_cast<float>(telemetry.last_frametime_us) / 1000.0f);
    }

    const uint32_t flags_snapshot = g_active_flags.load(std::memory_order_relaxed);
    if (g_overlay_state.IsOverlayEnabled()) {
        bool config_changed = false;
        overlay::RenderFrame(swap_chain, api, telemetry, flags_snapshot, g_overlay_state, config_changed);
        if (config_changed) {
            g_pacer.Configure(
                g_overlay_state.TargetFpsNum(),
                g_overlay_state.TargetFpsDen(),
                g_overlay_state.PacingMode());
            g_current_pacing_mode.store(
                static_cast<uint32_t>(g_overlay_state.PacingMode()),
                std::memory_order_relaxed);
            g_ipc.WriteOverlayOverride(
                g_overlay_state.OverlayCommandSeq(),
                g_overlay_state.TargetFpsNum(),
                g_overlay_state.TargetFpsDen(),
                g_overlay_state.PacingMode(),
                g_overlay_state.HudMode(),
                g_overlay_state.IsMenuOpen());
        }
    }

    if (telemetry.frame_count == 1 || (telemetry.frame_count % 8) == 0) {
        g_ipc.WriteTelemetry(
            api,
            telemetry.frame_count,
            telemetry.last_frametime_us,
            telemetry.avg_fps_x100,
            flags_snapshot);
    }
}

void PreparePresentWaitAndFlags(IDXGISwapChain* self, UINT sync_interval, UINT& in_out_flags) {
    HANDLE owned_waitable = nullptr;
    bool has_allow_tearing = false;
    {
        std::lock_guard<std::mutex> lock(g_track_mutex);
        auto it = g_tracked_swapchains.find(self);
        if (it != g_tracked_swapchains.end()) {
            if (it->second.owns_waitable_object) {
                owned_waitable = it->second.waitable_handle;
            }
            has_allow_tearing = it->second.has_allow_tearing;
        }
    }

    if (owned_waitable != nullptr &&
        g_current_pacing_mode.load(std::memory_order_relaxed) == static_cast<uint32_t>(ipc::PacingMode::WaitableSwapChain)) {
        WaitForSingleObjectEx(owned_waitable, 50, FALSE);
    }

    OnPresentBoundary(self);

    if (has_allow_tearing &&
        self != nullptr &&
        sync_interval == 0u &&
        g_want_allow_tearing.load(std::memory_order_relaxed) &&
        (in_out_flags & (policy::kDxgiPresentTest | policy::kDxgiPresentAllowTearing)) == 0u) {
        BOOL is_fullscreen = FALSE;
        self->GetFullscreenState(&is_fullscreen, nullptr);
        if (policy::ShouldInjectPresentTearing(
                sync_interval,
                in_out_flags,
                has_allow_tearing,
                is_fullscreen != FALSE,
                true)) {
            in_out_flags |= DXGI_PRESENT_ALLOW_TEARING;
        }
    }
}

thread_local bool t_in_create_swapchain = false;

struct ScopedCreateGuard {
    bool active = false;
    ScopedCreateGuard() {
        if (!t_in_create_swapchain) {
            t_in_create_swapchain = true;
            active = true;
        }
    }
    ~ScopedCreateGuard() {
        if (active) {
            t_in_create_swapchain = false;
        }
    }
};

void STDMETHODCALLTYPE HookedExecuteCommandLists(
    ID3D12CommandQueue* self,
    UINT num_command_lists,
    ID3D12CommandList* const* command_lists) {
    if (!g_in_internal_create.load(std::memory_order_relaxed) && self != nullptr) {
        if (self->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT) {
            ID3D12Device* dev = nullptr;
            if (SUCCEEDED(self->GetDevice(__uuidof(ID3D12Device), reinterpret_cast<void**>(&dev))) && dev != nullptr) {
                overlay::RegisterD3D12CommandQueue(dev, self);
                dev->Release();
            }
        }
    }

    g_orig_execute_command_lists(self, num_command_lists, command_lists);
}

HRESULT STDMETHODCALLTYPE HookedPresent(IDXGISwapChain* self, UINT sync_interval, UINT flags) {
    PreparePresentWaitAndFlags(self, sync_interval, flags);
    return g_orig_present(self, sync_interval, flags);
}

HRESULT STDMETHODCALLTYPE HookedPresent1(
    IDXGISwapChain1* self,
    UINT sync_interval,
    UINT present_flags,
    const DXGI_PRESENT_PARAMETERS* present_parameters) {
    PreparePresentWaitAndFlags(self, sync_interval, present_flags);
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

    overlay::OnBeforeResizeBuffers(self);

    uint32_t injected_flags = 0;
    {
        std::lock_guard<std::mutex> lock(g_track_mutex);
        auto it = g_tracked_swapchains.find(self);
        if (it != g_tracked_swapchains.end()) {
            injected_flags = it->second.injected_flags;
        }
    }

    const UINT merged_flags = policy::ComputeResizeBuffersFlags(swap_chain_flags, injected_flags);
    return g_orig_resize_buffers(self, buffer_count, width, height, new_format, merged_flags);
}

HRESULT STDMETHODCALLTYPE HookedCreateSwapChain(
    IDXGIFactory* self,
    IUnknown* pDevice,
    DXGI_SWAP_CHAIN_DESC* pDesc,
    IDXGISwapChain** ppSwapChain) {
    TryRegisterD3D12QueueIfPresent(pDevice);

    if (g_in_internal_create.load(std::memory_order_relaxed) ||
        t_in_create_swapchain ||
        pDevice == nullptr ||
        pDesc == nullptr ||
        ppSwapChain == nullptr) {
        return g_orig_create_swapchain(self, pDevice, pDesc, ppSwapChain);
    }

    ScopedCreateGuard guard;

    const HookConfigSnapshot cfg = g_ipc.ReadConfig();
    if (!cfg.applies_to_this_process || !IsDirectX11Device(pDevice)) {
        return g_orig_create_swapchain(self, pDevice, pDesc, ppSwapChain);
    }

    bool is_srgb = false;
    const bool flip_compatible = IsFlipCompatibleFormat(pDesc->BufferDesc.Format, is_srgb);
    const bool current_is_flip = pDesc->SwapEffect == DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL ||
                                 pDesc->SwapEffect == DXGI_SWAP_EFFECT_FLIP_DISCARD;

    policy::SwapChainUpgradeRequest req{};
    req.is_dx11 = true;
    req.windowed = pDesc->Windowed != FALSE;
    req.sample_count = pDesc->SampleDesc.Count;
    req.buffer_count = pDesc->BufferCount;
    req.is_srgb_format = is_srgb;
    req.is_flip_compatible_format = flip_compatible;
    req.current_swap_effect_is_flip = current_is_flip;
    req.current_flags = pDesc->Flags;
    req.tearing_supported = QueryTearingSupport(self);
    req.want_flip_model = (cfg.flags & ipc::FlagForceFlipModel) != 0u;
    req.want_allow_tearing = (cfg.flags & ipc::FlagAllowTearing) != 0u;
    req.want_waitable_object = (cfg.pacing_mode == ipc::PacingMode::WaitableSwapChain);

    const policy::SwapChainUpgradeDecision decision = policy::EvaluateSwapChainUpgrade(req);
    if (!decision.should_upgrade) {
        return g_orig_create_swapchain(self, pDevice, pDesc, ppSwapChain);
    }

    DXGI_SWAP_CHAIN_DESC upgraded_desc = *pDesc;
    if (decision.use_flip_discard) {
        upgraded_desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    }
    upgraded_desc.BufferCount = decision.target_buffer_count;
    upgraded_desc.Flags |= decision.injected_flags_mask;

    HRESULT hr = g_orig_create_swapchain(self, pDevice, &upgraded_desc, ppSwapChain);
    if (SUCCEEDED(hr) && *ppSwapChain != nullptr) {
        TrackSwapChain(*ppSwapChain, decision, upgraded_desc.Flags);
        return hr;
    }

    // Retry unmodified descriptor so game startup never breaks if DXGI rejects the upgrade.
    return g_orig_create_swapchain(self, pDevice, pDesc, ppSwapChain);
}

HRESULT STDMETHODCALLTYPE HookedCreateSwapChainForHwnd(
    IDXGIFactory2* self,
    IUnknown* pDevice,
    HWND hWnd,
    const DXGI_SWAP_CHAIN_DESC1* pDesc,
    const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* pFullscreenDesc,
    IDXGIOutput* pRestrictToOutput,
    IDXGISwapChain1** ppSwapChain) {
    TryRegisterD3D12QueueIfPresent(pDevice);

    if (g_in_internal_create.load(std::memory_order_relaxed) ||
        t_in_create_swapchain ||
        pDevice == nullptr ||
        pDesc == nullptr ||
        ppSwapChain == nullptr) {
        return g_orig_create_swapchain_for_hwnd(self, pDevice, hWnd, pDesc, pFullscreenDesc, pRestrictToOutput, ppSwapChain);
    }

    ScopedCreateGuard guard;

    const HookConfigSnapshot cfg = g_ipc.ReadConfig();
    if (!cfg.applies_to_this_process || !IsDirectX11Device(pDevice)) {
        return g_orig_create_swapchain_for_hwnd(self, pDevice, hWnd, pDesc, pFullscreenDesc, pRestrictToOutput, ppSwapChain);
    }

    bool is_srgb = false;
    const bool flip_compatible = IsFlipCompatibleFormat(pDesc->Format, is_srgb);
    const bool current_is_flip = pDesc->SwapEffect == DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL ||
                                 pDesc->SwapEffect == DXGI_SWAP_EFFECT_FLIP_DISCARD;
    const bool windowed = (pFullscreenDesc == nullptr) || (pFullscreenDesc->Windowed != FALSE);

    policy::SwapChainUpgradeRequest req{};
    req.is_dx11 = true;
    req.windowed = windowed;
    req.sample_count = pDesc->SampleDesc.Count;
    req.buffer_count = pDesc->BufferCount;
    req.is_srgb_format = is_srgb;
    req.is_flip_compatible_format = flip_compatible;
    req.current_swap_effect_is_flip = current_is_flip;
    req.current_flags = pDesc->Flags;
    req.tearing_supported = QueryTearingSupport(self);
    req.want_flip_model = (cfg.flags & ipc::FlagForceFlipModel) != 0u;
    req.want_allow_tearing = (cfg.flags & ipc::FlagAllowTearing) != 0u;
    req.want_waitable_object = (cfg.pacing_mode == ipc::PacingMode::WaitableSwapChain);

    const policy::SwapChainUpgradeDecision decision = policy::EvaluateSwapChainUpgrade(req);
    if (!decision.should_upgrade) {
        return g_orig_create_swapchain_for_hwnd(self, pDevice, hWnd, pDesc, pFullscreenDesc, pRestrictToOutput, ppSwapChain);
    }

    DXGI_SWAP_CHAIN_DESC1 upgraded_desc = *pDesc;
    if (decision.use_flip_discard) {
        upgraded_desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    }
    upgraded_desc.BufferCount = decision.target_buffer_count;
    upgraded_desc.Flags |= decision.injected_flags_mask;

    HRESULT hr = g_orig_create_swapchain_for_hwnd(
        self, pDevice, hWnd, &upgraded_desc, pFullscreenDesc, pRestrictToOutput, ppSwapChain);
    if (SUCCEEDED(hr) && *ppSwapChain != nullptr) {
        TrackSwapChain(*ppSwapChain, decision, upgraded_desc.Flags);
        return hr;
    }

    // Retry unmodified descriptor on fallback.
    return g_orig_create_swapchain_for_hwnd(
        self, pDevice, hWnd, pDesc, pFullscreenDesc, pRestrictToOutput, ppSwapChain);
}

struct DxgiVtableAddresses {
    void* present = nullptr;
    void* resize_buffers = nullptr;
    void* present1 = nullptr;
    void* create_swapchain = nullptr;
    void* create_swapchain_for_hwnd = nullptr;
    void* d3d12_execute_command_lists = nullptr;
};

void ResolveD3D12ExecuteCommandLists(void*& out_addr) {
    out_addr = nullptr;

    ID3D12Device* d3d12_dev = nullptr;
    HRESULT hr = D3D12CreateDevice(
        nullptr,
        D3D_FEATURE_LEVEL_11_0,
        __uuidof(ID3D12Device),
        reinterpret_cast<void**>(&d3d12_dev));

    if (FAILED(hr)) {
        IDXGIFactory4* factory4 = nullptr;
        if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory4), reinterpret_cast<void**>(&factory4))) &&
            factory4 != nullptr) {
            IDXGIAdapter* warp_adapter = nullptr;
            if (SUCCEEDED(factory4->EnumWarpAdapter(__uuidof(IDXGIAdapter), reinterpret_cast<void**>(&warp_adapter))) &&
                warp_adapter != nullptr) {
                hr = D3D12CreateDevice(
                    warp_adapter,
                    D3D_FEATURE_LEVEL_11_0,
                    __uuidof(ID3D12Device),
                    reinterpret_cast<void**>(&d3d12_dev));
                warp_adapter->Release();
            }
            factory4->Release();
        }
    }

    if (SUCCEEDED(hr) && d3d12_dev != nullptr) {
        D3D12_COMMAND_QUEUE_DESC qdesc{};
        qdesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        qdesc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
        ID3D12CommandQueue* cmd_queue = nullptr;
        if (SUCCEEDED(d3d12_dev->CreateCommandQueue(
                &qdesc,
                __uuidof(ID3D12CommandQueue),
                reinterpret_cast<void**>(&cmd_queue))) &&
            cmd_queue != nullptr) {
            void** q_vtable = *reinterpret_cast<void***>(cmd_queue);
            // ID3D12CommandQueue::ExecuteCommandLists = vtable slot 10
            out_addr = q_vtable[10];
            cmd_queue->Release();
        }
        d3d12_dev->Release();
    }
}

bool ResolveDxgiVtable(DxgiVtableAddresses& out) {
    out = {};
    g_in_internal_create.store(true, std::memory_order_relaxed);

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
        g_in_internal_create.store(false, std::memory_order_relaxed);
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
        out.present = vtable[8];
        out.resize_buffers = vtable[13];

        IDXGISwapChain1* swap_chain1 = nullptr;
        if (SUCCEEDED(swap_chain->QueryInterface(__uuidof(IDXGISwapChain1), reinterpret_cast<void**>(&swap_chain1))) &&
            swap_chain1 != nullptr) {
            void** vtable1 = *reinterpret_cast<void***>(swap_chain1);
            // IDXGISwapChain1::Present1 = vtable slot 22
            out.present1 = vtable1[22];
            swap_chain1->Release();
        }

        IDXGIFactory* factory = nullptr;
        if (SUCCEEDED(swap_chain->GetParent(__uuidof(IDXGIFactory), reinterpret_cast<void**>(&factory))) &&
            factory != nullptr) {
            void** factory_vtable = *reinterpret_cast<void***>(factory);
            // IDXGIFactory::CreateSwapChain = vtable slot 10
            out.create_swapchain = factory_vtable[10];

            IDXGIFactory2* factory2 = nullptr;
            if (SUCCEEDED(factory->QueryInterface(__uuidof(IDXGIFactory2), reinterpret_cast<void**>(&factory2))) &&
                factory2 != nullptr) {
                void** factory2_vtable = *reinterpret_cast<void***>(factory2);
                // IDXGIFactory2::CreateSwapChainForHwnd = vtable slot 15
                out.create_swapchain_for_hwnd = factory2_vtable[15];
                factory2->Release();
            }
            factory->Release();
        }
    }

    if (out.create_swapchain == nullptr) {
        IDXGIFactory2* factory2 = nullptr;
        if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory2), reinterpret_cast<void**>(&factory2))) &&
            factory2 != nullptr) {
            void** factory2_vtable = *reinterpret_cast<void***>(factory2);
            out.create_swapchain = factory2_vtable[10];
            out.create_swapchain_for_hwnd = factory2_vtable[15];
            factory2->Release();
        }
    }

    if (swap_chain != nullptr) swap_chain->Release();
    if (context != nullptr) context->Release();
    if (device != nullptr) device->Release();

    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);

    ResolveD3D12ExecuteCommandLists(out.d3d12_execute_command_lists);
    g_in_internal_create.store(false, std::memory_order_relaxed);

    return out.present != nullptr;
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

    DxgiVtableAddresses addrs{};
    if (!ResolveDxgiVtable(addrs)) {
        MH_Uninitialize();
        g_initialized.store(false);
        return false;
    }

    if (MH_CreateHook(addrs.present, reinterpret_cast<void*>(&HookedPresent), reinterpret_cast<void**>(&g_orig_present)) != MH_OK) {
        MH_Uninitialize();
        g_initialized.store(false);
        return false;
    }

    if (addrs.resize_buffers != nullptr) {
        MH_CreateHook(addrs.resize_buffers, reinterpret_cast<void*>(&HookedResizeBuffers), reinterpret_cast<void**>(&g_orig_resize_buffers));
    }

    if (addrs.present1 != nullptr) {
        MH_CreateHook(addrs.present1, reinterpret_cast<void*>(&HookedPresent1), reinterpret_cast<void**>(&g_orig_present1));
    }

    if (addrs.create_swapchain != nullptr) {
        MH_CreateHook(addrs.create_swapchain, reinterpret_cast<void*>(&HookedCreateSwapChain), reinterpret_cast<void**>(&g_orig_create_swapchain));
    }

    if (addrs.create_swapchain_for_hwnd != nullptr) {
        MH_CreateHook(addrs.create_swapchain_for_hwnd, reinterpret_cast<void*>(&HookedCreateSwapChainForHwnd), reinterpret_cast<void**>(&g_orig_create_swapchain_for_hwnd));
    }

    if (addrs.d3d12_execute_command_lists != nullptr) {
        MH_CreateHook(addrs.d3d12_execute_command_lists, reinterpret_cast<void*>(&HookedExecuteCommandLists), reinterpret_cast<void**>(&g_orig_execute_command_lists));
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
    overlay::Shutdown();
    MH_Uninitialize();

    {
        std::lock_guard<std::mutex> lock(g_track_mutex);
        for (auto& [swap_chain, info] : g_tracked_swapchains) {
            if (info.waitable_handle != nullptr) {
                CloseHandle(info.waitable_handle);
            }
        }
        g_tracked_swapchains.clear();
    }

    g_ipc.Disconnect();
}

} // namespace consolemode::dxgi_hook
