// Constant-buffer layout rule (every struct the C++ side fills): members come
// in rows of 16 bytes, each row one of: a float4 (or a 4x4 matrix = 4 rows),
// a float3 FOLLOWED by one scalar, two float2, or four scalars. Then HLSL
// (D3D12) and std140 (Vulkan, Metal) put every member at the same offset.
// A float3/uint3 must start its row: after a scalar, HLSL packs it into the
// same row but std140 moves it to the next one, and every later member shifts.
// Flags are uint: 0 = off, 1 = on. Padding members are named padding*.

// A point light (lamp). Must match PointLight in render/renderer.h.
struct PointLight {
  float3 position;
  float range;    // light fades to 0 at this distance
  float3 color;   // linear rgb x intensity
  float padding;
};

// Shared by every scene shader. Must match FrameData in render/renderer.cpp.
struct FrameData {
  float4x4 view;
  float4x4 viewProj;
  float3 sunDirection;  // unit vector towards the sun
  float padding0;
  float3 sunColor;      // linear rgb x intensity (0 = no sun)
  float padding1;
  float3 ambient;       // linear rgb added everywhere
  float padding2;
  uint toonBands;        // light levels; 0 = smooth light
  uint shadowsOn;
  float shadowTexelSize; // one shadow-map texel, in world units
  float ditherAmount;    // 0..1: ordered dithering between toon bands
  uint texelLightingOn;  // light each texture texel at its centre (pixel-art look)
  float texelsPerUnit;   // texture density of world-mapped surfaces
  uint rampShadingOn;    // shade by stepping along palette ramps
  uint rampShadowSteps;  // ramp colors between full light and full shadow
  float4x4 lightViewProj; // world -> shadow-map clip space
  uint pointLightCount;   // valid entries in pointLights (at most 8)
  uint padding3, padding4, padding5;
  PointLight pointLights[8];
};

// Per-draw constants. Must match DrawData in render/renderer.cpp.
struct DrawData {
  float4x4 model;
  float4x4 normalMatrix;
  float4 color;           // linear rgba; multiplies the texture and vertex colors
  float3 emissive;        // linear rgb the surface gives off
  float padding0;
  uint isSprite;          // 1 = a sprite card, lit as one piece from spriteLitFrom
  uint worldTexels;       // 1 = texture mapped in world space at texelsPerUnit, ignoring UVs
  uint2 padding1;
  float3 spriteLitFrom;   // sprites: the world point whose sun/shade the whole sprite takes (its feet)
  float padding2;
  float4 uvRect;          // uv = uv * uvRect.zw + uvRect.xy (sprite-sheet frame, horizontal flip)
};

// 4x4 ordered-dither threshold in 0..1 for an integer coordinate.
float bayer4(int2 p) {
  static const float m[16] = {0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5};
  return (m[(p.x & 3) + (p.y & 3) * 4] + 0.5) / 16.0;
}

// Exact sRGB encoding: the palette lookup needs exact round trips, or close
// colors (light stone vs pale sky) get confused.
float linearToSrgb(float c) {
  c = saturate(c);
  return c <= 0.0031308 ? c * 12.92 : 1.055 * pow(c, 1.0 / 2.4) - 0.055;
}
float3 linearToSrgb(float3 c) { return float3(linearToSrgb(c.r), linearToSrgb(c.g), linearToSrgb(c.b)); }

// Ramp shading: find the palette entry nearest to the surface color, then move
// along its row: towards the darker (usually cooler) end as light falls off,
// one step brighter in full light. Textures are drawn in the ramp's mid-tones.
// `palette` is sRGB-typed (Load returns linear); rows are ramps, darkest on the
// left, transparent texels are gaps. Returns linear color.
float3 rampShade(Texture2D palette, float3 albedoLinear, float light, int steps) {
  uint w, h;
  palette.GetDimensions(w, h);
  float3 c = linearToSrgb(albedoLinear);
  float best = 1e9;
  int2 at = int2(0, 0);
  for (int y = 0; y < int(h) && y < 16; y++) {
    for (int x = 0; x < int(w) && x < 16; x++) {
      float4 p = palette.Load(int3(x, y, 0));
      if (p.a < 0.5) continue;
      float3 d = linearToSrgb(p.rgb) - c;
      float dist = dot(d * d, float3(0.30, 0.59, 0.11));
      if (dist < best) {
        best = dist;
        at = int2(x, y);
      }
    }
  }
  int shift = int(round(saturate(light) * float(steps + 1))) - steps; // -steps (shadow) .. +1 (full light)
  int x = at.x;
  for (int k = 0; k < 16 && shift < 0 && x > 0 && palette.Load(int3(x - 1, at.y, 0)).a >= 0.5; k++, shift++) x--;
  for (int k = 0; k < 16 && shift > 0 && x + 1 < int(w) && palette.Load(int3(x + 1, at.y, 0)).a >= 0.5; k++, shift--) x++;
  return palette.Load(int3(x, at.y, 0)).rgb;
}

// ---------------------------------------------------------------- atmosphere
// Sky, sun, clouds, stars and distance haze, shared by the present pass (screen
// pixels, and the sky in every mode) and the probe post pass (world pixels).
// Must match Atmosphere in render/renderer.h.
struct Atmosphere {
  float3 skyTop;        // linear color overhead
  float padding0;
  float3 skyBottom;     // linear color at the horizon
  float padding1;
  float3 sunDirection;  // unit vector towards the sun
  float sunCosRadius;   // cosine of the sun disc's angular radius
  float3 sunColor;      // linear rgb x intensity
  float sunGlow;        // strength of the glow around the sun
  float3 fogColor;      // linear haze color
  float fogDensity;     // per world unit; 0 = no haze
  float cloudCoverage;  // 0..1
  float cloudScale;
  float cloudDrift;     // offset that grows with time (clouds move)
  float stars;          // 0..1 brightness of the stars where the sky is dark
};

