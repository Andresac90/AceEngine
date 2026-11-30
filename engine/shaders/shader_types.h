// Everything the CPU writes for the shaders to read: constant buffers and the
// elements of structured buffers. This one file is included by the C++ side
// (render/*.cpp, as namespace ace::gpu) and by the HLSL side (shaders/*.hlsl),
// so a struct can never differ between the two languages.
//
// Layout rule. Members come in rows of 16 bytes, each row one of:
//   a float4 (a float4x4 is four rows), a float3 FOLLOWED by one scalar,
//   two float2, or four scalars.
// Then D3D12 (HLSL packing), Vulkan and Metal (std140 / std430) all put every
// member at the same offset as C++ does. A float3 must START its row: after a
// scalar, HLSL packs it into the same row but std140 moves it to the next one,
// and every later member shifts. Flags are uint: 0 = off, 1 = on. Padding
// members are named padding* and are always zero (structs are value-initialized
// with {} on the C++ side).
#ifndef ACE_SHADER_TYPES_H
#define ACE_SHADER_TYPES_H

#ifdef __cplusplus
#include "core/base.h"
#include "core/math.h"
namespace ace::gpu {
using float2 = vec2;
using float3 = vec3;
using float4 = vec4;
using float4x4 = mat4; // column-major on both sides; shaders use mul(matrix, vector)
using uint = u32;
#endif

// ---------------------------------------------------------------- lights and sky

// A point light (lamp).
struct PointLight {
  float3 position;
  float range;  // light fades to 0 at this distance
  float3 color; // linear rgb x intensity
  float padding0;
};

// Sky, sun, clouds, stars and distance haze (common.hlsli: skyRadiance, applyFog).
struct Atmosphere {
  float3 skyTop;       // linear color overhead
  float padding0;
  float3 skyBottom;    // linear color at the horizon
  float padding1;
  float3 sunDirection; // unit vector towards the sun
  float sunCosRadius;  // cosine of the sun disc's angular radius
  float3 sunColor;     // linear rgb x intensity
  float sunGlow;       // strength of the glow around the sun
  float3 fogColor;     // linear haze color
  float fogDensity;    // per world unit; 0 = no haze
  float cloudCoverage; // 0..1
  float cloudScale;
  float cloudDrift;    // grows with time, so clouds move
  float stars;         // 0..1 brightness of the stars where the sky is dark
};

// ---------------------------------------------------------------- raster pass (mesh.hlsl, shadow.hlsl, crowd.hlsl)

// Per view: camera, sun, shading switches, lamps.
struct FrameData {
  float4x4 view;
  float4x4 viewProj;
  float3 sunDirection;   // unit vector towards the sun
  float padding0;
  float3 sunColor;       // linear rgb x intensity (0 = no sun)
  float padding1;
  float3 ambient;        // linear rgb added everywhere
  float padding2;
  uint toonBands;        // light levels; 0 = smooth light
  uint shadowsOn;
  float shadowTexelSize; // one shadow-map texel, in world units
  float ditherAmount;    // 0..1: ordered dithering between toon bands
  uint texelLightingOn;  // light each texture texel at its centre (the pixel-art look)
  float texelsPerUnit;   // texture density of world-mapped surfaces
  uint rampShadingOn;    // shade by stepping along palette ramps
  uint rampShadowSteps;  // ramp colors between full light and full shadow
  float4x4 lightViewProj; // world -> shadow-map clip space
  uint pointLightCount;   // valid entries in pointLights (at most 8)
  uint padding3, padding4, padding5;
  PointLight pointLights[8];
};

// Per mesh or sprite draw.
struct DrawData {
  float4x4 model;
  float4x4 normalMatrix;
  float4 color;         // linear rgba; multiplies the texture and vertex colors
  float3 emissive;      // linear rgb the surface gives off
  float padding0;
  uint isSprite;        // 1 = a sprite card, lit as one piece from spriteLitFrom
  uint worldTexels;     // 1 = texture mapped in world space at texelsPerUnit, ignoring UVs
  uint padding1, padding2;
  float3 spriteLitFrom; // sprites: the world point whose sun or shade the whole sprite takes (its feet)
  float padding3;
  float4 uvRect;        // uv = uv * uvRect.zw + uvRect.xy (sprite-sheet frame, horizontal flip)
};

// ---------------------------------------------------------------- present pass (present.hlsl)

struct PresentData {
  float2 firstTexel;       // first visible texel of the scene image (fractional: smooth scrolling)
  float2 visibleTexels;    // how many scene texels the output shows
  float outlineStrength;   // how much silhouettes darken
  float highlightStrength; // how much convex creases brighten
  float exposure;
  uint outlinesOn;
  float3 cameraRight;      // world space
  float texelSizeOrtho;    // world units per texel (orthographic camera, else 0)
  float3 cameraUp;
  float texelSizePerDepth; // world units per texel per unit of depth (perspective camera, else 0)
  float3 cameraForward;
  float padding0;
  uint paletteColorCount;  // 0 = no palette snap
  float ditherAmount;
  uint worldPixels;        // 1 = geometry colors arrive finished (world-pixel mode)
  uint skyPixelSize;       // screen pixels per sky pixel
  float4 palette[64];      // sRGB colors (rgb)
  float4x4 invViewProj;    // of the projection the scene targets were drawn with
  Atmosphere atmosphere;
};

// ---------------------------------------------------------------- path tracer (pathtrace.hlsl, pt_*.hlsl)

// Triangle::flags bits.
static const uint kTriWorldTexels = 1; // texture mapped in world space at texelsPerUnit
static const uint kTriSprite = 2;      // cutout sprite card: transparent texels let rays through
static const uint kTriTextured = 4;    // has a texture in the atlas

// One scene triangle, in world space.
struct Triangle {
  float3 v0;           // corner 0
  float packedColor0;  // corner 0's sRGB vertex color as r + 256 g + 65536 b (each 0..255; exact in a float)
  float3 e1;           // corner 1 - corner 0
  float packedColor1;
  float3 e2;           // corner 2 - corner 0
  float packedColor2;
  float3 n0;           // vertex normals
  float padding0;
  float3 n1;
  float padding1;
  float3 n2;
  float padding2;
  float4 color;        // linear material color
  float3 emissive;     // light given off, times the texture color
  float reflectivity;  // Schlick F0 of mirror reflections (ice); 0 = none
  float2 uv0;
  float2 uv1;
  float2 uv2;
  uint flags;          // kTri* bits
  float roughness;     // blurs reflections
  float2 atlasOrigin;  // this triangle's texture inside the atlas, in texels
  float2 atlasSize;
};

// A bounding-volume-hierarchy node (scene triangles, and the crowd's levels).
struct BvhNode {
  float3 boxMin;
  uint leftFirst; // interior node: left child (the right child is leftFirst + 1); leaf: first item
  float3 boxMax;
  uint count;     // items in the leaf; 0 = interior node
};

// One entry of the light list: an emissive triangle, picked with probability
// proportional to its power (area x brightness).
struct EmissiveTriangle {
  uint triangleIndex;          // into the triangle buffer ("triangle" is reserved in HLSL)
  float area;
  float cumulativeProbability; // sum of the probabilities up to and including this entry
  float probability;
};

struct TraceData {
  float4x4 invViewProj;
  float4x4 view;
  float3 sunDirection;         // unit vector towards the sun
  float padding0;
  float3 sunColor;             // linear rgb x intensity
  float padding1;
  uint frameIndex;             // frames already averaged in this target; seeds the random numbers
  uint samplesPerPixel;
  uint bounces;
  uint toonBands;              // on the first hit, as in the raster pass
  uint emissiveTriangleCount;
  float texelsPerUnit;
  uint texelLightingOn;
  uint primaryRaysSkipSprites; // probe captures: sprites are drawn separately
  uint rampShadingOn;
  uint rampShadowSteps;
  float fullyLitLuminance;     // luminance of a fully lit white surface (ramp shading)
  uint pointLightCount;
  // Frames a pixel may average while a crowd moves (0 = unlimited):
  float historyStill;          // still pixels (bounce light and shadows from people change)
  float historyMoving;         // pixels a moving person may cover
  float historyReflected;      // pixels that show a moving person in a reflection
  float padding2;
  PointLight pointLights[8];
  float4x4 prevViewProj;       // last frame's camera (temporal reprojection)
  float4x4 prevView;
  float2 viewportOrigin;       // this target's region, in pixels
  float2 viewportSize;
  uint reuseHistory;           // 1 = last frame's light is this target's to reuse
  float cutHistoryTo;          // > 0: every pixel keeps at most this many frames (the scene changed)
  float maxHistoryFrames;
  float padding3;
  Atmosphere atmosphere;       // the sky the present pass draws, so bounce light matches it
};

// One edge-aware smoothing pass of the path-traced light (pt_denoise.hlsl).
struct DenoiseData {
  float2 regionOrigin; // pixels to filter (a cube face, or the whole image)
  float2 regionSize;
  float tapSpacing;    // pixels between kernel taps: 1, 2, then 4
  float tolerance;     // brightness tolerance for one frame (smaller = sharper)
  float padding0, padding1;
};

// Light x surface color, or palette ramps (pt_compose.hlsl).
struct ComposeData {
  uint rampShadingOn;
  uint rampShadowSteps;
  float fullyLitLuminance;
  float padding0;
};

#ifdef __cplusplus
static_assert(sizeof(PointLight) == 32 && sizeof(Atmosphere) == 96 && sizeof(Triangle) == 176 && sizeof(BvhNode) == 32 &&
                  sizeof(EmissiveTriangle) == 16,
              "element sizes the shaders rely on");
static_assert(sizeof(FrameData) % 16 == 0 && sizeof(DrawData) % 16 == 0 && sizeof(PresentData) % 16 == 0 &&
                  sizeof(TraceData) % 16 == 0 && sizeof(DenoiseData) % 16 == 0 && sizeof(ComposeData) % 16 == 0,
              "constant buffers are whole 16-byte rows");
} // namespace ace::gpu
#endif

#endif // ACE_SHADER_TYPES_H
