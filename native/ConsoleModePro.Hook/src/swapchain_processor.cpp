#include "swapchain_processor.h"
#include "swapchain_shaders.h"
#include "consolemode/frame_gen_policy.h"

#include <windows.h>
#include <d3d11.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>

#include <algorithm>
#include <cstring>
#include <mutex>
#include <unordered_map>

namespace consolemode::swapchain_processor {

namespace {

template <typename T>
void SafeRelease(T*& ptr) {
    if (ptr != nullptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

HRESULT CompileShaderFromSource(
    const char* source,
    const char* entry_point,
    const char* target,
    ID3DBlob** out_blob) {
    if (source == nullptr || entry_point == nullptr || target == nullptr || out_blob == nullptr) {
        return E_INVALIDARG;
    }

    *out_blob = nullptr;
    UINT flags = D3DCOMPILE_ENABLE_STRICTNESS;
#ifdef NDEBUG
    flags |= D3DCOMPILE_OPTIMIZATION_LEVEL3;
#endif
    return D3DCompile(
        source,
        std::strlen(source),
        nullptr,
        nullptr,
        nullptr,
        entry_point,
        target,
        flags,
        0,
        out_blob,
        nullptr);
}

struct alignas(16) DimsConstants {
    uint32_t x = 0;
    uint32_t y = 0;
    uint32_t z = 0;
    uint32_t w = 0;
};

struct alignas(16) PostConstants {
    float inv_w = 0.0f;
    float inv_h = 0.0f;
    float sharpness = 0.0f;
    float mode = 0.0f;
};

constexpr D3D12_RESOURCE_STATES kShaderReadState =
    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE |
    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

// ============================================================================
// DX11 Backend State
// ============================================================================

struct Dx11State {
    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;

    ID3D11ComputeShader* cs_luma = nullptr;
    ID3D11ComputeShader* cs_motion = nullptr;
    ID3D11VertexShader* vs_fullscreen = nullptr;
    ID3D11PixelShader* ps_composite = nullptr;

    ID3D11Buffer* cb_dims = nullptr;
    ID3D11Buffer* cb_post = nullptr;
    ID3D11SamplerState* linear_sampler = nullptr;
    ID3D11RasterizerState* raster_state = nullptr;
    ID3D11DepthStencilState* depth_state = nullptr;
    ID3D11BlendState* blend_state = nullptr;

    UINT width = 0;
    UINT height = 0;
    UINT luma_w = 0;
    UINT luma_h = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;

    ID3D11Texture2D* history_tex[2] = {};
    ID3D11ShaderResourceView* history_srv[2] = {};

    ID3D11Texture2D* luma_tex[2] = {};
    ID3D11ShaderResourceView* luma_srv[2] = {};
    ID3D11UnorderedAccessView* luma_uav[2] = {};

    ID3D11Texture2D* motion_tex = nullptr;
    ID3D11ShaderResourceView* motion_srv = nullptr;
    ID3D11UnorderedAccessView* motion_uav = nullptr;

    int curr_slot = 0;
    bool primed = false;

    void ReleaseSizeResources() {
        for (int i = 0; i < 2; ++i) {
            SafeRelease(history_srv[i]);
            SafeRelease(history_tex[i]);
            SafeRelease(luma_srv[i]);
            SafeRelease(luma_uav[i]);
            SafeRelease(luma_tex[i]);
        }
        SafeRelease(motion_srv);
        SafeRelease(motion_uav);
        SafeRelease(motion_tex);
        width = 0;
        height = 0;
        luma_w = 0;
        luma_h = 0;
        format = DXGI_FORMAT_UNKNOWN;
        curr_slot = 0;
        primed = false;
    }

    void ReleaseAll() {
        ReleaseSizeResources();
        SafeRelease(cs_luma);
        SafeRelease(cs_motion);
        SafeRelease(vs_fullscreen);
        SafeRelease(ps_composite);
        SafeRelease(cb_dims);
        SafeRelease(cb_post);
        SafeRelease(linear_sampler);
        SafeRelease(raster_state);
        SafeRelease(depth_state);
        SafeRelease(blend_state);
        SafeRelease(context);
        SafeRelease(device);
    }
};

class D3D11StateGuard {
public:
    explicit D3D11StateGuard(ID3D11DeviceContext* ctx) : ctx_(ctx) {
        if (ctx_ == nullptr) {
            return;
        }
        ctx_->AddRef();

        ctx_->VSGetShader(&vs_, nullptr, nullptr);
        ctx_->PSGetShader(&ps_, nullptr, nullptr);
        ctx_->CSGetShader(&cs_, nullptr, nullptr);
        ctx_->CSGetShaderResources(0, 2, cs_srvs_);
        ctx_->CSGetUnorderedAccessViews(0, 1, &cs_uav_);
        ctx_->CSGetConstantBuffers(0, 1, &cs_cb_);
        ctx_->PSGetShaderResources(0, 3, ps_srvs_);
        ctx_->PSGetConstantBuffers(0, 1, &ps_cb_);
        ctx_->PSGetSamplers(0, 1, &ps_sampler_);
        ctx_->IAGetPrimitiveTopology(&topology_);
        ctx_->IAGetInputLayout(&input_layout_);
        ctx_->RSGetState(&rs_state_);
        ctx_->RSGetViewports(&num_viewports_, viewports_);
        ctx_->RSGetScissorRects(&num_scissors_, scissors_);
        ctx_->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs_, &dsv_);
        ctx_->OMGetBlendState(&blend_state_, blend_factor_, &sample_mask_);
        ctx_->OMGetDepthStencilState(&depth_state_, &stencil_ref_);
    }

    ~D3D11StateGuard() {
        if (ctx_ == nullptr) {
            return;
        }

        ID3D11UnorderedAccessView* null_uav = nullptr;
        ctx_->CSSetUnorderedAccessViews(0, 1, &null_uav, nullptr);

        ctx_->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs_, dsv_);
        ctx_->OMSetBlendState(blend_state_, blend_factor_, sample_mask_);
        ctx_->OMSetDepthStencilState(depth_state_, stencil_ref_);
        ctx_->RSSetState(rs_state_);
        ctx_->RSSetViewports(num_viewports_, viewports_);
        ctx_->RSSetScissorRects(num_scissors_, scissors_);
        ctx_->IASetPrimitiveTopology(topology_);
        ctx_->IASetInputLayout(input_layout_);
        ctx_->PSSetShader(ps_, nullptr, 0);
        ctx_->PSSetShaderResources(0, 3, ps_srvs_);
        ctx_->PSSetConstantBuffers(0, 1, &ps_cb_);
        ctx_->PSSetSamplers(0, 1, &ps_sampler_);
        ctx_->VSSetShader(vs_, nullptr, 0);
        ctx_->CSSetShader(cs_, nullptr, 0);
        ctx_->CSSetShaderResources(0, 2, cs_srvs_);
        ctx_->CSSetConstantBuffers(0, 1, &cs_cb_);
        ctx_->CSSetUnorderedAccessViews(0, 1, &cs_uav_, nullptr);

        for (auto*& rtv : rtvs_) SafeRelease(rtv);
        SafeRelease(dsv_);
        SafeRelease(blend_state_);
        SafeRelease(depth_state_);
        SafeRelease(rs_state_);
        SafeRelease(input_layout_);
        SafeRelease(ps_sampler_);
        SafeRelease(ps_cb_);
        for (auto*& s : ps_srvs_) SafeRelease(s);
        SafeRelease(cs_cb_);
        SafeRelease(cs_uav_);
        for (auto*& s : cs_srvs_) SafeRelease(s);
        SafeRelease(cs_);
        SafeRelease(ps_);
        SafeRelease(vs_);
        SafeRelease(ctx_);
    }

    D3D11StateGuard(const D3D11StateGuard&) = delete;
    D3D11StateGuard& operator=(const D3D11StateGuard&) = delete;

private:
    ID3D11DeviceContext* ctx_ = nullptr;
    ID3D11VertexShader* vs_ = nullptr;
    ID3D11PixelShader* ps_ = nullptr;
    ID3D11ComputeShader* cs_ = nullptr;
    ID3D11ShaderResourceView* cs_srvs_[2] = {};
    ID3D11UnorderedAccessView* cs_uav_ = nullptr;
    ID3D11Buffer* cs_cb_ = nullptr;
    ID3D11ShaderResourceView* ps_srvs_[3] = {};
    ID3D11Buffer* ps_cb_ = nullptr;
    ID3D11SamplerState* ps_sampler_ = nullptr;
    D3D11_PRIMITIVE_TOPOLOGY topology_ = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    ID3D11InputLayout* input_layout_ = nullptr;
    ID3D11RasterizerState* rs_state_ = nullptr;
    UINT num_viewports_ = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    D3D11_VIEWPORT viewports_[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = {};
    UINT num_scissors_ = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    D3D11_RECT scissors_[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = {};
    ID3D11RenderTargetView* rtvs_[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
    ID3D11DepthStencilView* dsv_ = nullptr;
    ID3D11BlendState* blend_state_ = nullptr;
    FLOAT blend_factor_[4] = {};
    UINT sample_mask_ = 0xFFFFFFFFu;
    ID3D11DepthStencilState* depth_state_ = nullptr;
    UINT stencil_ref_ = 0;
};

// ============================================================================
// DX12 Backend State
// ============================================================================

struct Dx12State {
    ID3D12Device* device = nullptr;
    ID3D12CommandQueue* queue = nullptr;

    ID3D12CommandAllocator* cmd_allocs[2] = {};
    uint64_t alloc_fences[2] = {};
    uint32_t alloc_idx = 0;
    ID3D12GraphicsCommandList* cmd_list = nullptr;

    ID3D12Fence* fence = nullptr;
    HANDLE fence_event = nullptr;
    uint64_t fence_value = 0;

    ID3D12DescriptorHeap* srv_heap = nullptr; // 16 slots: 0..1 hist SRV, 2..3 luma SRV, 4..5 luma UAV, 6 motion SRV, 7 motion UAV
    ID3D12DescriptorHeap* rtv_heap = nullptr; // 1 slot for transient backbuffer RTV
    UINT srv_inc = 0;

    ID3D12RootSignature* cs_root_sig = nullptr;
    ID3D12RootSignature* gfx_root_sig = nullptr;
    ID3D12PipelineState* pso_luma = nullptr;
    ID3D12PipelineState* pso_motion = nullptr;
    ID3D12PipelineState* pso_composite = nullptr;
    DXGI_FORMAT pso_rtv_format = DXGI_FORMAT_UNKNOWN;

    ID3DBlob* vs_blob = nullptr;
    ID3DBlob* ps_blob = nullptr;

    UINT width = 0;
    UINT height = 0;
    UINT luma_w = 0;
    UINT luma_h = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;

    ID3D12Resource* history_res[2] = {};
    D3D12_RESOURCE_STATES history_state[2] = { D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COMMON };

    ID3D12Resource* luma_res[2] = {};
    D3D12_RESOURCE_STATES luma_state[2] = { D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COMMON };

    ID3D12Resource* motion_res = nullptr;
    D3D12_RESOURCE_STATES motion_state = D3D12_RESOURCE_STATE_COMMON;

    int curr_slot = 0;
    bool primed = false;

    void WaitForFenceValue(uint64_t target_value) {
        if (fence == nullptr || target_value == 0 || fence->GetCompletedValue() >= target_value) {
            return;
        }
        if (fence_event != nullptr && SUCCEEDED(fence->SetEventOnCompletion(target_value, fence_event))) {
            WaitForSingleObject(fence_event, 2000);
        }
    }

    void WaitForGpuIdle() {
        if (queue != nullptr && fence != nullptr) {
            const uint64_t target = ++fence_value;
            if (SUCCEEDED(queue->Signal(fence, target))) {
                WaitForFenceValue(target);
            }
        }
        alloc_fences[0] = 0;
        alloc_fences[1] = 0;
    }

    void ReleaseSizeResources() {
        WaitForGpuIdle();
        for (int i = 0; i < 2; ++i) {
            SafeRelease(history_res[i]);
            history_state[i] = D3D12_RESOURCE_STATE_COMMON;
            SafeRelease(luma_res[i]);
            luma_state[i] = D3D12_RESOURCE_STATE_COMMON;
        }
        SafeRelease(motion_res);
        motion_state = D3D12_RESOURCE_STATE_COMMON;
        width = 0;
        height = 0;
        luma_w = 0;
        luma_h = 0;
        format = DXGI_FORMAT_UNKNOWN;
        curr_slot = 0;
        primed = false;
    }

    void ReleaseAll() {
        ReleaseSizeResources();
        SafeRelease(pso_composite);
        pso_rtv_format = DXGI_FORMAT_UNKNOWN;
        SafeRelease(pso_motion);
        SafeRelease(pso_luma);
        SafeRelease(gfx_root_sig);
        SafeRelease(cs_root_sig);
        SafeRelease(vs_blob);
        SafeRelease(ps_blob);
        SafeRelease(cmd_list);
        SafeRelease(cmd_allocs[0]);
        SafeRelease(cmd_allocs[1]);
        SafeRelease(srv_heap);
        SafeRelease(rtv_heap);
        SafeRelease(fence);
        if (fence_event != nullptr) {
            CloseHandle(fence_event);
            fence_event = nullptr;
        }
        fence_value = 0;
        queue = nullptr;
        SafeRelease(device);
    }

    D3D12_CPU_DESCRIPTOR_HANDLE SrvCpu(UINT slot) const {
        D3D12_CPU_DESCRIPTOR_HANDLE h = srv_heap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += static_cast<SIZE_T>(slot) * srv_inc;
        return h;
    }

    D3D12_GPU_DESCRIPTOR_HANDLE SrvGpu(UINT slot) const {
        D3D12_GPU_DESCRIPTOR_HANDLE h = srv_heap->GetGPUDescriptorHandleForHeapStart();
        h.ptr += static_cast<UINT64>(slot) * srv_inc;
        return h;
    }
};

std::mutex g_proc_mutex;
std::mutex g_dx12_queue_mutex;
std::unordered_map<ID3D12Device*, ID3D12CommandQueue*> g_dx12_queues;

Dx11State g_dx11;
Dx12State g_dx12;

// ============================================================================
// DX11 Implementation Helpers
// ============================================================================

bool EnsureDx11DeviceInitialized(ID3D11Device* dev) {
    if (dev == nullptr) {
        return false;
    }

    if (g_dx11.device == dev && g_dx11.ps_composite != nullptr) {
        return true;
    }

    if (g_dx11.device != nullptr) {
        g_dx11.ReleaseAll();
    }

    g_dx11.device = dev;
    g_dx11.device->AddRef();
    g_dx11.device->GetImmediateContext(&g_dx11.context);
    if (g_dx11.context == nullptr) {
        g_dx11.ReleaseAll();
        return false;
    }

    ID3DBlob* cs_luma_blob = nullptr;
    ID3DBlob* cs_motion_blob = nullptr;
    ID3DBlob* vs_blob = nullptr;
    ID3DBlob* ps_blob = nullptr;

    if (FAILED(CompileShaderFromSource(swapchain_shaders::kDownsampleLumaCsHlsl, "CS_DownsampleLuma", "cs_5_0", &cs_luma_blob)) ||
        FAILED(CompileShaderFromSource(swapchain_shaders::kBlockMatchMotionCsHlsl, "CS_BlockMatchMotion", "cs_5_0", &cs_motion_blob)) ||
        FAILED(CompileShaderFromSource(swapchain_shaders::kFullscreenCompositeHlsl, "VS_Fullscreen", "vs_5_0", &vs_blob)) ||
        FAILED(CompileShaderFromSource(swapchain_shaders::kFullscreenCompositeHlsl, "PS_Composite", "ps_5_0", &ps_blob))) {
        SafeRelease(cs_luma_blob);
        SafeRelease(cs_motion_blob);
        SafeRelease(vs_blob);
        SafeRelease(ps_blob);
        g_dx11.ReleaseAll();
        return false;
    }

    HRESULT hr = S_OK;
    hr |= g_dx11.device->CreateComputeShader(cs_luma_blob->GetBufferPointer(), cs_luma_blob->GetBufferSize(), nullptr, &g_dx11.cs_luma);
    hr |= g_dx11.device->CreateComputeShader(cs_motion_blob->GetBufferPointer(), cs_motion_blob->GetBufferSize(), nullptr, &g_dx11.cs_motion);
    hr |= g_dx11.device->CreateVertexShader(vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(), nullptr, &g_dx11.vs_fullscreen);
    hr |= g_dx11.device->CreatePixelShader(ps_blob->GetBufferPointer(), ps_blob->GetBufferSize(), nullptr, &g_dx11.ps_composite);

    SafeRelease(cs_luma_blob);
    SafeRelease(cs_motion_blob);
    SafeRelease(vs_blob);
    SafeRelease(ps_blob);

    if (FAILED(hr)) {
        g_dx11.ReleaseAll();
        return false;
    }

    D3D11_BUFFER_DESC cb_desc{};
    cb_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cb_desc.Usage = D3D11_USAGE_DEFAULT;
    cb_desc.ByteWidth = sizeof(DimsConstants);
    hr |= g_dx11.device->CreateBuffer(&cb_desc, nullptr, &g_dx11.cb_dims);
    cb_desc.ByteWidth = sizeof(PostConstants);
    hr |= g_dx11.device->CreateBuffer(&cb_desc, nullptr, &g_dx11.cb_post);

    D3D11_SAMPLER_DESC samp_desc{};
    samp_desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    samp_desc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp_desc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp_desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp_desc.MaxLOD = D3D11_FLOAT32_MAX;
    hr |= g_dx11.device->CreateSamplerState(&samp_desc, &g_dx11.linear_sampler);

    D3D11_RASTERIZER_DESC rs_desc{};
    rs_desc.FillMode = D3D11_FILL_SOLID;
    rs_desc.CullMode = D3D11_CULL_NONE;
    rs_desc.DepthClipEnable = FALSE;
    hr |= g_dx11.device->CreateRasterizerState(&rs_desc, &g_dx11.raster_state);

    D3D11_DEPTH_STENCIL_DESC ds_desc{};
    ds_desc.DepthEnable = FALSE;
    ds_desc.StencilEnable = FALSE;
    hr |= g_dx11.device->CreateDepthStencilState(&ds_desc, &g_dx11.depth_state);

    D3D11_BLEND_DESC blend_desc{};
    blend_desc.RenderTarget[0].BlendEnable = FALSE;
    blend_desc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    hr |= g_dx11.device->CreateBlendState(&blend_desc, &g_dx11.blend_state);

    if (FAILED(hr)) {
        g_dx11.ReleaseAll();
        return false;
    }

    return true;
}

bool EnsureDx11SizeResources(UINT width, UINT height, DXGI_FORMAT format) {
    if (g_dx11.width == width && g_dx11.height == height && g_dx11.format == format &&
        g_dx11.history_srv[0] != nullptr && g_dx11.history_srv[1] != nullptr) {
        return true;
    }

    g_dx11.ReleaseSizeResources();
    g_dx11.width = width;
    g_dx11.height = height;
    g_dx11.format = format;
    g_dx11.luma_w = std::max(1u, (width + 3u) / 4u);
    g_dx11.luma_h = std::max(1u, (height + 3u) / 4u);

    D3D11_TEXTURE2D_DESC hist_desc{};
    hist_desc.Width = width;
    hist_desc.Height = height;
    hist_desc.MipLevels = 1;
    hist_desc.ArraySize = 1;
    hist_desc.Format = format;
    hist_desc.SampleDesc.Count = 1;
    hist_desc.Usage = D3D11_USAGE_DEFAULT;
    hist_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_TEXTURE2D_DESC luma_desc{};
    luma_desc.Width = g_dx11.luma_w;
    luma_desc.Height = g_dx11.luma_h;
    luma_desc.MipLevels = 1;
    luma_desc.ArraySize = 1;
    luma_desc.Format = DXGI_FORMAT_R16_FLOAT;
    luma_desc.SampleDesc.Count = 1;
    luma_desc.Usage = D3D11_USAGE_DEFAULT;
    luma_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;

    for (int i = 0; i < 2; ++i) {
        if (FAILED(g_dx11.device->CreateTexture2D(&hist_desc, nullptr, &g_dx11.history_tex[i])) ||
            FAILED(g_dx11.device->CreateShaderResourceView(g_dx11.history_tex[i], nullptr, &g_dx11.history_srv[i]))) {
            g_dx11.ReleaseSizeResources();
            return false;
        }
        if (FAILED(g_dx11.device->CreateTexture2D(&luma_desc, nullptr, &g_dx11.luma_tex[i])) ||
            FAILED(g_dx11.device->CreateShaderResourceView(g_dx11.luma_tex[i], nullptr, &g_dx11.luma_srv[i])) ||
            FAILED(g_dx11.device->CreateUnorderedAccessView(g_dx11.luma_tex[i], nullptr, &g_dx11.luma_uav[i]))) {
            g_dx11.ReleaseSizeResources();
            return false;
        }
    }

    D3D11_TEXTURE2D_DESC motion_desc = luma_desc;
    motion_desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    if (FAILED(g_dx11.device->CreateTexture2D(&motion_desc, nullptr, &g_dx11.motion_tex)) ||
        FAILED(g_dx11.device->CreateShaderResourceView(g_dx11.motion_tex, nullptr, &g_dx11.motion_srv)) ||
        FAILED(g_dx11.device->CreateUnorderedAccessView(g_dx11.motion_tex, nullptr, &g_dx11.motion_uav))) {
        g_dx11.ReleaseSizeResources();
        return false;
    }

    return true;
}

void DrawDx11CompositePass(
    ID3D11Texture2D* backbuffer,
    ID3D11ShaderResourceView* prev_srv,
    ID3D11ShaderResourceView* curr_srv,
    ID3D11ShaderResourceView* motion_srv,
    float sharpness,
    float mode) {
    ID3D11RenderTargetView* rtv = nullptr;
    if (FAILED(g_dx11.device->CreateRenderTargetView(backbuffer, nullptr, &rtv)) || rtv == nullptr) {
        return;
    }

    const PostConstants post{
        1.0f / static_cast<float>(g_dx11.width),
        1.0f / static_cast<float>(g_dx11.height),
        sharpness,
        mode
    };
    g_dx11.context->UpdateSubresource(g_dx11.cb_post, 0, nullptr, &post, 0, 0);

    D3D11_VIEWPORT vp{};
    vp.Width = static_cast<FLOAT>(g_dx11.width);
    vp.Height = static_cast<FLOAT>(g_dx11.height);
    vp.MaxDepth = 1.0f;

    D3D11_RECT scissor{ 0, 0, static_cast<LONG>(g_dx11.width), static_cast<LONG>(g_dx11.height) };

    const float zero_factor[4] = {};
    g_dx11.context->OMSetRenderTargets(1, &rtv, nullptr);
    g_dx11.context->OMSetBlendState(g_dx11.blend_state, zero_factor, 0xFFFFFFFFu);
    g_dx11.context->OMSetDepthStencilState(g_dx11.depth_state, 0);
    g_dx11.context->RSSetState(g_dx11.raster_state);
    g_dx11.context->RSSetViewports(1, &vp);
    g_dx11.context->RSSetScissorRects(1, &scissor);
    g_dx11.context->IASetInputLayout(nullptr);
    g_dx11.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g_dx11.context->VSSetShader(g_dx11.vs_fullscreen, nullptr, 0);
    g_dx11.context->PSSetShader(g_dx11.ps_composite, nullptr, 0);
    g_dx11.context->PSSetConstantBuffers(0, 1, &g_dx11.cb_post);
    g_dx11.context->PSSetSamplers(0, 1, &g_dx11.linear_sampler);

    ID3D11ShaderResourceView* srvs[3] = { prev_srv, curr_srv, motion_srv };
    g_dx11.context->PSSetShaderResources(0, 3, srvs);
    g_dx11.context->Draw(3, 0);

    ID3D11ShaderResourceView* null_srvs[3] = {};
    g_dx11.context->PSSetShaderResources(0, 3, null_srvs);
    SafeRelease(rtv);
}

void DispatchDx11LumaAndMotion(int curr_slot, bool run_motion) {
    ID3D11ShaderResourceView* null_srvs[3] = {};
    g_dx11.context->PSSetShaderResources(0, 3, null_srvs);

    const UINT groups_x = (g_dx11.luma_w + 7u) / 8u;
    const UINT groups_y = (g_dx11.luma_h + 7u) / 8u;

    const DimsConstants luma_dims{ g_dx11.width, g_dx11.height, g_dx11.luma_w, g_dx11.luma_h };
    g_dx11.context->UpdateSubresource(g_dx11.cb_dims, 0, nullptr, &luma_dims, 0, 0);
    g_dx11.context->CSSetShader(g_dx11.cs_luma, nullptr, 0);
    g_dx11.context->CSSetConstantBuffers(0, 1, &g_dx11.cb_dims);
    ID3D11ShaderResourceView* luma_in[2] = { g_dx11.history_srv[curr_slot], nullptr };
    g_dx11.context->CSSetShaderResources(0, 2, luma_in);
    g_dx11.context->CSSetUnorderedAccessViews(0, 1, &g_dx11.luma_uav[curr_slot], nullptr);
    g_dx11.context->Dispatch(groups_x, groups_y, 1);

    ID3D11UnorderedAccessView* null_uav = nullptr;
    g_dx11.context->CSSetUnorderedAccessViews(0, 1, &null_uav, nullptr);
    g_dx11.context->CSSetShaderResources(0, 2, null_srvs);

    if (run_motion) {
        const int prev_slot = 1 - curr_slot;
        const DimsConstants mot_dims{ g_dx11.luma_w, g_dx11.luma_h, 0u, 0u };
        g_dx11.context->UpdateSubresource(g_dx11.cb_dims, 0, nullptr, &mot_dims, 0, 0);
        g_dx11.context->CSSetShader(g_dx11.cs_motion, nullptr, 0);
        g_dx11.context->CSSetConstantBuffers(0, 1, &g_dx11.cb_dims);
        ID3D11ShaderResourceView* mot_in[2] = { g_dx11.luma_srv[prev_slot], g_dx11.luma_srv[curr_slot] };
        g_dx11.context->CSSetShaderResources(0, 2, mot_in);
        g_dx11.context->CSSetUnorderedAccessViews(0, 1, &g_dx11.motion_uav, nullptr);
        g_dx11.context->Dispatch(groups_x, groups_y, 1);

        g_dx11.context->CSSetUnorderedAccessViews(0, 1, &null_uav, nullptr);
        g_dx11.context->CSSetShaderResources(0, 2, null_srvs);
    }
}

bool Dx11AcquireBackbuffer(IDXGISwapChain* swap_chain, ID3D11Device*& out_dev, ID3D11Texture2D*& out_bb, D3D11_TEXTURE2D_DESC& out_desc) {
    out_dev = nullptr;
    out_bb = nullptr;
    out_desc = {};

    if (FAILED(swap_chain->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&out_dev))) || out_dev == nullptr) {
        return false;
    }
    if (FAILED(swap_chain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&out_bb))) || out_bb == nullptr) {
        SafeRelease(out_dev);
        return false;
    }

