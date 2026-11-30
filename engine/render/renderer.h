// Scene renderer. Draws a Scene from a camera into any target texture.
//
// Pipeline (both scene modes feed the same present pass):
//   scene pass  -> color (linear HDR) + normal/depth, at low or full resolution
//                  * raster:      toon-shaded meshes and sprites   (mesh.hlsl)
//                  * path traced: software BVH in a fragment shader (pathtrace.hlsl)
//   present pass -> sky, outlines, tone map, hard-pixel upscale    (present.hlsl)
#pragma once
#include "assets/assets.h"
#include "rhi/rhi.h"
#include "scene/scene.h"
#include "shaders/shader_types.h"
#include <map>

namespace ace {

// Screen text in game pixels: (0, 0) is the top-left corner, and one font pixel
// is one game pixel times `scale`, so text matches the pixel art.
struct TextDraw {
  std::string text;
  vec2 position{0.0f};
  vec4 color{1.0f}; // sRGB
  int scale = 1;
  bool shadow = true; // dark copy one pixel down-right, for legibility over the scene
};

struct CameraView {
  mat4 world{1.0f}; // camera-to-world transform
  Camera camera;
};

// Directional sprites: which row of the sheet to show. The entity faces its
// local -Z; row k is the view from k * (360 / directions) degrees counter-
// clockwise (seen from above) around the entity, starting in front of it. So
// 4 rows are front, left side, back, right side; 8 rows add the diagonals.
int spriteDirection(const SpriteRenderer& sprite, const mat4& world, vec3 cameraPosition);
// Sheet frame shown at `seconds`, as (offset.xy, scale.zw) applied to the quad's UVs.
vec4 spriteUvRect(const SpriteRenderer& sprite, f64 seconds, int directionRow = 0);
// Upright card facing horizontally along `right`, at the entity's position and scale.
mat4 uprightCard(const mat4& world, vec3 right);

class PathTracer;
class TexelSplatter;
class CrowdRenderer;

// Shader data structs (FrameData, Atmosphere, ...): shared with HLSL.
using gpu::Atmosphere;
using gpu::PointLight;
// The sun: the first Light without `point`. Returns false (and a default
// direction, no light) if the scene has none.
bool findSun(Scene& scene, vec3& towardsSun, vec3& color);

// The lights every renderer uses: the sun, and the point lights nearest to
// `eye` (at most kMaxPointLights, nearest first; ties keep scene order).
constexpr u32 kMaxPointLights = 8; // the size of FrameData/TraceData::pointLights
struct SceneLights {
  vec3 sunDirection; // towards the sun
  vec3 sunColor;     // linear rgb x intensity; 0 when there is no sun
  PointLight points[kMaxPointLights];
  u32 pointCount = 0;
};
SceneLights gatherLights(Scene& scene, vec3 eye);
Atmosphere makeAtmosphere(Scene& scene, f64 seconds);

// One raster pass target: where and from where to draw the scene.
struct RasterView {
  mat4 view{1.0f}, proj{1.0f};
  rhi::TextureHandle color, normalDepth, depth;
  vec4 viewport{0.0f}; // x, y, width, height in pixels of the targets
  bool clear = true;   // clear the targets (first view drawn into them)
  bool capture = false; // probe atlas: normal/depth target is RGBA32F instead of RGBA16F
  bool meshes = true, sprites = true; // what to draw (the shadow map always includes everything)
  bool lightMask = false; // the light mask holds this view's point-light shadows (same targets and camera)
};

class Renderer {
public:
  explicit Renderer(rhi::Device& device);
  ~Renderer();

  // Once per frame, before any render(). `seconds` drives sprite animation and
  // probe crossfades; pass the game clock so fixed-timestep runs are reproducible.
  void beginFrame(f64 seconds);
  f64 time() const { return time_; }
  u64 frameIndex() const { return frameIndex_; } // +1 per beginFrame
  void render(rhi::CommandList& cmd, Scene& scene, Assets& assets, const CameraView& view, rhi::TextureHandle target,
              rhi::Format targetFormat, u32 width, u32 height, std::span<const TextDraw> texts = {});
  // Size in game pixels of the image produced by the last render() (for UI layout).
  vec2 gameSize() const { return gameSize_; }
  // Width in font pixels of `text` at scale 1 (longest line).
  static int textWidth(std::string_view text);

