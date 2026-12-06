#include "overlay_renderer.h"

#include <windows.h>
#include <d3d11.h>
#include <d3d12.h>
#include <dxgi1_4.h>

#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_dx12.h>
#include <imgui_impl_win32.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <unordered_map>
#include <vector>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(
    HWND hWnd,
    UINT msg,
    WPARAM wParam,
    LPARAM lParam);

namespace consolemode::overlay {

namespace {

enum class BackendKind {
    None,
    Dx11,
    Dx12
};

// Minimal dynamic XInput structs so we never statically link xinput.lib.
struct XInputGamepadRaw {
    WORD buttons;
    BYTE left_trigger;
    BYTE right_trigger;
    SHORT thumb_lx;
    SHORT thumb_ly;
    SHORT thumb_rx;
    SHORT thumb_ry;
};

struct XInputStateExRaw {
    DWORD packet_number;
    XInputGamepadRaw gamepad;
    DWORD reserved_ex;
};

using XInputGetStateFn = DWORD(WINAPI*)(DWORD user_index, XInputStateExRaw* state);

constexpr WORD kGamepadGuide = 0x0400u;
constexpr WORD kGamepadA = 0x1000u;
constexpr WORD kGamepadLB = 0x0100u;
constexpr WORD kGamepadRB = 0x0200u;
constexpr WORD kGamepadBack = 0x0020u;

struct SrvHeapAllocator {
    static constexpr size_t kCapacity = 8;
    D3D12_CPU_DESCRIPTOR_HANDLE cpu_start{};
    D3D12_GPU_DESCRIPTOR_HANDLE gpu_start{};
    UINT increment = 0;
    std::array<bool, kCapacity> used{};

    void Init(ID3D12Device* device, ID3D12DescriptorHeap* heap) {
        cpu_start = heap->GetCPUDescriptorHandleForHeapStart();
        gpu_start = heap->GetGPUDescriptorHandleForHeapStart();
        increment = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        used.fill(false);
    }

    void Alloc(D3D12_CPU_DESCRIPTOR_HANDLE* out_cpu, D3D12_GPU_DESCRIPTOR_HANDLE* out_gpu) {
        for (size_t i = 0; i < kCapacity; ++i) {
            if (!used[i]) {
                used[i] = true;
                out_cpu->ptr = cpu_start.ptr + (i * increment);
                out_gpu->ptr = gpu_start.ptr + (i * increment);
                return;
            }
        }
        *out_cpu = cpu_start;
        *out_gpu = gpu_start;
    }

