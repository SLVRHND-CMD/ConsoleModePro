#pragma once

namespace consolemode::swapchain_shaders {

inline constexpr const char* kDownsampleLumaCsHlsl = R"HLSL(
Texture2D<float4> g_src : register(t0);
RWTexture2D<float> g_luma : register(u0);

cbuffer DimsCb : register(b0) {
    uint4 g_dims; // x = src_w, y = src_h, z = luma_w, w = luma_h
};

[numthreads(8, 8, 1)]
void CS_DownsampleLuma(uint3 dtid : SV_DispatchThreadID) {
    if (dtid.x >= g_dims.z || dtid.y >= g_dims.w) {
        return;
    }

    uint2 base = dtid.xy * 4u;
    uint2 max_coord = uint2(max(g_dims.x, 1u) - 1u, max(g_dims.y, 1u) - 1u);

    float accum = 0.0f;
    [unroll]
    for (uint dy = 0u; dy < 4u; ++dy) {
        [unroll]
        for (uint dx = 0u; dx < 4u; ++dx) {
            uint2 p = min(base + uint2(dx, dy), max_coord);
            float3 rgb = max(g_src.Load(int3(p, 0)).rgb, 0.0f);
            float l = dot(rgb, float3(0.2126f, 0.7152f, 0.0722f));
            accum += l / (1.0f + l);
        }
    }

    g_luma[dtid.xy] = accum * (1.0f / 16.0f);
}
)HLSL";

inline constexpr const char* kBlockMatchMotionCsHlsl = R"HLSL(
Texture2D<float> g_prev_luma : register(t0);
Texture2D<float> g_curr_luma : register(t1);
RWTexture2D<float4> g_motion : register(u0);

cbuffer DimsCb : register(b0) {
    uint4 g_dims; // x = luma_w, y = luma_h, z = 0, w = 0
};

float PatchSad(int2 center, int2 vec, int2 max_coord) {
    float sad = 0.0f;
    [unroll]
    for (int oy = -1; oy <= 1; ++oy) {
        [unroll]
        for (int ox = -1; ox <= 1; ++ox) {
            int2 p0 = clamp(center + int2(ox, oy) - vec, int2(0, 0), max_coord);
            int2 p1 = clamp(center + int2(ox, oy) + vec, int2(0, 0), max_coord);
            sad += abs(g_prev_luma.Load(int3(p0, 0)) - g_curr_luma.Load(int3(p1, 0)));
        }
    }
    return sad * (1.0f / 9.0f);
}

[numthreads(8, 8, 1)]
void CS_BlockMatchMotion(uint3 dtid : SV_DispatchThreadID) {
    if (dtid.x >= g_dims.x || dtid.y >= g_dims.y) {
        return;
    }

    int2 c = int2(dtid.xy);
    int2 max_coord = int2(max(int(g_dims.x) - 1, 0), max(int(g_dims.y) - 1, 0));

    float sad0 = PatchSad(c, int2(0, 0), max_coord);
    float best_sad = sad0 * 0.92f;
    int2 best_v = int2(0, 0);

    if (sad0 > 0.008f) {
        int2 coarse_v = int2(0, 0);
        float coarse_sad = best_sad;

        for (int dy = -6; dy <= 6; dy += 3) {
            for (int dx = -6; dx <= 6; dx += 3) {
                if (dx == 0 && dy == 0) {
                    continue;
                }
                float s = PatchSad(c, int2(dx, dy), max_coord);
                if (s < coarse_sad) {
                    coarse_sad = s;
                    coarse_v = int2(dx, dy);
                }
            }
        }

        if (coarse_sad < best_sad) {
            best_sad = coarse_sad;
            best_v = coarse_v;
        }

        int2 base_v = best_v;
        [unroll]
        for (int fy = -1; fy <= 1; ++fy) {
            [unroll]
            for (int fx = -1; fx <= 1; ++fx) {
                int2 cand = base_v + int2(fx, fy);
                if (cand.x == 0 && cand.y == 0) {
                    continue;
                }
                float s = PatchSad(c, cand, max_coord);
                if (s < best_sad) {
                    best_sad = s;
                    best_v = cand;
                }
            }
        }
    }

    float static_conf = saturate((0.015f - sad0) * 120.0f);
    float inv_w = 1.0f / max(float(g_dims.x), 1.0f);
    float inv_h = 1.0f / max(float(g_dims.y), 1.0f);
    g_motion[dtid.xy] = float4(float(best_v.x) * inv_w, float(best_v.y) * inv_h, best_sad, static_conf);
}
)HLSL";

