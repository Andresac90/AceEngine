// Raster point-light shadows, with ray-tracing hardware: for each pixel of the
// raster image, which point lights it cannot see. Drawn just before the raster
// scene pass (Renderer::drawRaster), which then skips those lights
// (light_mask.hlsli). The rays are the path tracer's own (trace, describe and
// lampAmount from pathtrace.hlsl): the camera ray finds the same surface the
// raster pass draws, moved to the same texel centre, and the shadow rays see
// the same geometry at its exact shape, except the seated crowd (kRaySkipSeated):
// skaters, boards and the rig cast raster shadows, fans only receive them.
#define ACE_HARDWARE_RAYS 1
#define ACE_TRACE_LIBRARY 1
#include "pathtrace.hlsl"

// r: bit k set = point light k is blocked (k < 8; stored as bits / 255 in an R8 target).
float4 fsMain(FullscreenVertex i) : SV_Target0 {
  float2 ndc = float2(i.uv.x * 2.0 - 1.0, 1.0 - i.uv.y * 2.0);
  float4 nearP = mul(data.invViewProj, float4(ndc, 0.0, 1.0));
  float4 farP = mul(data.invViewProj, float4(ndc, 1.0, 1.0));
  float3 origin = nearP.xyz / nearP.w;
  float3 dir = normalize(farP.xyz / farP.w - origin);

  Hit primary;
  if (!trace(origin, dir, 1e30, kRayClosestHit, primary)) return 0; // sky
  Surface s = describe(primary, origin, dir, true);
  uint blocked = 0;
  for (uint k = 0; k < data.pointLightCount; k++) {
    float3 rayOrigin, rayDir;
    float rayLength;
    if (lampAmount(s.pos, s.n, s.sprite, k, rayOrigin, rayDir, rayLength) <= 0.0) continue; // unlit by it anyway
    Hit h;
    if (trace(rayOrigin, rayDir, rayLength, kRayAnyHit | kRaySkipSeated, h)) blocked |= 1u << k;
  }
  return float4(float(blocked) / 255.0, 0, 0, 0);
}