    void Free(D3D12_CPU_DESCRIPTOR_HANDLE cpu, D3D12_GPU_DESCRIPTOR_HANDLE) {
        if (increment == 0 || cpu.ptr < cpu_start.ptr) {
            return;
        }
        const size_t idx = static_cast<size_t>((cpu.ptr - cpu_start.ptr) / increment);
        if (idx < kCapacity) {
            used[idx] = false;
        }
    }
};

struct Dx12FrameContext {
    ID3D12CommandAllocator* cmd_alloc = nullptr;
    ID3D12Resource* backbuffer = nullptr;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv{};
    UINT64 fence_value = 0;
};

// Dedicated leaf mutex for DX12 queue registry (never nested with g_overlay_mutex in reverse).
std::mutex g_dx12_queue_mutex;
std::unordered_map<ID3D12Device*, ID3D12CommandQueue*> g_dx12_queues;

std::mutex g_overlay_mutex;
std::mutex g_imgui_ctx_mutex;

BackendKind g_backend = BackendKind::None;
bool g_imgui_ctx_ready = false;
HWND g_hwnd = nullptr;
WNDPROC g_orig_wndproc = nullptr;

// Lock-free flags read by HookedWndProc
std::atomic<bool> g_menu_open_atomic{false};
std::atomic<bool> g_close_requested_atomic{false};
std::atomic<bool> g_want_capture_mouse{false};
std::atomic<bool> g_want_capture_keyboard{false};

// Dynamic XInput loader
HMODULE g_xinput_module = nullptr;
XInputGetStateFn g_xinput_get_state = nullptr;
bool g_xinput_loaded = false;

// DX11 backend state
ID3D11Device* g_dx11_device = nullptr;
ID3D11DeviceContext* g_dx11_context = nullptr;
ID3D11RenderTargetView* g_dx11_rtv = nullptr;

// DX12 backend state
ID3D12Device* g_dx12_device = nullptr;
ID3D12CommandQueue* g_dx12_active_queue = nullptr;
ID3D12DescriptorHeap* g_dx12_srv_heap = nullptr;
ID3D12DescriptorHeap* g_dx12_rtv_heap = nullptr;
ID3D12GraphicsCommandList* g_dx12_cmd_list = nullptr;
ID3D12Fence* g_dx12_fence = nullptr;
HANDLE g_dx12_fence_event = nullptr;
UINT64 g_dx12_fence_last_value = 0;
SrvHeapAllocator g_srv_allocator{};
std::vector<Dx12FrameContext> g_dx12_frames;

void EnsureXInputLoaded() {
    if (g_xinput_loaded) {
        return;
    }
    g_xinput_loaded = true;

    const wchar_t* candidates[] = { L"xinput1_4.dll", L"xinput9_1_0.dll", L"xinput1_3.dll" };
    for (const wchar_t* dll : candidates) {
        g_xinput_module = LoadLibraryW(dll);
        if (g_xinput_module != nullptr) {
            break;
        }
    }

    if (g_xinput_module != nullptr) {
        // Ordinal 100 is XInputGetStateEx which includes the Xbox Guide button (0x0400).
        g_xinput_get_state = reinterpret_cast<XInputGetStateFn>(
            GetProcAddress(g_xinput_module, reinterpret_cast<LPCSTR>(100)));
        if (g_xinput_get_state == nullptr) {
            g_xinput_get_state = reinterpret_cast<XInputGetStateFn>(
                GetProcAddress(g_xinput_module, "XInputGetState"));
        }
    }
}

bool PollControllerChord() {
    EnsureXInputLoaded();
    if (g_xinput_get_state == nullptr) {
        return false;
    }

    for (DWORD i = 0; i < 4; ++i) {
        XInputStateExRaw state{};
        if (g_xinput_get_state(i, &state) == ERROR_SUCCESS) {
            const WORD b = state.gamepad.buttons;
            const bool guide_a = (b & kGamepadGuide) == kGamepadGuide && (b & kGamepadA) == kGamepadA;
            const bool lb_rb_back = (b & (kGamepadLB | kGamepadRB | kGamepadBack)) == (kGamepadLB | kGamepadRB | kGamepadBack);
            if (guide_a || lb_rb_back) {
                return true;
            }
        }
    }
    return false;
}

bool PollKeyboardHotkey() {
    const HWND fg = GetForegroundWindow();
    if (fg == nullptr) {
        return false;
    }

    DWORD fg_pid = 0;
    GetWindowThreadProcessId(fg, &fg_pid);
    if (fg_pid != GetCurrentProcessId()) {
        return false;
    }

    const bool alt_down = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
    const bool insert_down = (GetAsyncKeyState(VK_INSERT) & 0x8000) != 0;
    return alt_down && insert_down;
}

LRESULT CALLBACK HookedWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (g_menu_open_atomic.load(std::memory_order_relaxed)) {
        if (msg == WM_KEYDOWN && wParam == VK_ESCAPE) {
            g_close_requested_atomic.store(true, std::memory_order_relaxed);
            return 0;
        }

        {
            std::lock_guard<std::mutex> lock(g_imgui_ctx_mutex);
            if (g_imgui_ctx_ready) {
                if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam)) {
                    return 1;
                }
            }
        }

        const bool is_mouse_msg = (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) || msg == WM_SETCURSOR;
        const bool is_key_msg = (msg >= WM_KEYFIRST && msg <= WM_KEYLAST) || msg == WM_CHAR;

        if (is_mouse_msg && g_want_capture_mouse.load(std::memory_order_relaxed)) {
            return 0;
        }
        if (is_key_msg && g_want_capture_keyboard.load(std::memory_order_relaxed)) {
            return 0;
        }
    }

    return CallWindowProcW(g_orig_wndproc, hWnd, msg, wParam, lParam);
}

void InstallWndProcIfNeeded(HWND hwnd) {
    if (hwnd == nullptr || hwnd == g_hwnd) {
        return;
    }

    if (g_hwnd != nullptr && g_orig_wndproc != nullptr && IsWindow(g_hwnd)) {
        if (GetWindowLongPtrW(g_hwnd, GWLP_WNDPROC) == reinterpret_cast<LONG_PTR>(&HookedWndProc)) {
            SetWindowLongPtrW(g_hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(g_orig_wndproc));
        }
    }

    g_hwnd = hwnd;
    g_orig_wndproc = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&HookedWndProc)));
}

void RemoveWndProcIfInstalled() {
    if (g_hwnd != nullptr && g_orig_wndproc != nullptr && IsWindow(g_hwnd)) {
        if (GetWindowLongPtrW(g_hwnd, GWLP_WNDPROC) == reinterpret_cast<LONG_PTR>(&HookedWndProc)) {
            SetWindowLongPtrW(g_hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(g_orig_wndproc));
        }
    }
    g_hwnd = nullptr;
    g_orig_wndproc = nullptr;
}

