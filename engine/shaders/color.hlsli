// Color math shared by every shader. Matches the C++ copy in core/math.h.
//
// Colors are authored in sRGB (scene files, textures, vertex colors, the
// palette) and shaded in linear light. These are the exact sRGB curves, the
// same the GPU applies when it reads an sRGB texture or writes an sRGB target.
// A plain pow(c, 2.2) is close in the mid-tones but off by up to ~8x in the
// darks, so the same color would differ between a texture and a material, and
// the palette snap would pick neighbouring colors in dark ramps.
#ifndef ACE_COLOR_HLSLI
#define ACE_COLOR_HLSLI

static const float kInvPi = 0.31830988618; // Lambert: a white surface reflects light x albedo / pi

// Relative luminance of a linear color (Rec. 709 weights): how bright it looks.
float luminance(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }

float srgbToLinear(float c) {
  c = saturate(c);
  return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
}
float3 srgbToLinear(float3 c) { return float3(srgbToLinear(c.r), srgbToLinear(c.g), srgbToLinear(c.b)); }

float linearToSrgb(float c) {
  c = saturate(c);
  return c <= 0.0031308 ? c * 12.92 : 1.055 * pow(c, 1.0 / 2.4) - 0.055;
}
float3 linearToSrgb(float3 c) { return float3(linearToSrgb(c.r), linearToSrgb(c.g), linearToSrgb(c.b)); }

#endif