// PCG integer hash: bit-exact on every GPU (float hashes are not, because
// compilers may fuse their multiply-adds differently).
uint pcgHash(uint v) {
  uint state = v * 747796405u + 2891336453u;
  uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
  return (word >> 22u) ^ word;
}

// 0..1 for a lattice point (whole-number coordinates, so int2() is exact).
// Integer hash, 24 bits (exact in a float): the cloud noise built on it is
// the same on every GPU, so cloud edges do not flip palette colors across backends.
float hash12(float2 p) {
  int2 c = int2(p);
  return float(pcgHash(uint(c.x) + pcgHash(uint(c.y))) >> 8u) * (1.0 / 16777216.0);
}
float valueNoise(float2 p) {
  float2 i = floor(p), f = frac(p);
  float2 u = f * f * (3.0 - 2.0 * f);
  return lerp(lerp(hash12(i), hash12(i + float2(1, 0)), u.x), lerp(hash12(i + float2(0, 1)), hash12(i + float2(1, 1)), u.x), u.y);
}
float fbm(float2 p) {
  float v = 0.0, a = 0.5;
  for (int k = 0; k < 5; k++) {
    v += a * valueNoise(p);
    p = p * 2.03 + float2(17.1, 9.2);
    a *= 0.5;
  }
  return v;
}

// What the sky looks like in direction `dir` (unit length). `sunDisc` = false
// leaves out the disc: the path tracer samples the sun directly, so a bounce
// ray that also counted the disc would add its light twice.
float3 skyRadiance(Atmosphere a, float3 dir, bool sunDisc = true) {
  float h = dir.y;
  // Most of the change happens near the horizon, where low cameras look.
  float3 sky = lerp(a.skyBottom, a.skyTop, saturate(sqrt(max(h, 0.0)) * 1.35));
  if (h < 0.0) sky = a.skyBottom * (1.0 + h * 0.6); // below the horizon: a little darker
  float s = dot(dir, a.sunDirection);
  float3 sunTint = a.sunColor / max(max(a.sunColor.r, max(a.sunColor.g, a.sunColor.b)), 1e-3);
  // Stars where the sky is dark, fixed to directions so they turn with the sky.
  if (a.stars > 0.0 && h > 0.0) {
    // Cells on a cube around the camera (400 x 400 per face, about the old
    // density): one division instead of atan2/asin, whose precision differs
    // between GPU compilers and moved stars between cells across backends.
    float3 ad = abs(dir);
    uint face = ad.x >= ad.y && ad.x >= ad.z ? (dir.x > 0.0 ? 0u : 1u) : (ad.y >= ad.z ? (dir.y > 0.0 ? 2u : 3u) : (dir.z > 0.0 ? 4u : 5u));
    float2 uv = face < 2u ? dir.zy / ad.x : (face < 4u ? dir.xz / ad.y : dir.xy / ad.z);
    uint2 cell = uint2(clamp((uv * 0.5 + 0.5) * 400.0, 0.0, 399.0));
    bool lit = (pcgHash(cell.x + cell.y * 400u + face * 160000u) & 0xFFFFu) < 164u; // 0.25% of cells
    float star = (lit ? 1.0 : 0.0) * a.stars * saturate(1.0 - dot(sky, float3(0.3, 0.6, 0.1)) * 6.0);
    sky += star * float3(0.9, 0.9, 1.0);
  }
  // Sun: a disc and a soft glow around it.
  sky += sunTint * a.sunGlow * (pow(saturate(s), 10.0) * 0.45 + pow(saturate(s), 120.0) * 0.8);
  if (sunDisc && s > a.sunCosRadius) sky = lerp(sky, sunTint * 1.6 + 0.4, 0.9);
  // Clouds: noise on a ceiling, thick parts darker and cooler, the sun side warm.
  if (a.cloudCoverage > 0.0 && h > 0.0) {
    float2 uv = dir.xz / (h + 0.12) * a.cloudScale + float2(a.cloudDrift, a.cloudDrift * 0.37);
    float n = fbm(uv);
    float threshold = 1.0 - a.cloudCoverage;
    float cover = smoothstep(threshold, threshold + 0.12, n) * saturate(h * 6.0);
    float thick = smoothstep(threshold, 1.0, fbm(uv + float2(0.35, 0.2)));
    float3 lit = lerp(a.skyBottom, float3(1, 1, 1), 0.45) * lerp(float3(1, 1, 1), sunTint, 0.6) * (0.85 + 0.45 * saturate(s * 0.5 + 0.5));
    float3 shade = lerp(a.skyTop, a.skyBottom, 0.35) * float3(0.75, 0.7, 0.9);
    sky = lerp(sky, lerp(lit, shade, saturate(thick * 1.3)), cover);
  }
  return sky;
}

// Distance haze; brighter and warmer towards the sun.
float3 applyFog(Atmosphere a, float3 color, float dist, float3 dir) {
  if (a.fogDensity <= 0.0) return color;
  float f = 1.0 - exp(-a.fogDensity * dist);
  float3 sunTint = a.sunColor / max(max(a.sunColor.r, max(a.sunColor.g, a.sunColor.b)), 1e-3);
  float3 haze = a.fogColor + sunTint * a.sunGlow * pow(saturate(dot(dir, a.sunDirection)), 6.0) * 0.6;
  return lerp(color, haze, f);
}

// Views below this depth are "sky": no geometry was drawn there.
static const float kSkyDepth = 9000.0;