void ApplyConsoleModeDarkStyle() {
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 8.0f;
    style.ChildRounding = 6.0f;
    style.FrameRounding = 5.0f;
    style.GrabRounding = 4.0f;
    style.WindowPadding = ImVec2(12.0f, 10.0f);
    style.FramePadding = ImVec2(10.0f, 6.0f);
    style.ItemSpacing = ImVec2(8.0f, 6.0f);
    style.WindowBorderSize = 1.0f;

    ImVec4* colors = style.Colors;
    colors[ImGuiCol_WindowBg] = ImVec4(0.06f, 0.07f, 0.09f, 0.92f);
    colors[ImGuiCol_Border] = ImVec4(0.18f, 0.22f, 0.29f, 0.85f);
    colors[ImGuiCol_FrameBg] = ImVec4(0.11f, 0.13f, 0.17f, 1.00f);
    colors[ImGuiCol_FrameBgHovered] = ImVec4(0.16f, 0.20f, 0.27f, 1.00f);
    colors[ImGuiCol_Button] = ImVec4(0.14f, 0.17f, 0.22f, 1.00f);
    colors[ImGuiCol_ButtonHovered] = ImVec4(0.23f, 0.51f, 0.96f, 0.85f);
    colors[ImGuiCol_ButtonActive] = ImVec4(0.18f, 0.44f, 0.88f, 1.00f);
    colors[ImGuiCol_TitleBg] = ImVec4(0.08f, 0.09f, 0.12f, 1.00f);
    colors[ImGuiCol_TitleBgActive] = ImVec4(0.09f, 0.11f, 0.15f, 1.00f);
    colors[ImGuiCol_PlotLines] = ImVec4(0.06f, 0.73f, 0.51f, 1.00f);
    colors[ImGuiCol_Text] = ImVec4(0.95f, 0.96f, 0.98f, 1.00f);
}

void WaitForDx12Fence(UINT64 target_value) {
    if (g_dx12_fence == nullptr || g_dx12_fence_event == nullptr || target_value == 0) {
        return;
    }

    if (g_dx12_fence->GetCompletedValue() < target_value) {
        if (SUCCEEDED(g_dx12_fence->SetEventOnCompletion(target_value, g_dx12_fence_event))) {
            WaitForSingleObject(g_dx12_fence_event, 1000);
        }
    }
}

void ReleaseDx11Backbuffer() {
    if (g_dx11_rtv != nullptr) {
        g_dx11_rtv->Release();
        g_dx11_rtv = nullptr;
    }
}

void ReleaseDx12Backbuffers() {
    if (g_dx12_fence != nullptr && g_dx12_fence_last_value > 0) {
        WaitForDx12Fence(g_dx12_fence_last_value);
    }

    for (auto& frame : g_dx12_frames) {
        if (frame.backbuffer != nullptr) {
            frame.backbuffer->Release();
            frame.backbuffer = nullptr;
        }
    }

    if (g_dx12_rtv_heap != nullptr) {
        g_dx12_rtv_heap->Release();
        g_dx12_rtv_heap = nullptr;
    }
}

void CleanupBackendLocked() {
    {
        std::lock_guard<std::mutex> ctx_lock(g_imgui_ctx_mutex);
        if (g_imgui_ctx_ready) {
            if (g_backend == BackendKind::Dx11) {
                ImGui_ImplDX11_Shutdown();
            } else if (g_backend == BackendKind::Dx12) {
                ImGui_ImplDX12_Shutdown();
            }
            ImGui_ImplWin32_Shutdown();
            ImGui::DestroyContext();
            g_imgui_ctx_ready = false;
        }
    }

    RemoveWndProcIfInstalled();
    g_menu_open_atomic.store(false, std::memory_order_relaxed);
    g_want_capture_mouse.store(false, std::memory_order_relaxed);
    g_want_capture_keyboard.store(false, std::memory_order_relaxed);

    ReleaseDx11Backbuffer();
    if (g_dx11_context != nullptr) {
        g_dx11_context->Release();
        g_dx11_context = nullptr;
    }
    if (g_dx11_device != nullptr) {
        g_dx11_device->Release();
        g_dx11_device = nullptr;
    }

    ReleaseDx12Backbuffers();
    for (auto& frame : g_dx12_frames) {
        if (frame.cmd_alloc != nullptr) {
            frame.cmd_alloc->Release();
            frame.cmd_alloc = nullptr;
        }
    }
    g_dx12_frames.clear();

    if (g_dx12_cmd_list != nullptr) {
        g_dx12_cmd_list->Release();
        g_dx12_cmd_list = nullptr;
    }
    if (g_dx12_srv_heap != nullptr) {
        g_dx12_srv_heap->Release();
        g_dx12_srv_heap = nullptr;
    }
    if (g_dx12_fence != nullptr) {
        g_dx12_fence->Release();
        g_dx12_fence = nullptr;
    }
    if (g_dx12_fence_event != nullptr) {
        CloseHandle(g_dx12_fence_event);
        g_dx12_fence_event = nullptr;
    }
    if (g_dx12_device != nullptr) {
        g_dx12_device->Release();
        g_dx12_device = nullptr;
    }

    g_dx12_active_queue = nullptr;
    g_dx12_fence_last_value = 0;
    g_backend = BackendKind::None;
}