inline constexpr const char* kFullscreenCompositeHlsl = R"HLSL(
Texture2D<float4> g_prev : register(t0);
Texture2D<float4> g_curr : register(t1);
Texture2D<float4> g_motion : register(t2);
SamplerState g_linear : register(s0);

cbuffer PostCb : register(b0) {
    float4 g_params; // x = inv_w, y = inv_h, z = sharpness (0..1), w = mode (0 = CAS/curr, 1 = FG2x + CAS)
};

struct VsOut {
    float4 pos : SV_POSITION;
    float2 uv : TEXCOORD0;
};

VsOut VS_Fullscreen(uint vid : SV_VertexID) {
    VsOut o;
    float2 uv = float2((vid << 1) & 2u, vid & 2u);
    o.uv = uv;
    o.pos = float4(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, 0.0f, 1.0f);
    return o;
}

float4 SampleScene(float2 uv) {
    if (g_params.w < 0.5f) {
        return g_curr.SampleLevel(g_linear, uv, 0);
    }

    float2 mstep = float2(g_params.x * 4.0f, g_params.y * 4.0f);
    float4 mC = g_motion.SampleLevel(g_linear, uv, 0);
    float4 mL = g_motion.SampleLevel(g_linear, saturate(uv - float2(mstep.x, 0.0f)), 0);
    float4 mR = g_motion.SampleLevel(g_linear, saturate(uv + float2(mstep.x, 0.0f)), 0);
    float4 mU = g_motion.SampleLevel(g_linear, saturate(uv - float2(0.0f, mstep.y)), 0);
    float4 mD = g_motion.SampleLevel(g_linear, saturate(uv + float2(0.0f, mstep.y)), 0);
    float4 m = mC * 0.4f + (mL + mR + mU + mD) * 0.15f;

    float4 raw_curr = g_curr.SampleLevel(g_linear, uv, 0);
    if (m.w > 0.85f) {
        return raw_curr;
    }

    float2 v = m.xy;
    float4 c0 = g_prev.SampleLevel(g_linear, saturate(uv - v), 0);
    float4 c1 = g_curr.SampleLevel(g_linear, saturate(uv + v), 0);
    float diff = dot(abs(c0.rgb - c1.rgb), float3(0.3333f, 0.3333f, 0.3333f));
    float conf = saturate(1.0f - max(m.z, diff) * 3.5f);
    return lerp(raw_curr, 0.5f * (c0 + c1), conf);
}

float4 PS_Composite(VsOut i) : SV_TARGET {
    float2 uv = i.uv;
    float4 c = SampleScene(uv);

    if (g_params.z > 0.001f) {
        float2 du = float2(g_params.x, 0.0f);
        float2 dv = float2(0.0f, g_params.y);
        float3 n = SampleScene(saturate(uv - dv)).rgb;
        float3 s = SampleScene(saturate(uv + dv)).rgb;
        float3 e = SampleScene(saturate(uv + du)).rgb;
        float3 w = SampleScene(saturate(uv - du)).rgb;

        float3 mn = min(min(min(n, s), min(e, w)), c.rgb);
        float3 mx = max(max(max(n, s), max(e, w)), c.rgb);

        float3 d_min = max(mn, 0.0f);
        float3 peak = max(mx, 1.0f);
        float3 dist_edge = min(d_min, peak - mx);
        float3 amp = sqrt(saturate(dist_edge / max(mx, 1e-4f)));

        float peak_w = -1.0f / lerp(8.0f, 5.0f, saturate(g_params.z));
        float3 w3 = amp * peak_w;
        float3 sharpened = (c.rgb + w3 * (n + s + e + w)) / max(1.0f + 4.0f * w3, 1e-4f);
        c.rgb = clamp(sharpened, mn, mx);
    }

    return c;
}
)HLSL";

} // namespace consolemode::swapchain_shaders