  // Drop GPU bindings that point at textures; call after Assets::reload() or a
  // texture changed size (Assets::setTexturePixels), or they may reference freed ones.
  void clearTextureCaches();

  // First entity with a Camera component. Returns false if the scene has none.
  static bool findCamera(Scene& scene, CameraView& out);

  rhi::Device& device() { return device_; }
  rhi::ShaderHandle loadShader(const char* name, rhi::ShaderStage stage);
  // Copies `size` bytes into this frame's uniform ring; returns the dynamic offset.
  u32 pushUniform(const void* data, u32 size);
  rhi::BufferHandle uniformBuffer() const { return uniforms_; }
  CrowdRenderer& crowd() { return *crowd_; }

private:
  void ensureTargets(u32 w, u32 h);
  friend class TexelSplatter;
  // Draws the scene into each view. Lights, the draw list and the shadow map are
  // prepared once; billboards face `spriteCamera` (a camera-to-world matrix).
  void drawRaster(rhi::CommandList& cmd, Scene& scene, Assets& assets, std::span<const RasterView> views, const mat4& spriteCamera);
  // Distinct colors of the scene's palette image (max 64), sRGB; returns the count.
  int paletteColors(Scene& scene, Assets& assets, vec4 out[64]);
  // Fits the sun's orthographic frustum around every mesh; returns the shadow texel size in world units.
  f32 fitShadowFrustum(Scene& scene, Assets& assets, vec3 lightDir, mat4& lightViewProj);
  rhi::BindGroupHandle materialGroup(const Texture* texture);
  rhi::BindGroupHandle frameGroup(const Texture* palette); // frame constants + shadow map + palette

  rhi::Device& device_;
  rhi::BufferHandle uniforms_;
  u32 uniformOffset_ = 0;

  rhi::BindGroupLayoutHandle frameLayout_, drawLayout_, materialLayout_, presentLayout_;
  rhi::BindGroupHandle drawGroup_, presentGroup_;
  rhi::PipelineHandle meshPipeline_, spritePipeline_, shadowPipeline_;
  rhi::PipelineHandle meshCapturePipeline_, spriteCapturePipeline_; // same, with an RGBA32F normal/depth target
  rhi::BindGroupHandle shadowFrameGroup_;
  rhi::TextureHandle shadowMap_, shadowDepth_;
  rhi::ShaderHandle presentVs_, presentFs_;
  std::map<rhi::Format, rhi::PipelineHandle> presentPipelines_;
  std::map<u32, rhi::BindGroupHandle> materialGroups_;
  std::map<u32, rhi::BindGroupHandle> frameGroups_; // by palette texture
  rhi::SamplerHandle nearestSampler_;

  rhi::TextureHandle color_, normalDepth_, depth_;
  rhi::TextureHandle lightMask_; // per pixel, the point lights it cannot see (pt_lightmask_hw.hlsl)
  // Screen-space reflections for raster scenes with mirror surfaces.
  void drawReflections(rhi::CommandList& cmd, const mat4& view, const mat4& proj);
  rhi::BindGroupLayoutHandle reflectionLayout_;
  rhi::PipelineHandle reflectionPipeline_;
  rhi::TextureHandle reflected_;                                // scene color with reflections
  rhi::BindGroupHandle reflectionGroup_, presentReflectedGroup_; // read color_ / reflected_
  u32 lowWidth_ = 0, lowHeight_ = 0;

  std::unique_ptr<PathTracer> pathTracer_;
  std::unique_ptr<TexelSplatter> splatter_;
  std::unique_ptr<CrowdRenderer> crowd_;

  void drawTexts(rhi::CommandList& cmd, std::span<const TextDraw> texts, rhi::Format targetFormat, u32 width, u32 height, f32 pixelsPerGamePixel);
  rhi::ShaderHandle uiVs_, uiFs_;
  std::map<rhi::Format, rhi::PipelineHandle> uiPipelines_;
  Texture font_; // built-in pixel font atlas (not owned by Assets)
  rhi::BufferHandle uiVertices_;
  u64 uiCapacity_ = 0;
  vec2 gameSize_{0.0f};
  f64 time_ = 0.0;
  u64 frameIndex_ = 0;
};

} // namespace ace