bool EnsureDx11Ready(IDXGISwapChain* swap_chain) {
    ID3D11Device* dev = nullptr;
    if (FAILED(swap_chain->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&dev))) || dev == nullptr) {
        return false;
    }

    if (g_backend == BackendKind::Dx11 && g_dx11_device != dev) {
        dev->Release();
        CleanupBackendLocked();
        if (FAILED(swap_chain->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&dev))) || dev == nullptr) {
            return false;
        }
    } else if (g_backend == BackendKind::Dx12) {
        dev->Release();
        CleanupBackendLocked();
        if (FAILED(swap_chain->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&dev))) || dev == nullptr) {
            return false;
        }
    }

    if (g_backend == BackendKind::None) {
        DXGI_SWAP_CHAIN_DESC desc{};
        if (FAILED(swap_chain->GetDesc(&desc)) || desc.OutputWindow == nullptr) {
            dev->Release();
            return false;
        }

        ID3D11DeviceContext* ctx = nullptr;
        dev->GetImmediateContext(&ctx);
        if (ctx == nullptr) {
            dev->Release();
            return false;
        }

        g_dx11_device = dev;
        g_dx11_context = ctx;
        g_backend = BackendKind::Dx11;

        InstallWndProcIfNeeded(desc.OutputWindow);

        bool init_ok = false;
        {
            std::lock_guard<std::mutex> ctx_lock(g_imgui_ctx_mutex);
            IMGUI_CHECKVERSION();
            ImGui::CreateContext();
            ImGuiIO& io = ImGui::GetIO();
            io.IniFilename = nullptr;
            io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
            ApplyConsoleModeDarkStyle();

            if (ImGui_ImplWin32_Init(desc.OutputWindow) && ImGui_ImplDX11_Init(g_dx11_device, g_dx11_context)) {
                g_imgui_ctx_ready = true;
                init_ok = true;
            }
        }
        if (!init_ok) {
            CleanupBackendLocked();
            return false;
        }
    } else {
        dev->Release();
    }

    if (g_dx11_rtv == nullptr) {
        ID3D11Texture2D* backbuffer = nullptr;
        if (SUCCEEDED(swap_chain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&backbuffer))) &&
            backbuffer != nullptr) {
            g_dx11_device->CreateRenderTargetView(backbuffer, nullptr, &g_dx11_rtv);
            backbuffer->Release();
        }
    }

    return g_dx11_rtv != nullptr;
}

