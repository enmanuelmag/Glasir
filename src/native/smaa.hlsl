// SPDX-License-Identifier: MIT
// Inputs remain in their display encoding (SDR or PQ). All passes are 1:1.
cbuffer Constants : register(b0) {
    float4 metrics; // 1/w, 1/h, w, h
};
Texture2D picture : register(t0);
Texture2D auxiliary : register(t1);
Texture2D searchTable : register(t2);

#define SMAA_HLSL_4
// FXC sets SMAA_PRESET_* for edge detection and weight calculation.
#define SMAA_RT_METRICS metrics
#include "../../third_party/smaa/SMAA.hlsl"

float2 PSEdges(float4 pos : SV_Position) : SV_Target {
    float2 uv = pos.xy * metrics.xy;
    float4 offsets[3];
    SMAAEdgeDetectionVS(uv, offsets);
    return SMAAColorEdgeDetectionPS(uv, offsets, picture);
}

float4 PSWeights(float4 pos : SV_Position) : SV_Target {
    float2 uv = pos.xy * metrics.xy;
    float2 pixel;
    float4 offsets[3];
    SMAABlendingWeightCalculationVS(uv, pixel, offsets);
    return SMAABlendingWeightCalculationPS(uv, pixel, offsets, picture, auxiliary, searchTable, float4(0, 0, 0, 0));
}

float4 PSBlend(float4 pos : SV_Position) : SV_Target {
    float2 uv = pos.xy * metrics.xy;
    float4 offset;
    SMAANeighborhoodBlendingVS(uv, offset);
    return SMAANeighborhoodBlendingPS(uv, offset, picture, auxiliary);
}
