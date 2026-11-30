// Copies a region of a texture (the viewport limits it): the path tracer keeps
// last frame's normal/depth for the disocclusion test of its reprojection.
#include "fullscreen.hlsli"
[[vk::binding(0, 0)]] Texture2D source : register(t0, space0);

FullscreenVertex vsMain(uint id : SV_VertexID) { return fullscreenTriangle(id); }

float4 fsMain(FullscreenVertex i) : SV_Target0 { return source.Load(int3(int2(i.position.xy), 0)); }