bool EnsureDx12Ready(IDXGISwapChain* swap_chain) {
    ID3D12Device* dev = nullptr;
    if (FAILED(swap_chain->GetDevice(__uuidof(ID3D12Device), reinterpret_cast<void**>(&dev))) || dev == nullptr) {
        return false;
    }

    ID3D12CommandQueue* queue = nullptr;
    {
        std::lock_guard<std::mutex> q_lock(g_dx12_queue_mutex);
        auto it = g_dx12_queues.find(dev);
        if (it != g_dx12_queues.end()) {
            queue = it->second;
        }
    }

    if (queue == nullptr) {
        dev->Release();
        return false;
    }

    if (g_backend != BackendKind::None && (g_backend != BackendKind::Dx12 || g_dx12_device != dev)) {
        dev->Release();
        CleanupBackendLocked();
        if (FAILED(swap_chain->GetDevice(__uuidof(ID3D12Device), reinterpret_cast<void**>(&dev))) || dev == nullptr) {
            return false;
        }
    }

    DXGI_SWAP_CHAIN_DESC desc{};
    if (FAILED(swap_chain->GetDesc(&desc)) || desc.OutputWindow == nullptr || desc.BufferCount == 0) {
        dev->Release();
        return false;
    }

    if (g_backend == BackendKind::None) {
        g_dx12_device = dev;
        g_dx12_active_queue = queue;
        g_backend = BackendKind::Dx12;

        D3D12_DESCRIPTOR_HEAP_DESC srv_desc{};
        srv_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        srv_desc.NumDescriptors = static_cast<UINT>(SrvHeapAllocator::kCapacity);
        srv_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        if (FAILED(g_dx12_device->CreateDescriptorHeap(&srv_desc, __uuidof(ID3D12DescriptorHeap), reinterpret_cast<void**>(&g_dx12_srv_heap)))) {
            CleanupBackendLocked();
            return false;
        }
        g_srv_allocator.Init(g_dx12_device, g_dx12_srv_heap);

        if (FAILED(g_dx12_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), reinterpret_cast<void**>(&g_dx12_fence)))) {
            CleanupBackendLocked();
            return false;
        }
        g_dx12_fence_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (g_dx12_fence_event == nullptr) {
            CleanupBackendLocked();
            return false;
        }

        g_dx12_frames.resize(desc.BufferCount);
        for (UINT i = 0; i < desc.BufferCount; ++i) {
            if (FAILED(g_dx12_device->CreateCommandAllocator(
                    D3D12_COMMAND_LIST_TYPE_DIRECT,
                    __uuidof(ID3D12CommandAllocator),
                    reinterpret_cast<void**>(&g_dx12_frames[i].cmd_alloc)))) {
                CleanupBackendLocked();
                return false;
            }
        }

        if (FAILED(g_dx12_device->CreateCommandList(
                0,
                D3D12_COMMAND_LIST_TYPE_DIRECT,
                g_dx12_frames[0].cmd_alloc,
                nullptr,
                __uuidof(ID3D12GraphicsCommandList),
                reinterpret_cast<void**>(&g_dx12_cmd_list)))) {
            CleanupBackendLocked();
            return false;
        }
        g_dx12_cmd_list->Close();

        InstallWndProcIfNeeded(desc.OutputWindow);

        bool init_ok = false;
        {
            std::lock_guard<std::mutex> ctx_lock(g_imgui_ctx_mutex);
            IMGUI_CHECKVERSION();
            ImGui::CreateContext();
            ImGuiIO& io = ImGui::GetIO();
            io.IniFilename = nullptr;
            io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
            ApplyConsoleModeDarkStyle();

            if (ImGui_ImplWin32_Init(desc.OutputWindow)) {
                ImGui_ImplDX12_InitInfo init_info{};
                init_info.Device = g_dx12_device;
                init_info.CommandQueue = queue;
                init_info.NumFramesInFlight = static_cast<int>(desc.BufferCount);
                init_info.RTVFormat = desc.BufferDesc.Format;
                init_info.DSVFormat = DXGI_FORMAT_UNKNOWN;
                init_info.UserData = &g_srv_allocator;
                init_info.SrvDescriptorHeap = g_dx12_srv_heap;
                init_info.SrvDescriptorAllocFn = [](
                    ImGui_ImplDX12_InitInfo* info,
                    D3D12_CPU_DESCRIPTOR_HANDLE* out_cpu,
                    D3D12_GPU_DESCRIPTOR_HANDLE* out_gpu) {
                    static_cast<SrvHeapAllocator*>(info->UserData)->Alloc(out_cpu, out_gpu);
                };
                init_info.SrvDescriptorFreeFn = [](
                    ImGui_ImplDX12_InitInfo* info,
                    D3D12_CPU_DESCRIPTOR_HANDLE cpu,
                    D3D12_GPU_DESCRIPTOR_HANDLE gpu) {
                    static_cast<SrvHeapAllocator*>(info->UserData)->Free(cpu, gpu);
                };

                if (ImGui_ImplDX12_Init(&init_info)) {
                    g_imgui_ctx_ready = true;
                    init_ok = true;
                }
            }
        }
        if (!init_ok) {
            CleanupBackendLocked();
            return false;
        }
    } else {
        dev->Release();
        g_dx12_active_queue = queue;
    }

    if (g_dx12_rtv_heap == nullptr) {
        if (g_dx12_frames.size() != desc.BufferCount) {
            for (auto& frame : g_dx12_frames) {
                if (frame.cmd_alloc != nullptr) frame.cmd_alloc->Release();
            }
            g_dx12_frames.assign(desc.BufferCount, Dx12FrameContext{});
            for (UINT i = 0; i < desc.BufferCount; ++i) {
                if (FAILED(g_dx12_device->CreateCommandAllocator(
                        D3D12_COMMAND_LIST_TYPE_DIRECT,
                        __uuidof(ID3D12CommandAllocator),
                        reinterpret_cast<void**>(&g_dx12_frames[i].cmd_alloc)))) {
                    return false;
                }
            }
        }

        D3D12_DESCRIPTOR_HEAP_DESC rtv_desc{};
        rtv_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        rtv_desc.NumDescriptors = desc.BufferCount;
        rtv_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
        if (FAILED(g_dx12_device->CreateDescriptorHeap(&rtv_desc, __uuidof(ID3D12DescriptorHeap), reinterpret_cast<void**>(&g_dx12_rtv_heap)))) {
            return false;
        }

        const UINT rtv_inc = g_dx12_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        D3D12_CPU_DESCRIPTOR_HANDLE rtv_handle = g_dx12_rtv_heap->GetCPUDescriptorHandleForHeapStart();

        for (UINT i = 0; i < desc.BufferCount; ++i) {
            g_dx12_frames[i].rtv = rtv_handle;
            if (SUCCEEDED(swap_chain->GetBuffer(i, __uuidof(ID3D12Resource), reinterpret_cast<void**>(&g_dx12_frames[i].backbuffer))) &&
                g_dx12_frames[i].backbuffer != nullptr) {
                g_dx12_device->CreateRenderTargetView(g_dx12_frames[i].backbuffer, nullptr, rtv_handle);
            }
            rtv_handle.ptr += rtv_inc;
        }
    }

    return g_dx12_rtv_heap != nullptr && !g_dx12_frames.empty();
}

