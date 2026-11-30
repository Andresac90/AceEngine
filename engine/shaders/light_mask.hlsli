// Raster point-light shadows (mesh.hlsl, crowd.hlsl). With ray-tracing
// hardware, pt_lightmask_hw.hlsl records per pixel which point lights are
// blocked, just before the scene pass; elsewhere point lights cast no raster
// shadows (FrameData.lightMaskOn = 0).
#ifndef ACE_LIGHT_MASK_HLSLI
#define ACE_LIGHT_MASK_HLSLI

[[vk::binding(3, 0)]] Texture2D lightMask : register(t3, space0); // r: blocked lights as bits / 255

// Bit k set = point light k does not reach the surface drawn at `pixel`.
uint blockedLamps(float4 pixel, uint lightMaskOn) {
  if (lightMaskOn == 0) return 0;
  return uint(round(lightMask.Load(int3(int2(pixel.xy), 0)).r * 255.0));
}

#endif