    out_bb->GetDesc(&out_desc);
    if (!policy::IsBackbufferEligibleForPostProcess(
            static_cast<uint32_t>(out_desc.Format),
            out_desc.Width,
            out_desc.Height,
            out_desc.SampleDesc.Count)) {
        SafeRelease(out_bb);
        SafeRelease(out_dev);
        return false;
    }

    return true;
}

// ============================================================================
// DX12 Implementation Helpers
// ============================================================================

ID3D12CommandQueue* FindD3D12Queue(ID3D12Device* dev) {
    std::lock_guard<std::mutex> lock(g_dx12_queue_mutex);
    auto it = g_dx12_queues.find(dev);
    return it != g_dx12_queues.end() ? it->second : nullptr;
}

void TransitionResource(
    ID3D12GraphicsCommandList* cmd,
    ID3D12Resource* res,
    D3D12_RESOURCE_STATES& in_out_state,
    D3D12_RESOURCE_STATES target_state) {
    if (res == nullptr || in_out_state == target_state) {
        return;
    }

    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = res;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = in_out_state;
    b.Transition.StateAfter = target_state;
    cmd->ResourceBarrier(1, &b);
    in_out_state = target_state;
}

void UavBarrier(ID3D12GraphicsCommandList* cmd, ID3D12Resource* res) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    b.UAV.pResource = res;
    cmd->ResourceBarrier(1, &b);
}