const char* ApiDisplayName(ipc::GraphicsApi api) {
    switch (api) {
        case ipc::GraphicsApi::DirectX11: return "DX11";
        case ipc::GraphicsApi::DirectX12: return "DX12";
        case ipc::GraphicsApi::Vulkan: return "Vulkan";
        case ipc::GraphicsApi::OpenGL: return "OpenGL";
        default: return "DXGI";
    }
}

void DrawPresetButton(
    const char* label,
    uint32_t fps_num,
    uint32_t fps_den,
    OverlayState& state,
    bool& config_changed) {
    const bool selected = (state.TargetFpsNum() == fps_num && state.TargetFpsDen() == fps_den);
    if (selected) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.23f, 0.51f, 0.96f, 1.00f));
    }
    if (ImGui::Button(label)) {
        state.ApplyPresetFps(fps_num, fps_den);
        config_changed = true;
    }
    if (selected) {
        ImGui::PopStyleColor();
    }
}

void DrawPacingButton(
    const char* label,
    ipc::PacingMode mode,
    OverlayState& state,
    bool& config_changed) {
    const bool selected = (state.PacingMode() == mode);
    if (selected) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.06f, 0.73f, 0.51f, 0.90f));
    }
    if (ImGui::Button(label)) {
        state.SetPacingMode(mode);
        config_changed = true;
    }
    if (selected) {
        ImGui::PopStyleColor();
    }
}

