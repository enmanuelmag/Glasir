// SPDX-License-Identifier: MIT
// HDMI post-process. Motion points from the current block to the previous
// capture, in source pixels. All colors remain in their display encoding.
cbuffer Constants : register(b0) {
    float2 Pixel;
    float2 Size;
    float2 HalfPixel;
    float2 GridPixel;
    float Valid;
};
Texture2D<float4> Source : register(t0);
Texture2D<float4> Previous : register(t1);
Texture2D<float4> Aux : register(t2);
Texture2D<float> PriorLuma : register(t3);
SamplerState Linear : register(s0);

float luma(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }
float maximum(float3 c) { return max(c.r, max(c.g, c.b)); }

float PSTemporalLuma(float4 pos : SV_Position) : SV_Target {
    return luma(Source.SampleLevel(Linear, pos.xy * HalfPixel, 0).rgb);
}

// One pixel. A broad change across the image invalidates every block,
// including accidentally plausible matches on a cut or flash.
float PSTemporalCut(float4 pos : SV_Position) : SV_Target {
    float changed = 0;
    [loop] for (uint i = 0; i < 192; ++i) {
        float2 uv = (float2(i % 16, i / 16) + 0.5) / float2(16, 12);
        float d = abs(Source.SampleLevel(Linear, uv, 0).r - Previous.SampleLevel(Linear, uv, 0).r);
        changed += smoothstep(0.055, 0.20, d);
    }
    return 1 - smoothstep(0.32, 0.56, changed / 192);
}

// Nine samples per candidate on half-resolution luma. Unlike the model
// vectors in dlss5.hlsl, penalize exposure changes for history rejection.
float cost(float2 uv, float2 v) {
    float sum = 0;
    [unroll] for (int y = -1; y <= 1; ++y)
        [unroll] for (int x = -1; x <= 1; ++x) {
            float2 p = uv + float2(x,y) * 1.5 * HalfPixel;
            sum += abs(Source.SampleLevel(Linear, p, 0).r -
                       Previous.SampleLevel(Linear, p + v * HalfPixel, 0).r);
        }
    return sum / 9;
}

float subpixel(float a, float b, float c) {
    return clamp(0.5 * (a - c) / max(a + c - 2 * b, 0.001), -0.5, 0.5);
}

float4 PSTemporalMotion(float4 pos : SV_Position) : SV_Target {
    float2 uv = pos.xy * 8 * Pixel;
    float gate = Aux.Load(int3(0,0,0)).r;
    [branch] if (gate == 0) return 0;
    float zero = cost(uv, 0);
    float best = zero;
    float2 v = 0;
    [branch] if (zero > 0.004) {
        // Keep a local search even if a distant patch of repeating texture
        // wins the coarse search. Compare both minima before subpixel fitting.
        [loop] for (uint i = 0; i < 25; ++i) {
            float2 candidate = (float2(i % 5, i / 5) - 2) * 3;
            float score = cost(uv, candidate) + 0.0008 * length(candidate);
            if (score < best) { best = score; v = candidate; }
        }
        float2 center = v;
        uint count = any(center != 0) ? 18 : 9;
        [loop] for (uint j = 0; j < count; ++j) {
            float2 delta = float2(j % 3, (j / 3) % 3) - 1;
            if (!any(delta)) continue;
            float2 candidate = (j < 9 ? center : 0) + delta;
            float score = cost(uv, candidate) + 0.0008 * length(candidate);
            if (score < best) { best = score; v = candidate; }
        }
        float b = cost(uv, v);
        float2 fracV = float2(subpixel(cost(uv,v-float2(1,0)),b,cost(uv,v+float2(1,0))),
                              subpixel(cost(uv,v-float2(0,1)),b,cost(uv,v+float2(0,1))));
        if (cost(uv, v + fracV) < b) v += fracV;
        best = cost(uv, v);
    }
    float confidence = gate * (1 - smoothstep(0.018, 0.060, best));
    float2 motion = v * HalfPixel * Size;
    // A large displacement must improve substantially on a stationary match.
    float improvement = (zero - best) / max(zero, 0.001);
    confidence *= lerp(1, smoothstep(0.10, 0.50, improvement), smoothstep(2, 8, length(motion)));
    // Filtering the second moment alongside the vector lets resolve detect
    // disagreement between blocks without another texture or extra taps.
    return float4(motion, confidence, dot(motion, motion));
}