bool EnsureDx12DeviceInitialized(ID3D12Device* dev, ID3D12CommandQueue* queue) {
    if (dev == nullptr || queue == nullptr) {
        return false;
    }

    if (g_dx12.device == dev && g_dx12.pso_luma != nullptr) {
        g_dx12.queue = queue;
        return true;
    }

    if (g_dx12.device != nullptr) {
        g_dx12.ReleaseAll();
    }

    g_dx12.device = dev;
    g_dx12.device->AddRef();
    g_dx12.queue = queue;
    g_dx12.srv_inc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    D3D12_DESCRIPTOR_HEAP_DESC srv_desc{};
    srv_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    srv_desc.NumDescriptors = 16;
    srv_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(dev->CreateDescriptorHeap(&srv_desc, __uuidof(ID3D12DescriptorHeap), reinterpret_cast<void**>(&g_dx12.srv_heap)))) {
        g_dx12.ReleaseAll();
        return false;
    }

    D3D12_DESCRIPTOR_HEAP_DESC rtv_desc{};
    rtv_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtv_desc.NumDescriptors = 1;
    rtv_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    if (FAILED(dev->CreateDescriptorHeap(&rtv_desc, __uuidof(ID3D12DescriptorHeap), reinterpret_cast<void**>(&g_dx12.rtv_heap)))) {
        g_dx12.ReleaseAll();
        return false;
    }

    if (FAILED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), reinterpret_cast<void**>(&g_dx12.fence)))) {
        g_dx12.ReleaseAll();
        return false;
    }
    g_dx12.fence_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (g_dx12.fence_event == nullptr) {
        g_dx12.ReleaseAll();
        return false;
    }

    for (int i = 0; i < 2; ++i) {
        if (FAILED(dev->CreateCommandAllocator(
                D3D12_COMMAND_LIST_TYPE_DIRECT,
                __uuidof(ID3D12CommandAllocator),
                reinterpret_cast<void**>(&g_dx12.cmd_allocs[i])))) {
            g_dx12.ReleaseAll();
            return false;
        }
    }

    if (FAILED(dev->CreateCommandList(
            0,
            D3D12_COMMAND_LIST_TYPE_DIRECT,
            g_dx12.cmd_allocs[0],
            nullptr,
            __uuidof(ID3D12GraphicsCommandList),
            reinterpret_cast<void**>(&g_dx12.cmd_list)))) {
        g_dx12.ReleaseAll();
        return false;
    }
    g_dx12.cmd_list->Close();

    // Compute root signature: b0 (4x 32-bit), t0 table (1 SRV), t1 table (1 SRV), u0 table (1 UAV)
    D3D12_DESCRIPTOR_RANGE cs_ranges[3]{};
    cs_ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    cs_ranges[0].NumDescriptors = 1;
    cs_ranges[0].BaseShaderRegister = 0;
    cs_ranges[0].OffsetInDescriptorsFromTableStart = 0;

    cs_ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    cs_ranges[1].NumDescriptors = 1;
    cs_ranges[1].BaseShaderRegister = 1;
    cs_ranges[1].OffsetInDescriptorsFromTableStart = 0;

    cs_ranges[2].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    cs_ranges[2].NumDescriptors = 1;
    cs_ranges[2].BaseShaderRegister = 0;
    cs_ranges[2].OffsetInDescriptorsFromTableStart = 0;

    D3D12_ROOT_PARAMETER cs_params[4]{};
    cs_params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    cs_params[0].Constants.Num32BitValues = 4;
    cs_params[0].Constants.ShaderRegister = 0;
    cs_params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    for (int i = 0; i < 3; ++i) {
        cs_params[1 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        cs_params[1 + i].DescriptorTable.NumDescriptorRanges = 1;
        cs_params[1 + i].DescriptorTable.pDescriptorRanges = &cs_ranges[i];
        cs_params[1 + i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    }

    D3D12_ROOT_SIGNATURE_DESC cs_rs_desc{};
    cs_rs_desc.NumParameters = 4;
    cs_rs_desc.pParameters = cs_params;

    ID3DBlob* sig_blob = nullptr;
    ID3DBlob* err_blob = nullptr;
    if (FAILED(D3D12SerializeRootSignature(&cs_rs_desc, D3D_ROOT_SIGNATURE_VERSION_1, &sig_blob, &err_blob)) ||
        FAILED(dev->CreateRootSignature(0, sig_blob->GetBufferPointer(), sig_blob->GetBufferSize(), __uuidof(ID3D12RootSignature), reinterpret_cast<void**>(&g_dx12.cs_root_sig)))) {
        SafeRelease(sig_blob);
        SafeRelease(err_blob);
        g_dx12.ReleaseAll();
        return false;
    }
    SafeRelease(sig_blob);
    SafeRelease(err_blob);

    // Graphics root signature: b0 (4x 32-bit), t0, t1, t2 tables, plus static linear clamp sampler s0
    D3D12_DESCRIPTOR_RANGE gfx_ranges[3]{};
    for (UINT i = 0; i < 3; ++i) {
        gfx_ranges[i].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        gfx_ranges[i].NumDescriptors = 1;
        gfx_ranges[i].BaseShaderRegister = i;
        gfx_ranges[i].OffsetInDescriptorsFromTableStart = 0;
    }

    D3D12_ROOT_PARAMETER gfx_params[4]{};
    gfx_params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    gfx_params[0].Constants.Num32BitValues = 4;
    gfx_params[0].Constants.ShaderRegister = 0;
    gfx_params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

    for (int i = 0; i < 3; ++i) {
        gfx_params[1 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        gfx_params[1 + i].DescriptorTable.NumDescriptorRanges = 1;
        gfx_params[1 + i].DescriptorTable.pDescriptorRanges = &gfx_ranges[i];
        gfx_params[1 + i].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    }

    D3D12_STATIC_SAMPLER_DESC static_samp{};
    static_samp.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    static_samp.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    static_samp.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    static_samp.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    static_samp.MaxLOD = D3D12_FLOAT32_MAX;
    static_samp.ShaderRegister = 0;
    static_samp.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

    D3D12_ROOT_SIGNATURE_DESC gfx_rs_desc{};
    gfx_rs_desc.NumParameters = 4;
    gfx_rs_desc.pParameters = gfx_params;
    gfx_rs_desc.NumStaticSamplers = 1;
    gfx_rs_desc.pStaticSamplers = &static_samp;

    if (FAILED(D3D12SerializeRootSignature(&gfx_rs_desc, D3D_ROOT_SIGNATURE_VERSION_1, &sig_blob, &err_blob)) ||
        FAILED(dev->CreateRootSignature(0, sig_blob->GetBufferPointer(), sig_blob->GetBufferSize(), __uuidof(ID3D12RootSignature), reinterpret_cast<void**>(&g_dx12.gfx_root_sig)))) {
        SafeRelease(sig_blob);
        SafeRelease(err_blob);
        g_dx12.ReleaseAll();
        return false;
    }
    SafeRelease(sig_blob);
    SafeRelease(err_blob);

    ID3DBlob* luma_blob = nullptr;
    ID3DBlob* motion_blob = nullptr;
    if (FAILED(CompileShaderFromSource(swapchain_shaders::kDownsampleLumaCsHlsl, "CS_DownsampleLuma", "cs_5_0", &luma_blob)) ||
        FAILED(CompileShaderFromSource(swapchain_shaders::kBlockMatchMotionCsHlsl, "CS_BlockMatchMotion", "cs_5_0", &motion_blob)) ||
        FAILED(CompileShaderFromSource(swapchain_shaders::kFullscreenCompositeHlsl, "VS_Fullscreen", "vs_5_0", &g_dx12.vs_blob)) ||
        FAILED(CompileShaderFromSource(swapchain_shaders::kFullscreenCompositeHlsl, "PS_Composite", "ps_5_0", &g_dx12.ps_blob))) {
        SafeRelease(luma_blob);
        SafeRelease(motion_blob);
        g_dx12.ReleaseAll();
        return false;
    }

    D3D12_COMPUTE_PIPELINE_STATE_DESC cs_pso_desc{};
    cs_pso_desc.pRootSignature = g_dx12.cs_root_sig;
    cs_pso_desc.CS = { luma_blob->GetBufferPointer(), luma_blob->GetBufferSize() };
    HRESULT hr_cs1 = dev->CreateComputePipelineState(&cs_pso_desc, __uuidof(ID3D12PipelineState), reinterpret_cast<void**>(&g_dx12.pso_luma));

    cs_pso_desc.CS = { motion_blob->GetBufferPointer(), motion_blob->GetBufferSize() };
    HRESULT hr_cs2 = dev->CreateComputePipelineState(&cs_pso_desc, __uuidof(ID3D12PipelineState), reinterpret_cast<void**>(&g_dx12.pso_motion));

    SafeRelease(luma_blob);
    SafeRelease(motion_blob);

    if (FAILED(hr_cs1) || FAILED(hr_cs2)) {
        g_dx12.ReleaseAll();
        return false;
    }

    return true;
}

bool EnsureDx12CompositePso(DXGI_FORMAT format) {
    if (g_dx12.pso_composite != nullptr && g_dx12.pso_rtv_format == format) {
        return true;
    }

    g_dx12.WaitForGpuIdle();
    SafeRelease(g_dx12.pso_composite);
    g_dx12.pso_rtv_format = DXGI_FORMAT_UNKNOWN;

    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso_desc{};
    pso_desc.pRootSignature = g_dx12.gfx_root_sig;
    pso_desc.VS = { g_dx12.vs_blob->GetBufferPointer(), g_dx12.vs_blob->GetBufferSize() };
    pso_desc.PS = { g_dx12.ps_blob->GetBufferPointer(), g_dx12.ps_blob->GetBufferSize() };
    pso_desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pso_desc.SampleMask = UINT_MAX;
    pso_desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pso_desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pso_desc.DepthStencilState.DepthEnable = FALSE;
    pso_desc.DepthStencilState.StencilEnable = FALSE;
    pso_desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pso_desc.NumRenderTargets = 1;
    pso_desc.RTVFormats[0] = format;
    pso_desc.SampleDesc.Count = 1;

    if (FAILED(g_dx12.device->CreateGraphicsPipelineState(&pso_desc, __uuidof(ID3D12PipelineState), reinterpret_cast<void**>(&g_dx12.pso_composite)))) {
        return false;
    }

    g_dx12.pso_rtv_format = format;
    return true;
}

bool EnsureDx12SizeResources(UINT width, UINT height, DXGI_FORMAT format) {
    if (!EnsureDx12CompositePso(format)) {
        return false;
    }

    if (g_dx12.width == width && g_dx12.height == height && g_dx12.format == format &&
        g_dx12.history_res[0] != nullptr && g_dx12.motion_res != nullptr) {
        return true;
    }

    g_dx12.ReleaseSizeResources();
    g_dx12.width = width;
    g_dx12.height = height;
    g_dx12.format = format;
    g_dx12.luma_w = std::max(1u, (width + 3u) / 4u);
    g_dx12.luma_h = std::max(1u, (height + 3u) / 4u);

    D3D12_HEAP_PROPERTIES default_heap{};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;

    D3D12_RESOURCE_DESC hist_desc{};
    hist_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    hist_desc.Width = width;
    hist_desc.Height = height;
    hist_desc.DepthOrArraySize = 1;
    hist_desc.MipLevels = 1;
    hist_desc.Format = format;
    hist_desc.SampleDesc.Count = 1;
    hist_desc.Flags = D3D12_RESOURCE_FLAG_NONE;

    D3D12_RESOURCE_DESC luma_desc = hist_desc;
    luma_desc.Width = g_dx12.luma_w;
    luma_desc.Height = g_dx12.luma_h;
    luma_desc.Format = DXGI_FORMAT_R16_FLOAT;
    luma_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

    D3D12_RESOURCE_DESC motion_desc = luma_desc;
    motion_desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;

    for (int i = 0; i < 2; ++i) {
        if (FAILED(g_dx12.device->CreateCommittedResource(
                &default_heap,
                D3D12_HEAP_FLAG_NONE,
                &hist_desc,
                D3D12_RESOURCE_STATE_COMMON,
                nullptr,
                __uuidof(ID3D12Resource),
                reinterpret_cast<void**>(&g_dx12.history_res[i])))) {
            g_dx12.ReleaseSizeResources();
            return false;
        }
        g_dx12.history_state[i] = D3D12_RESOURCE_STATE_COMMON;

        D3D12_SHADER_RESOURCE_VIEW_DESC srv_desc{};
        srv_desc.Format = format;
        srv_desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srv_desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv_desc.Texture2D.MipLevels = 1;
        g_dx12.device->CreateShaderResourceView(g_dx12.history_res[i], &srv_desc, g_dx12.SrvCpu(static_cast<UINT>(i)));

        if (FAILED(g_dx12.device->CreateCommittedResource(
                &default_heap,
                D3D12_HEAP_FLAG_NONE,
                &luma_desc,
                D3D12_RESOURCE_STATE_COMMON,
                nullptr,
                __uuidof(ID3D12Resource),
                reinterpret_cast<void**>(&g_dx12.luma_res[i])))) {
            g_dx12.ReleaseSizeResources();
            return false;
        }
        g_dx12.luma_state[i] = D3D12_RESOURCE_STATE_COMMON;

        srv_desc.Format = DXGI_FORMAT_R16_FLOAT;
        g_dx12.device->CreateShaderResourceView(g_dx12.luma_res[i], &srv_desc, g_dx12.SrvCpu(2u + static_cast<UINT>(i)));

        D3D12_UNORDERED_ACCESS_VIEW_DESC uav_desc{};
        uav_desc.Format = DXGI_FORMAT_R16_FLOAT;
        uav_desc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        g_dx12.device->CreateUnorderedAccessView(g_dx12.luma_res[i], nullptr, &uav_desc, g_dx12.SrvCpu(4u + static_cast<UINT>(i)));
    }

    if (FAILED(g_dx12.device->CreateCommittedResource(
            &default_heap,
            D3D12_HEAP_FLAG_NONE,
            &motion_desc,
            D3D12_RESOURCE_STATE_COMMON,
            nullptr,
            __uuidof(ID3D12Resource),
            reinterpret_cast<void**>(&g_dx12.motion_res)))) {
        g_dx12.ReleaseSizeResources();
        return false;
    }
    g_dx12.motion_state = D3D12_RESOURCE_STATE_COMMON;

    D3D12_SHADER_RESOURCE_VIEW_DESC m_srv{};
    m_srv.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    m_srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    m_srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    m_srv.Texture2D.MipLevels = 1;
    g_dx12.device->CreateShaderResourceView(g_dx12.motion_res, &m_srv, g_dx12.SrvCpu(6u));

    D3D12_UNORDERED_ACCESS_VIEW_DESC m_uav{};
    m_uav.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    m_uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    g_dx12.device->CreateUnorderedAccessView(g_dx12.motion_res, nullptr, &m_uav, g_dx12.SrvCpu(7u));

    return true;
}

bool BeginDx12CommandList(ID3D12GraphicsCommandList*& out_cmd, uint32_t& out_alloc_idx) {
    out_alloc_idx = g_dx12.alloc_idx;
    g_dx12.alloc_idx = (g_dx12.alloc_idx + 1u) % 2u;

    g_dx12.WaitForFenceValue(g_dx12.alloc_fences[out_alloc_idx]);
    if (FAILED(g_dx12.cmd_allocs[out_alloc_idx]->Reset())) {
        return false;
    }
    if (FAILED(g_dx12.cmd_list->Reset(g_dx12.cmd_allocs[out_alloc_idx], nullptr))) {
        return false;
    }

    ID3D12DescriptorHeap* heaps[] = { g_dx12.srv_heap };
    g_dx12.cmd_list->SetDescriptorHeaps(1, heaps);
    out_cmd = g_dx12.cmd_list;
    return true;
}

void SubmitDx12CommandList(uint32_t alloc_idx) {
    if (SUCCEEDED(g_dx12.cmd_list->Close())) {
        ID3D12CommandList* lists[] = { g_dx12.cmd_list };
        g_dx12.queue->ExecuteCommandLists(1, lists);
        const uint64_t val = ++g_dx12.fence_value;
        if (SUCCEEDED(g_dx12.queue->Signal(g_dx12.fence, val))) {
            g_dx12.alloc_fences[alloc_idx] = val;
        }
    }
}

void EmitDx12CompositeDraw(
    ID3D12GraphicsCommandList* cmd,
    ID3D12Resource* backbuffer,
    UINT prev_hist_slot,
    UINT curr_hist_slot,
    float sharpness,
    float mode) {
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = g_dx12.rtv_heap->GetCPUDescriptorHandleForHeapStart();
    g_dx12.device->CreateRenderTargetView(backbuffer, nullptr, rtv);

    D3D12_VIEWPORT vp{};
    vp.Width = static_cast<FLOAT>(g_dx12.width);
    vp.Height = static_cast<FLOAT>(g_dx12.height);
    vp.MaxDepth = 1.0f;
    D3D12_RECT scissor{ 0, 0, static_cast<LONG>(g_dx12.width), static_cast<LONG>(g_dx12.height) };

    const PostConstants post{
        1.0f / static_cast<float>(g_dx12.width),
        1.0f / static_cast<float>(g_dx12.height),
        sharpness,
        mode
    };

    cmd->SetPipelineState(g_dx12.pso_composite);
    cmd->SetGraphicsRootSignature(g_dx12.gfx_root_sig);
    cmd->SetGraphicsRoot32BitConstants(0, 4, &post, 0);
    cmd->SetGraphicsRootDescriptorTable(1, g_dx12.SrvGpu(prev_hist_slot));
    cmd->SetGraphicsRootDescriptorTable(2, g_dx12.SrvGpu(curr_hist_slot));
    cmd->SetGraphicsRootDescriptorTable(3, g_dx12.SrvGpu(6u));
    cmd->RSSetViewports(1, &vp);
    cmd->RSSetScissorRects(1, &scissor);
    cmd->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    cmd->DrawInstanced(3, 1, 0, 0);
}

void EmitDx12LumaAndMotion(ID3D12GraphicsCommandList* cmd, int curr_slot, bool run_motion) {
    const UINT groups_x = (g_dx12.luma_w + 7u) / 8u;
    const UINT groups_y = (g_dx12.luma_h + 7u) / 8u;

    TransitionResource(cmd, g_dx12.history_res[curr_slot], g_dx12.history_state[curr_slot], kShaderReadState);
    TransitionResource(cmd, g_dx12.luma_res[curr_slot], g_dx12.luma_state[curr_slot], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

    const DimsConstants luma_dims{ g_dx12.width, g_dx12.height, g_dx12.luma_w, g_dx12.luma_h };
    cmd->SetPipelineState(g_dx12.pso_luma);
    cmd->SetComputeRootSignature(g_dx12.cs_root_sig);
    cmd->SetComputeRoot32BitConstants(0, 4, &luma_dims, 0);
    cmd->SetComputeRootDescriptorTable(1, g_dx12.SrvGpu(static_cast<UINT>(curr_slot)));
    cmd->SetComputeRootDescriptorTable(2, g_dx12.SrvGpu(static_cast<UINT>(curr_slot)));
    cmd->SetComputeRootDescriptorTable(3, g_dx12.SrvGpu(4u + static_cast<UINT>(curr_slot)));
    cmd->Dispatch(groups_x, groups_y, 1);

    UavBarrier(cmd, g_dx12.luma_res[curr_slot]);
    TransitionResource(cmd, g_dx12.luma_res[curr_slot], g_dx12.luma_state[curr_slot], kShaderReadState);

    if (run_motion) {
        const int prev_slot = 1 - curr_slot;
        TransitionResource(cmd, g_dx12.luma_res[prev_slot], g_dx12.luma_state[prev_slot], kShaderReadState);
        TransitionResource(cmd, g_dx12.motion_res, g_dx12.motion_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

        const DimsConstants mot_dims{ g_dx12.luma_w, g_dx12.luma_h, 0u, 0u };
        cmd->SetPipelineState(g_dx12.pso_motion);
        cmd->SetComputeRootSignature(g_dx12.cs_root_sig);
        cmd->SetComputeRoot32BitConstants(0, 4, &mot_dims, 0);
        cmd->SetComputeRootDescriptorTable(1, g_dx12.SrvGpu(2u + static_cast<UINT>(prev_slot)));
        cmd->SetComputeRootDescriptorTable(2, g_dx12.SrvGpu(2u + static_cast<UINT>(curr_slot)));
        cmd->SetComputeRootDescriptorTable(3, g_dx12.SrvGpu(7u));
        cmd->Dispatch(groups_x, groups_y, 1);

        UavBarrier(cmd, g_dx12.motion_res);
        TransitionResource(cmd, g_dx12.motion_res, g_dx12.motion_state, kShaderReadState);
    }
}

bool Dx12AcquireBackbuffer(
    IDXGISwapChain* swap_chain,
    ID3D12Device*& out_dev,
    ID3D12CommandQueue*& out_queue,
    ID3D12Resource*& out_bb,
    D3D12_RESOURCE_DESC& out_desc) {
    out_dev = nullptr;
    out_queue = nullptr;
    out_bb = nullptr;
    out_desc = {};

    if (FAILED(swap_chain->GetDevice(__uuidof(ID3D12Device), reinterpret_cast<void**>(&out_dev))) || out_dev == nullptr) {
        return false;
    }

    out_queue = FindD3D12Queue(out_dev);
    if (out_queue == nullptr) {
        SafeRelease(out_dev);
        return false;
    }

    UINT bb_idx = 0;
    IDXGISwapChain3* sc3 = nullptr;
    if (SUCCEEDED(swap_chain->QueryInterface(__uuidof(IDXGISwapChain3), reinterpret_cast<void**>(&sc3))) && sc3 != nullptr) {
        bb_idx = sc3->GetCurrentBackBufferIndex();
        sc3->Release();
    }

    if (FAILED(swap_chain->GetBuffer(bb_idx, __uuidof(ID3D12Resource), reinterpret_cast<void**>(&out_bb))) || out_bb == nullptr) {
        SafeRelease(out_dev);
        return false;
    }

    out_desc = out_bb->GetDesc();
    if (!policy::IsBackbufferEligibleForPostProcess(
            static_cast<uint32_t>(out_desc.Format),
            static_cast<uint32_t>(out_desc.Width),
            out_desc.Height,
            out_desc.SampleDesc.Count)) {
        SafeRelease(out_bb);
        SafeRelease(out_dev);
        return false;
    }

    return true;
}

} // namespace

// ============================================================================
// Public Interface
// ============================================================================

void RegisterD3D12CommandQueue(ID3D12Device* device, ID3D12CommandQueue* queue) {
    if (device == nullptr || queue == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_dx12_queue_mutex);
    g_dx12_queues[device] = queue;
}

void OnBeforeResizeBuffers(IDXGISwapChain*) {
    std::lock_guard<std::mutex> lock(g_proc_mutex);
    g_dx11.ReleaseSizeResources();
    g_dx12.ReleaseSizeResources();
}

void InvalidateHistory() {
    std::lock_guard<std::mutex> lock(g_proc_mutex);
    g_dx11.primed = false;
    g_dx11.curr_slot = 0;
    g_dx12.primed = false;
    g_dx12.curr_slot = 0;
}

void Shutdown() {
    std::lock_guard<std::mutex> lock(g_proc_mutex);
    g_dx11.ReleaseAll();
    g_dx12.ReleaseAll();
}

bool ApplyCasOnly(IDXGISwapChain* swap_chain, ipc::GraphicsApi api, uint32_t sharpness_percent) {
    if (swap_chain == nullptr) {
        return false;
    }
    const float sharpness = static_cast<float>(policy::ClampSharpnessPercent(sharpness_percent)) / 100.0f;
    if (sharpness <= 0.001f) {
        return false;
    }

    std::lock_guard<std::mutex> lock(g_proc_mutex);

    if (api == ipc::GraphicsApi::DirectX11) {
        ID3D11Device* dev = nullptr;
        ID3D11Texture2D* bb = nullptr;
        D3D11_TEXTURE2D_DESC bb_desc{};
        if (!Dx11AcquireBackbuffer(swap_chain, dev, bb, bb_desc)) {
            return false;
        }
        const bool ok = EnsureDx11DeviceInitialized(dev) && EnsureDx11SizeResources(bb_desc.Width, bb_desc.Height, bb_desc.Format);
        if (ok) {
            D3D11StateGuard guard(g_dx11.context);
            g_dx11.context->CopyResource(g_dx11.history_tex[0], bb);
            DrawDx11CompositePass(bb, g_dx11.history_srv[0], g_dx11.history_srv[0], g_dx11.motion_srv, sharpness, 0.0f);
        }
        SafeRelease(bb);
        SafeRelease(dev);
        return ok;
    }

    if (api == ipc::GraphicsApi::DirectX12) {
        ID3D12Device* dev = nullptr;
        ID3D12CommandQueue* queue = nullptr;
        ID3D12Resource* bb = nullptr;
        D3D12_RESOURCE_DESC bb_desc{};
        if (!Dx12AcquireBackbuffer(swap_chain, dev, queue, bb, bb_desc)) {
            return false;
        }
        bool ok = EnsureDx12DeviceInitialized(dev, queue) &&
                  EnsureDx12SizeResources(static_cast<UINT>(bb_desc.Width), bb_desc.Height, bb_desc.Format);
        if (ok) {
            ID3D12GraphicsCommandList* cmd = nullptr;
            uint32_t alloc_idx = 0;
            if (BeginDx12CommandList(cmd, alloc_idx)) {
                D3D12_RESOURCE_STATES bb_state = D3D12_RESOURCE_STATE_PRESENT;
                TransitionResource(cmd, bb, bb_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
                TransitionResource(cmd, g_dx12.history_res[0], g_dx12.history_state[0], D3D12_RESOURCE_STATE_COPY_DEST);
                cmd->CopyResource(g_dx12.history_res[0], bb);

                TransitionResource(cmd, g_dx12.history_res[0], g_dx12.history_state[0], kShaderReadState);
                TransitionResource(cmd, g_dx12.motion_res, g_dx12.motion_state, kShaderReadState);
                TransitionResource(cmd, bb, bb_state, D3D12_RESOURCE_STATE_RENDER_TARGET);
                EmitDx12CompositeDraw(cmd, bb, 0u, 0u, sharpness, 0.0f);
                TransitionResource(cmd, bb, bb_state, D3D12_RESOURCE_STATE_PRESENT);
                SubmitDx12CommandList(alloc_idx);
            } else {
                ok = false;
            }
        }
        SafeRelease(bb);
        SafeRelease(dev);
        return ok;
    }

    return false;
}

MidFrameResult PrepareFrameGenMidFrame(
    IDXGISwapChain* swap_chain,
    ipc::GraphicsApi api,
    bool cas_enabled,
    uint32_t sharpness_percent) {
    if (swap_chain == nullptr) {
        return MidFrameResult::Unsupported;
    }

    const float sharpness = cas_enabled
        ? static_cast<float>(policy::ClampSharpnessPercent(sharpness_percent)) / 100.0f
        : 0.0f;

    std::lock_guard<std::mutex> lock(g_proc_mutex);

    if (api == ipc::GraphicsApi::DirectX11) {
        ID3D11Device* dev = nullptr;
        ID3D11Texture2D* bb = nullptr;
        D3D11_TEXTURE2D_DESC bb_desc{};
        if (!Dx11AcquireBackbuffer(swap_chain, dev, bb, bb_desc)) {
            return MidFrameResult::Unsupported;
        }
        if (!EnsureDx11DeviceInitialized(dev) || !EnsureDx11SizeResources(bb_desc.Width, bb_desc.Height, bb_desc.Format)) {
            SafeRelease(bb);
            SafeRelease(dev);
            return MidFrameResult::Unsupported;
        }

        MidFrameResult result = MidFrameResult::Priming;
        {
            D3D11StateGuard guard(g_dx11.context);
            const int curr = g_dx11.curr_slot;
            g_dx11.context->CopyResource(g_dx11.history_tex[curr], bb);

            if (!g_dx11.primed) {
                DispatchDx11LumaAndMotion(curr, false);
                if (sharpness > 0.001f) {
                    DrawDx11CompositePass(bb, g_dx11.history_srv[curr], g_dx11.history_srv[curr], g_dx11.motion_srv, sharpness, 0.0f);
                }
                g_dx11.primed = true;
                g_dx11.curr_slot = 1 - curr;
                result = MidFrameResult::Priming;
            } else {
                const int prev = 1 - curr;
                DispatchDx11LumaAndMotion(curr, true);
                DrawDx11CompositePass(bb, g_dx11.history_srv[prev], g_dx11.history_srv[curr], g_dx11.motion_srv, sharpness, 1.0f);
                result = MidFrameResult::Generated;
            }
        }

        SafeRelease(bb);
        SafeRelease(dev);
        return result;
    }

    if (api == ipc::GraphicsApi::DirectX12) {
        ID3D12Device* dev = nullptr;
        ID3D12CommandQueue* queue = nullptr;
        ID3D12Resource* bb = nullptr;
        D3D12_RESOURCE_DESC bb_desc{};
        if (!Dx12AcquireBackbuffer(swap_chain, dev, queue, bb, bb_desc)) {
            return MidFrameResult::Unsupported;
        }
        if (!EnsureDx12DeviceInitialized(dev, queue) ||
            !EnsureDx12SizeResources(static_cast<UINT>(bb_desc.Width), bb_desc.Height, bb_desc.Format)) {
            SafeRelease(bb);
            SafeRelease(dev);
            return MidFrameResult::Unsupported;
        }

        ID3D12GraphicsCommandList* cmd = nullptr;
        uint32_t alloc_idx = 0;
        if (!BeginDx12CommandList(cmd, alloc_idx)) {
            SafeRelease(bb);
            SafeRelease(dev);
            return MidFrameResult::Unsupported;
        }

        const int curr = g_dx12.curr_slot;
        D3D12_RESOURCE_STATES bb_state = D3D12_RESOURCE_STATE_PRESENT;
        TransitionResource(cmd, bb, bb_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
        TransitionResource(cmd, g_dx12.history_res[curr], g_dx12.history_state[curr], D3D12_RESOURCE_STATE_COPY_DEST);
        cmd->CopyResource(g_dx12.history_res[curr], bb);

        MidFrameResult result = MidFrameResult::Priming;
        if (!g_dx12.primed) {
            EmitDx12LumaAndMotion(cmd, curr, false);
            if (sharpness > 0.001f) {
                TransitionResource(cmd, g_dx12.motion_res, g_dx12.motion_state, kShaderReadState);
                TransitionResource(cmd, bb, bb_state, D3D12_RESOURCE_STATE_RENDER_TARGET);
                EmitDx12CompositeDraw(cmd, bb, static_cast<UINT>(curr), static_cast<UINT>(curr), sharpness, 0.0f);
            }
            TransitionResource(cmd, bb, bb_state, D3D12_RESOURCE_STATE_PRESENT);
            SubmitDx12CommandList(alloc_idx);
            g_dx12.primed = true;
            g_dx12.curr_slot = 1 - curr;
            result = MidFrameResult::Priming;
        } else {
            const int prev = 1 - curr;
            EmitDx12LumaAndMotion(cmd, curr, true);
            TransitionResource(cmd, g_dx12.history_res[prev], g_dx12.history_state[prev], kShaderReadState);
            TransitionResource(cmd, g_dx12.history_res[curr], g_dx12.history_state[curr], kShaderReadState);
            TransitionResource(cmd, bb, bb_state, D3D12_RESOURCE_STATE_RENDER_TARGET);
            EmitDx12CompositeDraw(cmd, bb, static_cast<UINT>(prev), static_cast<UINT>(curr), sharpness, 1.0f);
            TransitionResource(cmd, bb, bb_state, D3D12_RESOURCE_STATE_PRESENT);
            SubmitDx12CommandList(alloc_idx);
            result = MidFrameResult::Generated;
        }

        SafeRelease(bb);
        SafeRelease(dev);
        return result;
    }

    return MidFrameResult::Unsupported;
}

bool PresentFrameGenRealFrame(
    IDXGISwapChain* swap_chain,
    ipc::GraphicsApi api,
    bool cas_enabled,
    uint32_t sharpness_percent) {
    if (swap_chain == nullptr) {
        return false;
    }

    const float sharpness = cas_enabled
        ? static_cast<float>(policy::ClampSharpnessPercent(sharpness_percent)) / 100.0f
        : 0.0f;

    std::lock_guard<std::mutex> lock(g_proc_mutex);

    if (api == ipc::GraphicsApi::DirectX11) {
        ID3D11Device* dev = nullptr;
        ID3D11Texture2D* bb = nullptr;
        D3D11_TEXTURE2D_DESC bb_desc{};
        if (!Dx11AcquireBackbuffer(swap_chain, dev, bb, bb_desc)) {
            return false;
        }
        bool ok = EnsureDx11DeviceInitialized(dev) &&
                  g_dx11.width == bb_desc.Width &&
                  g_dx11.height == bb_desc.Height &&
                  g_dx11.format == bb_desc.Format &&
                  g_dx11.history_srv[g_dx11.curr_slot] != nullptr;
        if (ok) {
            D3D11StateGuard guard(g_dx11.context);
            const int curr = g_dx11.curr_slot;
            DrawDx11CompositePass(bb, g_dx11.history_srv[curr], g_dx11.history_srv[curr], g_dx11.motion_srv, sharpness, 0.0f);
            g_dx11.curr_slot = 1 - curr;
        }
        SafeRelease(bb);
        SafeRelease(dev);
        return ok;
    }

    if (api == ipc::GraphicsApi::DirectX12) {
        ID3D12Device* dev = nullptr;
        ID3D12CommandQueue* queue = nullptr;
        ID3D12Resource* bb = nullptr;
        D3D12_RESOURCE_DESC bb_desc{};
        if (!Dx12AcquireBackbuffer(swap_chain, dev, queue, bb, bb_desc)) {
            return false;
        }
        bool ok = EnsureDx12DeviceInitialized(dev, queue) &&
                  g_dx12.width == static_cast<UINT>(bb_desc.Width) &&
                  g_dx12.height == bb_desc.Height &&
                  g_dx12.format == bb_desc.Format &&
                  g_dx12.history_res[g_dx12.curr_slot] != nullptr;
        if (ok) {
            ID3D12GraphicsCommandList* cmd = nullptr;
            uint32_t alloc_idx = 0;
            if (BeginDx12CommandList(cmd, alloc_idx)) {
                const int curr = g_dx12.curr_slot;
                D3D12_RESOURCE_STATES bb_state = D3D12_RESOURCE_STATE_PRESENT;
                TransitionResource(cmd, g_dx12.history_res[curr], g_dx12.history_state[curr], kShaderReadState);
                TransitionResource(cmd, g_dx12.motion_res, g_dx12.motion_state, kShaderReadState);
                TransitionResource(cmd, bb, bb_state, D3D12_RESOURCE_STATE_RENDER_TARGET);
                EmitDx12CompositeDraw(cmd, bb, static_cast<UINT>(curr), static_cast<UINT>(curr), sharpness, 0.0f);
                TransitionResource(cmd, bb, bb_state, D3D12_RESOURCE_STATE_PRESENT);
                SubmitDx12CommandList(alloc_idx);
                g_dx12.curr_slot = 1 - curr;
            } else {
                ok = false;
            }
        }
        SafeRelease(bb);
        SafeRelease(dev);
        return ok;
    }

    return false;
}

} // namespace consolemode::swapchain_processor