void DrawOverlayUi(
    ipc::GraphicsApi api,
    const PacerTelemetry& telemetry,
    uint32_t active_flags,
    OverlayState& state,
    bool& out_config_changed) {
    std::array<float, OverlayState::kHistoryCapacity> history{};
    const size_t history_count = state.CopyHistoryOrdered(history.data(), history.size());
    const float live_fps = static_cast<float>(telemetry.avg_fps_x100) / 100.0f;
    const float live_ms = static_cast<float>(telemetry.last_frametime_us) / 1000.0f;

    // 1. Top-Left Performance HUD (click-through)
    if (state.HudMode() != ipc::OverlayHudMode::Hidden) {
        ImGui::SetNextWindowPos(ImVec2(14.0f, 14.0f), ImGuiCond_Always);
        ImGui::SetNextWindowBgAlpha(0.75f);
        constexpr ImGuiWindowFlags kHudFlags =
            ImGuiWindowFlags_NoDecoration |
            ImGuiWindowFlags_AlwaysAutoResize |
            ImGuiWindowFlags_NoSavedSettings |
            ImGuiWindowFlags_NoFocusOnAppearing |
            ImGuiWindowFlags_NoNav |
            ImGuiWindowFlags_NoInputs;

        if (ImGui::Begin("##ConsoleModeHud", nullptr, kHudFlags)) {
            if (state.TargetFpsNum() > 0) {
                const double target_eff = static_cast<double>(state.TargetFpsNum()) /
                                          static_cast<double>(state.TargetFpsDen());
                ImGui::Text("ConsoleMode Pro | %s | %.1f FPS (Cap %.1f) | %.2f ms",
                    ApiDisplayName(api),
                    live_fps,
                    target_eff,
                    live_ms);
            } else {
                ImGui::Text("ConsoleMode Pro | %s | %.1f FPS (Uncapped) | %.2f ms",
                    ApiDisplayName(api),
                    live_fps,
                    live_ms);
            }

            if (history_count > 1) {
                const float plot_height = (state.HudMode() == ipc::OverlayHudMode::Graph) ? 54.0f : 26.0f;
                ImGui::PlotLines(
                    "##HudPlot",
                    history.data(),
                    static_cast<int>(history_count),
                    0,
                    nullptr,
                    0.0f,
                    50.0f,
                    ImVec2(270.0f, plot_height));
            }

            if (state.HudMode() == ipc::OverlayHudMode::Graph) {
                ImGui::Text("Avg: %.2f ms  |  P99: %.2f ms  |  Max: %.2f ms",
                    state.AvgMs(),
                    state.P99Ms(),
                    state.MaxMs());
            }
        }
        ImGui::End();
    }

    // 2. Right-Side Quick Access Menu
    if (state.IsMenuOpen()) {
        const ImGuiViewport* viewport = ImGui::GetMainViewport();
        const float win_width = 330.0f;
        ImGui::SetNextWindowPos(
            ImVec2(viewport->WorkPos.x + viewport->WorkSize.x - win_width - 18.0f, viewport->WorkPos.y + 18.0f),
            ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(win_width, 0.0f), ImGuiCond_Always);

        constexpr ImGuiWindowFlags kMenuFlags =
            ImGuiWindowFlags_NoCollapse |
            ImGuiWindowFlags_NoResize |
            ImGuiWindowFlags_NoSavedSettings;

        if (ImGui::Begin("ConsoleMode Pro  [Alt+Ins | Guide+A]", nullptr, kMenuFlags)) {
            ImGui::Text("API: %s   |   %.1f FPS   |   %.2f ms", ApiDisplayName(api), live_fps, live_ms);
            ImGui::Text("Avg: %.2f ms   P99: %.2f ms   Max: %.2f ms",
                state.AvgMs(),
                state.P99Ms(),
                state.MaxMs());

            if (history_count > 1) {
                ImGui::PlotLines(
                    "##MenuPlot",
                    history.data(),
                    static_cast<int>(history_count),
                    0,
                    nullptr,
                    0.0f,
                    50.0f,
                    ImVec2(-1.0f, 64.0f));
            }

            ImGui::Separator();
            ImGui::TextUnformatted("Target Frame Rate");
            DrawPresetButton("60 FPS", 60u, 1u, state, out_config_changed);
            ImGui::SameLine();
            DrawPresetButton("40 FPS", 40u, 1u, state, out_config_changed);
            ImGui::SameLine();
            DrawPresetButton("30 FPS", 30u, 1u, state, out_config_changed);
            ImGui::SameLine();
            DrawPresetButton("Uncapped", 0u, 1u, state, out_config_changed);

            if (ImGui::Button("Custom -1")) {
                state.AdjustCustomFps(-1);
                out_config_changed = true;
            }
            ImGui::SameLine();
            ImGui::Text(" %d FPS ", state.CustomFps());
            ImGui::SameLine();
            if (ImGui::Button("Custom +1")) {
                state.AdjustCustomFps(1);
                out_config_changed = true;
            }

            ImGui::Separator();
            ImGui::TextUnformatted("Frame Pacing Mode");
            DrawPacingButton("Hybrid", ipc::PacingMode::HybridWait, state, out_config_changed);
            ImGui::SameLine();
            DrawPacingButton("Waitable", ipc::PacingMode::WaitableSwapChain, state, out_config_changed);
            ImGui::SameLine();
            DrawPacingButton("Busy-Wait", ipc::PacingMode::BusyWait, state, out_config_changed);

            ImGui::Separator();
            ImGui::TextUnformatted("Performance HUD");
            if (ImGui::Button("Mini")) { state.SetHudMode(ipc::OverlayHudMode::Mini); }
            ImGui::SameLine();
            if (ImGui::Button("Graph")) { state.SetHudMode(ipc::OverlayHudMode::Graph); }
            ImGui::SameLine();
            if (ImGui::Button("Hidden")) { state.SetHudMode(ipc::OverlayHudMode::Hidden); }

            ImGui::Separator();
            const bool has_flip = (active_flags & ipc::FlagForceFlipModel) != 0u;
            const bool has_tearing = (active_flags & ipc::FlagAllowTearing) != 0u;
            ImGui::Text("SwapChain: %s  |  Tearing: %s",
                has_flip ? "Flip Model" : "Native",
                has_tearing ? "On" : "Off");

            if (ImGui::Button("Close Menu (Esc)", ImVec2(-1.0f, 0.0f))) {
                state.SetMenuOpen(false);
            }
        }
        ImGui::End();
    }
}

} // namespace

void RegisterD3D12CommandQueue(ID3D12Device* device, ID3D12CommandQueue* queue) {
    if (device == nullptr || queue == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_dx12_queue_mutex);
    g_dx12_queues[device] = queue;
}

void OnBeforeResizeBuffers(IDXGISwapChain*) {
    std::lock_guard<std::mutex> lock(g_overlay_mutex);
    if (g_backend == BackendKind::Dx11) {
        ReleaseDx11Backbuffer();
    } else if (g_backend == BackendKind::Dx12) {
        ReleaseDx12Backbuffers();
    }
}

