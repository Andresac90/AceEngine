// Editor UI (Dear ImGui) and any other screen-space textured triangles
// (screen text). UiData is in shader_types.h.
#include "shader_types.h"
#include "color.hlsli"
[[vk::binding(0, 0)]] ConstantBuffer<UiData> ui : register(b0, space0);
[[vk::binding(0, 1)]] Texture2D uiTexture : register(t0, space1);
[[vk::binding(1, 1)]] SamplerState uiSampler : register(s1, space1);

struct VsIn {
  [[vk::location(0)]] float2 position : ATTRIB0;
  [[vk::location(1)]] float2 uv : ATTRIB1;
  [[vk::location(2)]] float4 color : ATTRIB2;
};
struct VsOut {
  float4 position : SV_Position;
  float2 uv : TEXCOORD0;
  float4 color : COLOR0;
};

VsOut vsMain(VsIn v) {
  VsOut o;
  o.position = float4(v.position * ui.scale + ui.offset, 0.0, 1.0);
  o.uv = v.uv;
  // UI colors are authored in sRGB; the render targets are sRGB, so linearize.
  o.color = float4(srgbToLinear(v.color.rgb), v.color.a);
  return o;
}

float4 fsMain(VsOut i) : SV_Target0 { return i.color * uiTexture.Sample(uiSampler, i.uv); }