float4 PSTemporalResolve(float4 pos : SV_Position) : SV_Target {
    float2 uv = pos.xy * Pixel;
    float3 c = Source.Load(int3(int2(pos.xy),0)).rgb;
    [branch] if (!Valid) return float4(c,1);
    float4 flow = Aux.SampleLevel(Linear, pos.xy * GridPixel / 8, 0);
    float variance = max(0, flow.w - dot(flow.xy, flow.xy));
    flow.z *= 1 - smoothstep(1, 16, variance);
    float2 oldUV = uv + flow.xy * Pixel;
    [branch] if (flow.z <= 0 || any(oldUV < 0.5 * Pixel) || any(oldUV > 1 - 0.5 * Pixel))
        return float4(c,1);
    float3 h = Previous.SampleLevel(Linear, oldUV, 0).rgb;
    float3 still = Previous.Load(int3(int2(pos.xy),0)).rgb;
    float same = maximum(abs(c - still));
    // Preserve stationary glyphs and favor newly exposed background at
    // strong transitions, even if a neighboring block finds a similar color.
    [branch] if (same < 0.003 || same >= 0.38) return float4(c,1);
    float3 lo = c, hi = c;
    [unroll] for (int y = -1; y <= 1; ++y)
        [unroll] for (int x = -1; x <= 1; ++x) {
            float3 n = Source.SampleLevel(Linear, uv + float2(x,y)*Pixel, 0).rgb;
            lo = min(lo,n);
            hi = max(hi,n);
        }
    float contrast = maximum(hi-lo);
    float d = maximum(abs(c-h));
    float3 clipped = clamp(h,lo,hi);
    float trust = flow.z * (1 - smoothstep(0.025, 0.11, maximum(abs(clipped-h))));
    trust *= 1 - smoothstep(0.045, 0.14, d);
    trust *= 1 - smoothstep(0.18, 0.38, same);
    trust *= 1 - smoothstep(0.01, 0.055, d-same);
    // Favor fine detail. Reject flat regions and protect high-contrast text.
    trust *= smoothstep(0.012,0.065,contrast) * (1 - 0.8*smoothstep(0.35,0.75,contrast));
    float3 correction = clamp(clipped-c, -0.065, 0.065);
    return float4(c + correction * (0.62 * trust),1);
}

// DLAA receives full-size SDR color and backward motion in input pixels.
// HDMI supplies no geometry. Keep depth flat rather than inferring it from brightness.
float PSDlaaDepth(float4 pos : SV_Position) : SV_Target { return 0.5; }
float4 PSDlaaColor(float4 pos : SV_Position) : SV_Target {
    return float4(Source.Load(int3(int2(pos.xy),0)).rgb, 1);
}
// Validate the interpolated vector at the same 2x2 footprint as the luma
// pyramid. A good block match can still uncover a different surface here.
float3 dlaaMotion(float2 pos) {
    float4 flow = Aux.SampleLevel(Linear, pos * GridPixel / 8, 0);
    float variance = max(0, flow.w - dot(flow.xy, flow.xy));
    float reliability = flow.z * (1 - smoothstep(1, 16, variance));
    float2 uv = (floor(pos * 0.5) + 0.5) * HalfPixel;
    float2 oldUV = uv + flow.xy * Pixel;
    if (any(oldUV < 0) || any(oldUV > 1)) return 0;
    float now = luma(Source.SampleLevel(Linear, uv, 0).rgb);
    float error = abs(now - PriorLuma.SampleLevel(Linear, oldUV, 0));
    float stationary = abs(now - PriorLuma.SampleLevel(Linear, uv, 0));
    // Favor stationary text over moving scenery. Ease unreliable vectors
    // toward zero instead of switching abruptly at a confidence threshold.
    reliability *= 1 - smoothstep(0.015, 0.075, error - stationary);
    reliability *= 1 - smoothstep(0.045, 0.16, error);
    float2 mv = flow.xy * smoothstep(0.08, 0.70, reliability);
    mv *= smoothstep(0.08, 0.45, length(mv));
    return float3(mv, reliability);
}

float2 PSDlaaVectors(float4 pos : SV_Position) : SV_Target {
    if (!Valid) return 0;
    return dlaaMotion(pos.xy).xy;
}

float4 PSDlaaResolve(float4 pos : SV_Position) : SV_Target {
    int3 p = int3(int2(pos.xy),0);
    float3 c = Source.Load(p).rgb;
    if (!Valid) return float4(c,1);
    // Block confidence already includes the scene-cut gate.
    float trust = dlaaMotion(pos.xy).z;
    [branch] if (trust <= 0) return float4(c,1);
    float3 lo = c, hi = c;
    [unroll] for (int y = -1; y <= 1; ++y)
        [unroll] for (int x = -1; x <= 1; ++x) {
            float3 n = Source.SampleLevel(Linear, (pos.xy + float2(x,y))*Pixel, 0).rgb;
            lo = min(lo,n);
            hi = max(hi,n);
        }
    float3 raw = Previous.Load(p).rgb;
    float3 delta = clamp(raw,lo,hi) - c;
    // Limit the correction as a single RGB vector so an edge cannot
    // change hue or pulse when the neural prediction overshoots.
    float edge = smoothstep(0.16, 0.55, maximum(hi-lo));
    float limit = lerp(0.105, 0.035, edge);
    trust *= 1 - smoothstep(0.025, 0.12, maximum(abs(raw-c-delta)));
    trust *= 1 - 0.70 * edge;
    return float4(c + delta * (trust * limit / (limit + maximum(abs(delta)))), 1);
}