void RenderFrame(
    IDXGISwapChain* swap_chain,
    ipc::GraphicsApi api,
    const PacerTelemetry& telemetry,
    uint32_t active_flags,
    OverlayState& state,
    bool& out_config_changed) {
    out_config_changed = false;
    if (swap_chain == nullptr || !state.IsOverlayEnabled()) {
        g_menu_open_atomic.store(false, std::memory_order_relaxed);
        return;
    }

    if (g_close_requested_atomic.exchange(false, std::memory_order_relaxed)) {
        state.SetMenuOpen(false);
    }

    const bool hotkey_down = PollKeyboardHotkey();
    const bool chord_down = PollControllerChord();
    state.UpdateToggleInputs(hotkey_down, chord_down);

    const bool menu_open = state.IsMenuOpen();
    g_menu_open_atomic.store(menu_open, std::memory_order_relaxed);

    if (!menu_open && state.HudMode() == ipc::OverlayHudMode::Hidden) {
        g_want_capture_mouse.store(false, std::memory_order_relaxed);
        g_want_capture_keyboard.store(false, std::memory_order_relaxed);
        return;
    }

    std::lock_guard<std::mutex> lock(g_overlay_mutex);

    bool ready = false;
    if (api == ipc::GraphicsApi::DirectX11) {
        ready = EnsureDx11Ready(swap_chain);
    } else if (api == ipc::GraphicsApi::DirectX12) {
        ready = EnsureDx12Ready(swap_chain);
    }
    if (!ready) {
        return;
    }

    {
        std::lock_guard<std::mutex> ctx_lock(g_imgui_ctx_mutex);
        if (!g_imgui_ctx_ready) {
            return;
        }

        if (g_backend == BackendKind::Dx11) {
            ImGui_ImplDX11_NewFrame();
        } else {
            ImGui_ImplDX12_NewFrame();
        }
        ImGui_ImplWin32_NewFrame();

        ImGuiIO& io = ImGui::GetIO();
        io.MouseDrawCursor = menu_open;

        ImGui::NewFrame();
        DrawOverlayUi(api, telemetry, active_flags, state, out_config_changed);
        ImGui::Render();

        g_menu_open_atomic.store(state.IsMenuOpen(), std::memory_order_relaxed);
        g_want_capture_mouse.store(state.IsMenuOpen() && io.WantCaptureMouse, std::memory_order_relaxed);
        g_want_capture_keyboard.store(state.IsMenuOpen() && io.WantCaptureKeyboard, std::memory_order_relaxed);
    }

    if (g_backend == BackendKind::Dx11) {
        ID3D11RenderTargetView* prev_rtv = nullptr;
        ID3D11DepthStencilView* prev_dsv = nullptr;
        g_dx11_context->OMGetRenderTargets(1, &prev_rtv, &prev_dsv);
        g_dx11_context->OMSetRenderTargets(1, &g_dx11_rtv, nullptr);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        g_dx11_context->OMSetRenderTargets(1, &prev_rtv, prev_dsv);
        if (prev_rtv != nullptr) prev_rtv->Release();
        if (prev_dsv != nullptr) prev_dsv->Release();
    } else if (g_backend == BackendKind::Dx12 && g_dx12_active_queue != nullptr) {
        IDXGISwapChain3* swap_chain3 = nullptr;
        if (FAILED(swap_chain->QueryInterface(__uuidof(IDXGISwapChain3), reinterpret_cast<void**>(&swap_chain3))) ||
            swap_chain3 == nullptr) {
            return;
        }
        const UINT backbuffer_idx = swap_chain3->GetCurrentBackBufferIndex();
        swap_chain3->Release();

        if (backbuffer_idx >= g_dx12_frames.size()) {
            return;
        }

        Dx12FrameContext& frame = g_dx12_frames[backbuffer_idx];
        if (frame.backbuffer == nullptr || frame.cmd_alloc == nullptr) {
            return;
        }

        WaitForDx12Fence(frame.fence_value);
        if (FAILED(frame.cmd_alloc->Reset())) {
            return;
        }
        if (FAILED(g_dx12_cmd_list->Reset(frame.cmd_alloc, nullptr))) {
            return;
        }

        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
        barrier.Transition.pResource = frame.backbuffer;
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
        g_dx12_cmd_list->ResourceBarrier(1, &barrier);

        g_dx12_cmd_list->OMSetRenderTargets(1, &frame.rtv, FALSE, nullptr);
        g_dx12_cmd_list->SetDescriptorHeaps(1, &g_dx12_srv_heap);
        ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), g_dx12_cmd_list);

        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
        g_dx12_cmd_list->ResourceBarrier(1, &barrier);

        if (SUCCEEDED(g_dx12_cmd_list->Close())) {
            ID3D12CommandList* cmd_lists[] = { g_dx12_cmd_list };
            g_dx12_active_queue->ExecuteCommandLists(1, cmd_lists);
            frame.fence_value = ++g_dx12_fence_last_value;
            g_dx12_active_queue->Signal(g_dx12_fence, frame.fence_value);
        }
    }
}

void Shutdown() {
    {
        std::lock_guard<std::mutex> lock(g_overlay_mutex);
        CleanupBackendLocked();
    }
    {
        std::lock_guard<std::mutex> q_lock(g_dx12_queue_mutex);
        g_dx12_queues.clear();
    }
    if (g_xinput_module != nullptr) {
        FreeLibrary(g_xinput_module);
        g_xinput_module = nullptr;
        g_xinput_get_state = nullptr;
        g_xinput_loaded = false;
    }
}

} // namespace consolemode::overlay
