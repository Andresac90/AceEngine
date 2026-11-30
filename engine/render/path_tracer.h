// CPU side of the path tracer: flattens the scene's meshes into world-space
// triangles and uploads them for pathtrace.hlsl, with either a BVH the shader
// walks in software or, on GPUs with ray-tracing hardware, acceleration
// structures the hardware traces (pathtrace_hw).
#pragma once
#include "render/renderer.h"
#include <unordered_map>

namespace ace {

class PathTracer {
public:
  explicit PathTracer(Renderer& renderer);
  ~PathTracer();
  // Where to trace into. Each slot keeps its own running average (the screen,
  // and each probe cube face in world-pixel mode).
  struct Target {
    rhi::TextureHandle color, normalDepth;
    vec4 viewport{0.0f};      // x, y, width, height in pixels
    u32 slot = 0;
    bool capture = false;     // normal/depth target is RGBA32F (probe atlas)
    bool skipSprites = false; // primary rays pass through sprites (they are drawn separately)
    mat4 spriteCamera{1.0f};  // camera-to-world of the real camera: billboards face it
    int samples = 0;          // rays per pixel per frame; 0 = the scene's ptSamples
    u32 settleFrames = 0;     // > 0: once this many frames are averaged and nothing changed, stop tracing (keep the image)
    vec2 textureSize{0.0f};   // full size of the color/normalDepth textures (the viewport may be part of them)
  };
  void render(rhi::CommandList& cmd, Scene& scene, Assets& assets, const mat4& view, const mat4& proj, const Target& target);

  using Node = gpu::BvhNode;
  using Triangle = gpu::Triangle;
  // Builds a BVH in place (reorders `tris`). Exposed for tests.
  static void buildBvh(std::vector<Triangle>& tris, std::vector<Node>& nodes);
  // Forget cached texture data (atlas, palette binding): rebuilt on the next render.
  void invalidate() {
    sceneHash_ = 0;
    paletteId_ = 0;
    history_.clear();
    for (auto& [id, b] : buffers_) b.composePalette = 0; // compose bind groups reference the palette texture
  }

private:
  struct Buffers;
  // The steps of render(), in order.
  void spriteCamera(Scene& scene, const Target& target, vec3& cameraRight, vec3& cameraPosition);
  void updateBvh(Scene& scene, Assets& assets, vec3 cameraRight, vec3 cameraPosition);
  void bindScene(const Texture* palette);
  gpu::TraceData frameData(Scene& scene, const mat4& view, const mat4& proj, const Target& target, vec3 cameraPosition);
  bool advanceHistory(gpu::TraceData& d, const mat4& view, const mat4& proj, const Target& target, rhi::TextureHandle palette, bool denoise,
                      u32& parity);
  void recordPasses(rhi::CommandList& cmd, const gpu::TraceData& d, const Target& target, Buffers& buf, u32 parity, bool denoise);
  void rebuild(Scene& scene, Assets& assets, vec3 cameraRight, vec3 cameraPosition);
  void createSceneAccels(const std::vector<Triangle>& tris, u32 opaqueCount);
  void buildAccelerationStructures(rhi::CommandList& cmd);
  Renderer& r_;
  // Hardware ray tracing (the device has ray queries). triangles[] then lists
  // the opaque triangles first and the sprite cards after them, each group in
  // its own bottom level; the crowd's boxes are two more (seated, actors).
  bool hardware_ = false;
  rhi::BufferHandle cornerBuffer_; // 3 world-space corners per triangle: what the scene's bottom levels are built from
  u64 cornerCapacity_ = 0;
  rhi::AccelHandle opaqueAccel_, spriteAccel_, seatedAccel_, actorAccel_, topLevel_;
  u32 opaqueTriangles_ = 0;
  bool sceneAccelDirty_ = false;           // the scene's bottom levels need a build
  u32 crowdBoxesId_ = 0, seatedCount_ = 0; // what the crowd's bottom levels were created for
  u64 seatedVersion_ = ~0ull, actorsFrame_ = ~0ull;
  u64 topLevelSet_ = 0;                    // which bottom levels the top level was last built over
  rhi::BindGroupLayoutHandle layout_;
  rhi::BindGroupHandle group_;
  rhi::PipelineHandle pipelines_[2]; // [RGBA32F normal/depth]
  // Per traced image (screen, or a probe atlas): the accumulated light and the
  // glow (emission, plus the averaged reflection on mirror surfaces), each in
  // two images used in turn (read last frame's, write this frame's: temporal
  // reprojection), last frame's normal/depth, the surface color, and two
  // scratch images for the denoiser.
  struct Buffers {
    vec2 size{0.0f};
    u32 normalDepthId = 0;
    rhi::TextureHandle light[2], glow[2], prevNormalDepth, albedo, scratch[2];
    rhi::BindGroupHandle reproject[2]; // [parity]: reads light[1 - parity], prevNormalDepth, glow[1 - parity]
    rhi::BindGroupHandle denoise[2][3]; // [parity][pass input: light[parity], scratch[0], scratch[1]]
    rhi::BindGroupHandle compose[2];    // [parity]
    rhi::BindGroupHandle copyNormalDepth;
    u32 composeInput = 0;               // which image compose reads (depends on the pass count)
    u32 composePalette = 0;             // palette texture compose was bound to
  };
  Buffers& buffers(const Target& target, bool denoise, rhi::TextureHandle palette);
  void destroy(Buffers& b);
  std::unordered_map<u32, Buffers> buffers_; // by target color texture id
  rhi::BindGroupLayoutHandle denoiseLayout_, composeLayout_, reprojectLayout_, copyLayout_;
  rhi::PipelineHandle denoisePipeline_, composePipeline_, copyPipelines_[2]; // copy: [RGBA32F]
  rhi::BufferHandle nodeBuffer_, triBuffer_, lightBuffer_;
  u64 nodeCapacity_ = 0, triCapacity_ = 0, lightCapacity_ = 0;
  u32 lightCount_ = 0;
  u32 paletteId_ = 0; // palette texture the bind group was built with
  rhi::TextureHandle atlas_; // every texture used by the scene, packed side by side
  u64 sceneHash_ = 0;
  struct History {
    u32 frame = 0;      // frames traced since the history last restarted (seeds the random numbers)
    u32 stillFrames = 0; // frames in a row with the same camera (settling)
    u64 viewHash = 0;   // what was traced (apart from the camera): anything else restarts the history
    u64 lastFrame = 0;  // Renderer::frameIndex() of the last trace into this slot
    u32 parity = 0;     // which of Buffers::light this slot writes next
    bool clamp = false; // the scene changed: shorten every pixel's history once
    mat4 prevViewProj{1.0f}, prevView{1.0f}; // the camera of the last trace (reprojection)
  };
  std::unordered_map<u32, History> history_;
};

} // namespace ace
