#include "render/path_tracer.h"
#include "render/crowd.h"
#include <algorithm>
#include <SDL3/SDL.h>
#include <glm/gtx/component_wise.hpp>
#include <map>

namespace ace {

using namespace rhi;

namespace {
using gpu::TraceData;
constexpr u32 kAtlasSize = 1024;
// A mesh counts as moving (its own group, rebuilt every frame it changes) for
// this many frames after it last changed; then it settles into the still scene.
constexpr u64 kSettleFrames = 30;
constexpr u32 kMaxAccumulatedFrames = 512; // RGBA16F stops gaining precision beyond this
// While anything moves (a crowd, a mesh, a sprite): still pixels average at
// most this many frames (bounce light and shadows change), pixels something
// that moves may cover keep this many (pathtrace.hlsl, the end of fsMain).
constexpr f32 kStillHistory = 32.0f, kMovingHistory = 4.0f, kReflectedHistory = 8.0f; // crowd poses hold 5 frames at 60 fps (12 fps clips)

u64 hashBytes(u64 h, const void* data, size_t size) { // FNV-1a
  for (size_t i = 0; i < size; i++) h = (h ^ ((const u8*)data)[i]) * 1099511628211ull;
  return h;
}

// A local box moved into the world: the box around its eight transformed corners.
Aabb worldBox(const Aabb& local, const mat4& world) {
  Aabb b;
  for (int c = 0; c < 8; c++)
    b.grow(vec3(world * vec4(c & 1 ? local.max.x : local.min.x, c & 2 ? local.max.y : local.min.y, c & 4 ? local.max.z : local.min.z, 1.0f)));
  return b;
}
} // namespace

PathTracer::PathTracer(Renderer& renderer) : r_(renderer) {
  Device& dev = r_.device();
  BindGroupLayoutDesc l;
  l.bindings[0] = BindingType::UniformBuffer;
  l.bindings[1] = BindingType::StorageBuffer;
  l.bindings[2] = BindingType::StorageBuffer;
  l.bindings[3] = BindingType::StorageBuffer;
  l.bindings[4] = BindingType::Texture;
  l.bindings[5] = BindingType::Texture;
  // With ray-tracing hardware the shader traces against a top level
  // (pathtrace_hw), else it walks the BVH in nodes[] (pathtrace).
  hardware_ = dev.supportsRayQueries();
  if (hardware_) {
    l.bindings[6] = BindingType::AccelerationStructure;
    topLevel_ = dev.createAccel({.maxInstances = kTopLevelInstances, .name = "path tracer top level"});
  }
  layout_ = dev.createBindGroupLayout(l);
  const char* shader = hardware_ ? "pathtrace_hw" : "pathtrace";
  PipelineDesc p;
  p.name = shader;
  p.vertexShader = r_.loadShader(shader, ShaderStage::Vertex);
  p.fragmentShader = r_.loadShader(shader, ShaderStage::Fragment);
  BindGroupLayoutDesc rl;
  rl.bindings[0] = rl.bindings[1] = rl.bindings[2] = BindingType::Texture; // last frame's light, normal/depth, glow
  reprojectLayout_ = dev.createBindGroupLayout(rl);
  p.bindGroupLayouts[0] = layout_;
  p.bindGroupLayouts[1] = r_.crowd().traceLayout();
  p.bindGroupLayouts[2] = reprojectLayout_;
  p.cull = CullMode::None;
  p.colorCount = 4; // light (rgb, a = frames averaged), normal/depth, surface color, glow (emission + reflection)
  p.colorFormats[0] = p.colorFormats[2] = p.colorFormats[3] = Format::RGBA16F;
  // No blending: the shader averages with the reprojected history itself, and
  // overwriting means nothing left in a new target (even NaN) can leak in.
  for (int capture = 0; capture < 2; capture++) {
    p.colorFormats[1] = capture ? Format::RGBA32F : Format::RGBA16F;
    pipelines_[capture] = dev.createPipeline(p);
    ACE_ASSERT(pipelines_[capture], "failed to create path tracing pipeline");
  }
  if (hardware_) { // raster point-light shadows: the same scene and crowd groups, one R8 target
    PipelineDesc m;
    m.name = "pt_lightmask_hw";
    m.vertexShader = r_.loadShader("pt_lightmask_hw", ShaderStage::Vertex);
    m.fragmentShader = r_.loadShader("pt_lightmask_hw", ShaderStage::Fragment);
    m.bindGroupLayouts[0] = layout_;
    m.bindGroupLayouts[1] = r_.crowd().traceLayout();
    m.colorFormats[0] = Format::R8;
    m.cull = CullMode::None;
    lightMaskPipeline_ = dev.createPipeline(m);
    ACE_ASSERT(lightMaskPipeline_, "failed to create the light mask pipeline");
  }
  BindGroupLayoutDesc cpl;
  cpl.bindings[0] = BindingType::Texture;
  copyLayout_ = dev.createBindGroupLayout(cpl);
  PipelineDesc cpy;
  cpy.name = "pt copy normal/depth";
  cpy.vertexShader = r_.loadShader("pt_copy", ShaderStage::Vertex);
  cpy.fragmentShader = r_.loadShader("pt_copy", ShaderStage::Fragment);
  cpy.bindGroupLayouts[0] = copyLayout_;
  cpy.cull = CullMode::None;
  for (int capture = 0; capture < 2; capture++) {
    cpy.colorFormats[0] = capture ? Format::RGBA32F : Format::RGBA16F;
    copyPipelines_[capture] = dev.createPipeline(cpy);
    ACE_ASSERT(copyPipelines_[capture], "failed to create the normal/depth copy pipeline");
  }
  atlas_ = dev.createTexture({kAtlasSize, kAtlasSize, Format::RGBA8_SRGB, TextureUsage_Sampled, "path tracer atlas"});

  BindGroupLayoutDesc dl;
  dl.bindings[0] = BindingType::UniformBuffer;
  dl.bindings[1] = dl.bindings[2] = BindingType::Texture; // light (a: frames averaged), normal/depth
  denoiseLayout_ = dev.createBindGroupLayout(dl);
  BindGroupLayoutDesc cl;
  cl.bindings[0] = BindingType::UniformBuffer;
  for (int b = 1; b <= 5; b++) cl.bindings[b] = BindingType::Texture;
  composeLayout_ = dev.createBindGroupLayout(cl);
  PipelineDesc dp;
  dp.name = "pt denoise";
  dp.vertexShader = r_.loadShader("pt_denoise", ShaderStage::Vertex);
  dp.fragmentShader = r_.loadShader("pt_denoise", ShaderStage::Fragment);
  dp.bindGroupLayouts[0] = denoiseLayout_;
  dp.colorFormats[0] = Format::RGBA16F;
  dp.cull = CullMode::None;
  denoisePipeline_ = dev.createPipeline(dp);
  dp.name = "pt compose";
  dp.vertexShader = r_.loadShader("pt_compose", ShaderStage::Vertex);
  dp.fragmentShader = r_.loadShader("pt_compose", ShaderStage::Fragment);
  dp.bindGroupLayouts[0] = composeLayout_;
  composePipeline_ = dev.createPipeline(dp);
  ACE_ASSERT(denoisePipeline_ && composePipeline_, "failed to create the denoising pipelines");
}

PathTracer::~PathTracer() {
  for (auto& [id, b] : buffers_) destroy(b);
  Device& dev = r_.device();
  for (AccelHandle a : {stillAccel_.handle, movingAccel_.handle, spriteAccel_.handle, seatedAccel_, actorAccel_, topLevel_}) dev.destroy(a);
  dev.destroy(cornerBuffer_);
}

void PathTracer::destroy(Buffers& b) {
  Device& dev = r_.device();
  for (int p = 0; p < 2; p++) {
    for (BindGroupHandle g : b.denoise[p]) dev.destroy(g);
    dev.destroy(b.compose[p]);
    dev.destroy(b.reproject[p]);
  }
  dev.destroy(b.copyNormalDepth);
  for (TextureHandle t : {b.light[0], b.light[1], b.glow[0], b.glow[1], b.prevNormalDepth, b.albedo, b.scratch[0], b.scratch[1]}) dev.destroy(t);
  b = Buffers{};
}

namespace {
using gpu::DenoiseData;
using gpu::ComposeData;
constexpr int kDenoisePasses = 3; // tap spacing 1, 2, 4
} // namespace

PathTracer::Buffers& PathTracer::buffers(const Target& target, bool denoise, TextureHandle palette) {
  Device& dev = r_.device();
  Buffers& b = buffers_[target.color.id];
  if (b.size != target.textureSize || b.normalDepthId != target.normalDepth.id) {
    if (b.albedo) {
      dev.waitIdle();
      destroy(b);
    }
    b.size = target.textureSize;
    b.normalDepthId = target.normalDepth.id;
    u32 w = (u32)target.textureSize.x, h = (u32)target.textureSize.y, rt = TextureUsage_RenderTarget | TextureUsage_Sampled;
    b.light[0] = dev.createTexture({w, h, Format::RGBA16F, rt, "pt light a"});
    b.light[1] = dev.createTexture({w, h, Format::RGBA16F, rt, "pt light b"});
    b.glow[0] = dev.createTexture({w, h, Format::RGBA16F, rt, "pt glow a"});
    b.glow[1] = dev.createTexture({w, h, Format::RGBA16F, rt, "pt glow b"});
    b.prevNormalDepth = dev.createTexture({w, h, target.capture ? Format::RGBA32F : Format::RGBA16F, rt, "pt previous normal/depth"});
    b.albedo = dev.createTexture({w, h, Format::RGBA16F, rt, "pt surface color"});
    b.scratch[0] = dev.createTexture({w, h, Format::RGBA16F, rt, "pt denoise a"});
    b.scratch[1] = dev.createTexture({w, h, Format::RGBA16F, rt, "pt denoise b"});
    for (int p = 0; p < 2; p++) {
      TextureHandle inputs[3] = {b.light[p], b.scratch[0], b.scratch[1]};
      for (int k = 0; k < 3; k++) {
        BindGroupDesc g;
        g.layout = denoiseLayout_;
        g.entries[0].buffer = r_.uniformBuffer();
        g.entries[0].size = sizeof(DenoiseData);
        g.entries[1].texture = inputs[k];
        g.entries[2].texture = target.normalDepth;
        b.denoise[p][k] = dev.createBindGroup(g);
      }
      BindGroupDesc rg;
      rg.layout = reprojectLayout_;
      rg.entries[0].texture = b.light[1 - p];
      rg.entries[1].texture = b.prevNormalDepth;
      rg.entries[2].texture = b.glow[1 - p];
      b.reproject[p] = dev.createBindGroup(rg);
    }
    BindGroupDesc cg;
    cg.layout = copyLayout_;
    cg.entries[0].texture = target.normalDepth;
    b.copyNormalDepth = dev.createBindGroup(cg);
  }
  // Pass k writes scratch[k % 2]; compose reads the last one (or the raw light).
  u32 input = denoise ? (u32)((kDenoisePasses - 1) % 2) + 1 : 0;
  if (!b.compose[0] || b.composeInput != input || b.composePalette != palette.id) {
    for (int p = 0; p < 2; p++) {
      if (b.compose[p]) dev.destroy(b.compose[p]);
      TextureHandle inputs[3] = {b.light[p], b.scratch[0], b.scratch[1]};
      BindGroupDesc g;
      g.layout = composeLayout_;
      g.entries[0].buffer = r_.uniformBuffer();
      g.entries[0].size = sizeof(ComposeData);
      g.entries[1].texture = inputs[input];
      g.entries[2].texture = b.albedo;
      g.entries[3].texture = b.glow[p];
      g.entries[4].texture = palette;
      g.entries[5].texture = target.normalDepth;
      b.compose[p] = dev.createBindGroup(g);
    }
    b.composeInput = input;
    b.composePalette = palette.id;
  }
  return b;
}

// Binned surface-area heuristic: split where (area x triangles) of the two
// halves is cheapest, trying 16 positions on each axis.
// shortcut: the software walk rebuilds it whenever anything moves; a second
// small BVH over the moving group (as the hardware path has) would fix that.
static f32 area(const Aabb& b) {
  vec3 e = b.max - b.min;
  return e.x * e.y + e.y * e.z + e.z * e.x;
}
void PathTracer::buildBvh(std::vector<Triangle>& tris, std::vector<Node>& nodes) {
  nodes.clear();
  nodes.reserve(tris.size() * 2 + 1);
  nodes.push_back(Node{vec3(0), 0, vec3(0), 0});
  if (tris.empty()) return;
  auto centroid = [](const Triangle& t) { return vec3(t.v0) + (vec3(t.e1) + vec3(t.e2)) / 3.0f; };
  struct Range {
    u32 node, first, count;
  };
  std::vector<Range> todo{{0, 0, (u32)tris.size()}};
  while (!todo.empty()) {
    Range r = todo.back();
    todo.pop_back();
    Aabb box, cbox;
    for (u32 i = r.first; i < r.first + r.count; i++) {
      const Triangle& t = tris[i];
      box.grow(vec3(t.v0));
      box.grow(vec3(t.v0 + t.e1));
      box.grow(vec3(t.v0 + t.e2));
      cbox.grow(centroid(t));
    }
    nodes[r.node].boxMin = box.min;
    nodes[r.node].boxMax = box.max;
    vec3 extent = cbox.max - cbox.min;
    constexpr int kBins = 16;
    int bestAxis = -1, bestBin = 0;
    f32 bestCost = area(box) * (f32)r.count; // cost of staying a leaf
    for (int axis = 0; axis < 3 && r.count > 2; axis++) {
      if (extent[axis] <= 0.0f) continue;
      Aabb bins[kBins];
      u32 counts[kBins] = {};
      f32 scale = (f32)kBins / extent[axis];
      for (u32 i = r.first; i < r.first + r.count; i++) {
        const Triangle& t = tris[i];
        int b = std::min(kBins - 1, (int)((centroid(t)[axis] - cbox.min[axis]) * scale));
        counts[b]++;
        bins[b].grow(vec3(t.v0));
        bins[b].grow(vec3(t.v0 + t.e1));
        bins[b].grow(vec3(t.v0 + t.e2));
      }
      f32 rightCost[kBins] = {};
      Aabb acc;
      u32 n = 0;
      for (int b = kBins - 1; b > 0; b--) { // right side: bins b..end
        n += counts[b];
        if (counts[b]) acc.grow(bins[b].min), acc.grow(bins[b].max);
        rightCost[b] = n ? area(acc) * (f32)n : 0.0f;
      }
      acc = Aabb();
      n = 0;
      for (int b = 1; b < kBins; b++) { // split between bin b-1 and b
        n += counts[b - 1];
        if (counts[b - 1]) acc.grow(bins[b - 1].min), acc.grow(bins[b - 1].max);
        f32 cost = (n ? area(acc) * (f32)n : 0.0f) + rightCost[b] + area(box) * 0.5f; // + traversal cost
        if (n > 0 && n < r.count && cost < bestCost) {
          bestCost = cost;
          bestAxis = axis;
          bestBin = b;
        }
      }
    }
    if (bestAxis < 0 && r.count <= 4) { // a leaf is cheapest
      nodes[r.node].leftFirst = r.first;
      nodes[r.node].count = r.count;
      continue;
    }
    u32 mid;
    if (bestAxis >= 0) {
      // Same bin formula as above, so both sides are non-empty.
      f32 scale = (f32)kBins / extent[bestAxis];
      auto it = std::partition(tris.begin() + r.first, tris.begin() + r.first + r.count, [&](const Triangle& t) {
        return std::min(kBins - 1, (int)((centroid(t)[bestAxis] - cbox.min[bestAxis]) * scale)) < bestBin;
      });
      mid = (u32)(it - (tris.begin() + r.first));
    } else { // many triangles with the same centroid range: split in half anyway
      int axis = extent.x > extent.y ? (extent.x > extent.z ? 0 : 2) : (extent.y > extent.z ? 1 : 2);
      mid = r.count / 2;
      std::nth_element(tris.begin() + r.first, tris.begin() + r.first + mid, tris.begin() + r.first + r.count,
                       [&](const Triangle& a, const Triangle& b) { return centroid(a)[axis] < centroid(b)[axis]; });
    }
    u32 left = (u32)nodes.size();
    nodes.push_back({});
    nodes.push_back({});
    nodes[r.node].leftFirst = left;
    nodes[r.node].count = 0;
    todo.push_back({left, r.first, mid});
    todo.push_back({left + 1, r.first + mid, r.count - mid});
  }
}

// ---------------------------------------------------------------- the scene
//
// The path tracer keeps the scene as world-space triangles (tris_), in three
// groups: still meshes, moving meshes (changed in the last kSettleFrames
// frames), then sprite cards. A change to a moving mesh or a sprite rewrites
// only the groups after the still meshes; a change to the still set rebuilds
// everything. (The software walk has one BVH over all of it and rebuilds it
// whenever anything changes.) Whatever changed is also boxed (movingBoxes_):
// rays passing those boxes keep a short history, so only that part of the
// image starts over (pathtrace.hlsl, kRayTrackMoving).

// Rebuilds the triangles when anything that shapes them changed (hashed per
// entity, so a still scene costs only the hashes).
void PathTracer::updateScene(Scene& scene, Assets& assets, vec3 cameraRight, vec3 cameraPosition) {
  u64 frame = r_.frameIndex();
  if (frame != movingBoxesFrame_) { // boxes collect over the frame (world pixels trace several views)
    movingBoxes_.clear();
    movingBoxesFrame_ = frame;
  }
  bool firstBuild = rebuildAll_; // everything there now is the still scene
  rebuildAll_ = false;
  bool changed = firstBuild;
  u64 stillKey = 14695981039346656037ull; // which entities are still, and how they look
  // Records the entity's look; true while it counts as moving.
  auto track = [&](entt::entity e, u64 hash, const Aabb& box) {
    Tracked& t = tracked_[(u32)e];
    if (t.lastSeen == 0 && firstBuild) {
      t.hash = hash; // part of the first build: still from the start
    } else if (t.lastSeen == 0 || t.hash != hash) {
      addMovingBox(t.lastSeen == 0 ? box : Aabb{glm::min(t.box.min, box.min), glm::max(t.box.max, box.max)}); // where it was and is
      t.hash = hash;
      t.changedFrame = frame;
      changed = true;
    }
    t.box = box;
    t.lastSeen = frame;
    return t.changedFrame != kNever && frame - t.changedFrame < kSettleFrames;
  };
  for (auto [e, t, m] : scene.reg.view<Transform, MeshRenderer>().each()) {
    u64 h = meshHash(t, m);
    if (!track(e, h, worldBox(assets.mesh(m.mesh)->bounds, t.world))) stillKey = hashBytes(hashBytes(stillKey, &e, sizeof(e)), &h, sizeof(h));
  }
  f64 seconds = r_.time();
  for (auto [e, t, s] : scene.reg.view<Transform, SpriteRenderer>().each())
    track(e, spriteHash(t, s, seconds, cameraRight, cameraPosition), worldBox(assets.mesh("builtin:quad")->bounds, spriteModel(t, s, cameraRight)));
  for (auto it = tracked_.begin(); it != tracked_.end();) { // removed entities: where they were
    if (it->second.lastSeen == frame) {
      ++it;
      continue;
    }
    addMovingBox(it->second.box);
    it = tracked_.erase(it);
    changed = true;
  }
  if (!changed) return;
  bool all = !hardware_ || stillKey != stillKey_ || firstBuild;
  stillKey_ = stillKey;
  rebuild(scene, assets, cameraRight, cameraPosition, all);
}

bool PathTracer::moving(entt::entity e) const {
  auto it = tracked_.find((u32)e);
  return it != tracked_.end() && it->second.changedFrame != kNever && r_.frameIndex() - it->second.changedFrame < kSettleFrames;
}

// Adds a box around something that changed this frame. At most 4 are kept
// (TraceData.movingMin/Max): a fifth grows the box it enlarges least.
void PathTracer::addMovingBox(const Aabb& box) {
  if (movingBoxes_.size() < 4) {
    movingBoxes_.push_back(box);
    return;
  }
  auto merged = [&](const Aabb& a) { return Aabb{glm::min(a.min, box.min), glm::max(a.max, box.max)}; };
  auto growth = [&](const Aabb& a) { return area(merged(a)) - area(a); };
  Aabb& best = *std::min_element(movingBoxes_.begin(), movingBoxes_.end(), [&](const Aabb& a, const Aabb& b) { return growth(a) < growth(b); });
  best = merged(best);
}

// Everything that shapes an entity's triangles, hashed.
u64 PathTracer::meshHash(const Transform& t, const MeshRenderer& m) {
  u64 h = hashBytes(14695981039346656037ull, &t.world, sizeof(mat4));
  h = hashBytes(h, m.mesh.data(), m.mesh.size());
  h = hashBytes(h, m.texture.data(), m.texture.size());
  h = hashBytes(h, &m.color, sizeof(vec4));
  h = hashBytes(h, &m.emissive, sizeof(vec3));
  h = hashBytes(h, &m.worldTexels, sizeof(bool));
  h = hashBytes(h, &m.reflectivity, sizeof(f32));
  return hashBytes(h, &m.roughness, sizeof(f32));
}
u64 PathTracer::spriteHash(const Transform& t, const SpriteRenderer& s, f64 seconds, vec3 cameraRight, vec3 cameraPosition) {
  vec4 uvRect = spriteUvRect(s, seconds, spriteDirection(s, t.world, cameraPosition)); // animation frame and view angle
  mat4 model = spriteModel(t, s, cameraRight);                                        // billboards turn with the camera
  u64 h = hashBytes(14695981039346656037ull, &model, sizeof(mat4));
  h = hashBytes(h, s.texture.data(), s.texture.size());
  h = hashBytes(h, &s.color, sizeof(vec4));
  return hashBytes(h, &uvRect, sizeof(vec4));
}
mat4 PathTracer::spriteModel(const Transform& t, const SpriteRenderer& s, vec3 cameraRight) {
  return (s.billboard ? uprightCard(t.world, cameraRight) : t.world) * glm::scale(mat4(1.0f), vec3(s.size, 1.0f));
}

// The atlas rectangle (x, y, width, height in texels) of a texture, packing it
// in if it is new: left to right in rows ("shelves").
// shortcut: fixed 1024x1024 atlas, repacked with every full rebuild; textures
// that do not fit are drawn untextured (with a warning). Grow or page it when that happens.
vec4 PathTracer::atlasRect(const Texture* tex) {
  if (tex->width <= 1 && tex->height <= 1) return vec4(0.0f); // plain white: no texture
  auto it = atlasRects_.find(tex);
  if (it != atlasRects_.end()) return it->second;
  if (atlasPen_.x + tex->width > kAtlasSize) atlasPen_ = glm::uvec3(0, atlasPen_.y + atlasPen_.z, 0); // next shelf
  if (tex->width > kAtlasSize || atlasPen_.y + tex->height > kAtlasSize) {
    ACE_WARN("path tracer: texture atlas is full; a %ux%u texture is drawn untextured", tex->width, tex->height);
    return atlasRects_[tex] = vec4(0.0f);
  }
  for (u32 y = 0; y < tex->height; y++)
    memcpy(&atlasPixels_[((size_t)(atlasPen_.y + y) * kAtlasSize + atlasPen_.x) * 4], &tex->pixels[(size_t)y * tex->width * 4], (size_t)tex->width * 4);
  vec4 rect((f32)atlasPen_.x, (f32)atlasPen_.y, (f32)tex->width, (f32)tex->height);
  atlasPen_.x += tex->width;
  atlasPen_.z = std::max(atlasPen_.z, tex->height);
  atlasDirty_ = true;
  return atlasRects_[tex] = rect;
}

// Appends a mesh's triangles in world space, with everything the shader needs to shade them.
void PathTracer::addMesh(const Mesh* mesh, const mat4& world, vec4 color, vec3 emissive, vec4 atlasRect, u32 flags, vec4 uvRect, f32 reflectivity,
                         f32 roughness) {
  mat3 nm = glm::transpose(glm::inverse(mat3(world)));
  if (atlasRect.z > 0.0f) flags |= gpu::kTriTextured;
  for (size_t i = 0; i + 2 < mesh->indices.size(); i += 3) {
    const Vertex& a = mesh->vertices[mesh->indices[i]];
    const Vertex& b = mesh->vertices[mesh->indices[i + 1]];
    const Vertex& c = mesh->vertices[mesh->indices[i + 2]];
    vec3 p0 = vec3(world * vec4(a.position, 1)), p1 = vec3(world * vec4(b.position, 1)), p2 = vec3(world * vec4(c.position, 1));
    // Each corner's sRGB vertex color rides in the spare w of v0/e1/e2 as
    // r + 256 g + 65536 b (exact in a float); the shader interpolates them
    // like the raster path does. One color per triangle showed every terrain
    // triangle as a flat patch ("squares") in path-traced images.
    auto rgb = [](const Vertex& v) { return (f32)v.color[0] + 256.0f * v.color[1] + 65536.0f * v.color[2]; };
    Triangle tri{};
    tri.v0 = p0;
    tri.e1 = p1 - p0;
    tri.e2 = p2 - p0;
    tri.packedColor0 = rgb(a);
    tri.packedColor1 = rgb(b);
    tri.packedColor2 = rgb(c);
    tri.n0 = glm::normalize(nm * a.normal);
    tri.n1 = glm::normalize(nm * b.normal);
    tri.n2 = glm::normalize(nm * c.normal);
    tri.color = toLinear(color); // the material color; vertex alpha is unused here (cutouts come from textures)
    tri.emissive = toLinear(emissive);
    tri.reflectivity = glm::clamp(reflectivity, 0.0f, 1.0f);
    auto uv = [&](const Vertex& v) { return v.uv * vec2(uvRect.z, uvRect.w) + vec2(uvRect.x, uvRect.y); };
    tri.uv0 = uv(a);
    tri.uv1 = uv(b);
    tri.uv2 = uv(c);
    tri.flags = flags;
    tri.roughness = std::max(roughness, 0.0f);
    tri.atlasOrigin = vec2(atlasRect.x, atlasRect.y);
    tri.atlasSize = vec2(atlasRect.z, atlasRect.w);
    tris_.push_back(tri);
  }
}

// Rebuilds the triangles from the still meshes on (`all`), or only the moving
// meshes and sprite cards after them, then the lights and the GPU copies.
void PathTracer::rebuild(Scene& scene, Assets& assets, vec3 cameraRight, vec3 cameraPosition, bool all) {
  if (all) {
    atlasPixels_.assign((size_t)kAtlasSize * kAtlasSize * 4, 255);
    atlasRects_.clear();
    atlasPen_ = glm::uvec3(0);
    atlasDirty_ = true;
    tris_.clear();
  }
  auto addMeshes = [&](bool movingOnes) {
    for (auto [e, t, m] : scene.reg.view<Transform, MeshRenderer>().each())
      if (moving(e) == movingOnes)
        addMesh(assets.mesh(m.mesh), t.world, m.color, m.emissive, atlasRect(assets.texture(m.texture)), m.worldTexels ? gpu::kTriWorldTexels : 0u,
                vec4(0, 0, 1, 1), m.reflectivity, m.roughness);
  };
  if (all) {
    addMeshes(false);
    stillTriangles_ = (u32)tris_.size();
  }
  tris_.resize(stillTriangles_);
  addMeshes(true);
  movingTriangles_ = (u32)tris_.size() - stillTriangles_;
  const Mesh* quad = assets.mesh("builtin:quad");
  f64 seconds = r_.time();
  for (auto [e, t, s] : scene.reg.view<Transform, SpriteRenderer>().each())
    addMesh(quad, spriteModel(t, s, cameraRight), s.color, vec3(0.0f), atlasRect(assets.texture(s.texture)), gpu::kTriSprite,
            spriteUvRect(s, seconds, spriteDirection(s, t.world, cameraPosition)));
  if (atlasDirty_) r_.device().writeTexture(atlas_, atlasPixels_.data());
  atlasDirty_ = false;

  std::vector<Node> nodes;
  if (hardware_) nodes.push_back(Node{}); // the hardware builds its own structures; buffers cannot be empty
  else buildBvh(tris_, nodes);           // reorders tris_ (the software walk has no groups)
  if (tris_.empty()) tris_.push_back(Triangle{});
  std::vector<gpu::EmissiveTriangle> lights = emissiveTriangles();

  Device& dev = r_.device();
  bool grew = false;
  auto fit = [&](BufferHandle& buffer, u64& capacity, u64 bytes, const char* name) {
    if (bytes <= capacity) return;
    if (buffer) dev.destroy(buffer);
    capacity = bytes * 3 / 2;
    buffer = dev.createBuffer({capacity, BufferUsage_Storage, name});
    grew = true;
  };
  dev.waitIdle(); // the previous frame may still be reading these buffers
  fit(nodeBuffer_, nodeCapacity_, nodes.size() * sizeof(Node), "bvh nodes");
  fit(triBuffer_, triCapacity_, tris_.size() * sizeof(Triangle), "bvh triangles");
  fit(lightBuffer_, lightCapacity_, lights.size() * sizeof(gpu::EmissiveTriangle), "bvh lights");
  u32 first = all || grew ? 0 : stillTriangles_; // the still triangles are already there
  dev.writeBuffer(nodeBuffer_, 0, nodes.data(), nodes.size() * sizeof(Node));
  dev.writeBuffer(triBuffer_, (u64)first * sizeof(Triangle), tris_.data() + first, (tris_.size() - first) * sizeof(Triangle));
  dev.writeBuffer(lightBuffer_, 0, lights.data(), lights.size() * sizeof(gpu::EmissiveTriangle));
  if (grew && group_) {
    dev.destroy(group_); // recreated in render() against the new buffers
    group_ = {};
  }
  if (hardware_) createSceneAccels(all);
}

// Emissive triangles, by index into tris_, for direct light sampling. Each is
// picked with probability proportional to its power (area x brightness): with
// uniform picking, a few big flood panels next to a thousand tiny scoreboard
// pixels got almost no samples, and the image was noisy. The shader searches
// the cumulative probabilities and divides by the probability.
std::vector<gpu::EmissiveTriangle> PathTracer::emissiveTriangles() {
  std::vector<gpu::EmissiveTriangle> lights;
  f64 totalPower = 0.0;
  for (u32 i = 0; i < tris_.size(); i++) {
    f32 area = 0.5f * glm::length(glm::cross(tris_[i].e1, tris_[i].e2));
    f32 brightness = glm::dot(tris_[i].emissive, vec3(0.2126f, 0.7152f, 0.0722f));
    if (glm::compMax(tris_[i].emissive) <= 0.0f || area <= 0.0f) continue;
    f32 power = area * std::max(brightness, 1e-6f); // turned into a probability below
    lights.push_back({i, area, 0.0f, power});
    totalPower += power;
  }
  f64 running = 0.0;
  for (gpu::EmissiveTriangle& l : lights) {
    running += l.probability;
    l.probability = (f32)(l.probability / totalPower);
    l.cumulativeProbability = (f32)(running / totalPower);
  }
  if (!lights.empty()) lights.back().cumulativeProbability = 1.0f; // rounding must not leave a gap at the end
  lightCount_ = (u32)lights.size();
  if (lights.empty()) lights.push_back({}); // buffers cannot be empty
  return lights;
}

// The scene's bottom levels, one per group of tris_ (still meshes, moving
// meshes, sprite cards), built at the next buildAccelerationStructures. The
// still one is only re-created with `all`.
void PathTracer::createSceneAccels(bool all) {
  Device& dev = r_.device();
  std::vector<vec3> corners;
  corners.reserve(tris_.size() * 3);
  for (const Triangle& t : tris_) corners.insert(corners.end(), {t.v0, t.v0 + t.e1, t.v0 + t.e2});
  u64 bytes = corners.size() * sizeof(vec3);
  if (bytes > cornerCapacity_) {
    dev.destroy(cornerBuffer_);
    cornerCapacity_ = bytes * 3 / 2;
    cornerBuffer_ = dev.createBuffer({cornerCapacity_, BufferUsage_AccelInput, "path tracer triangle corners"});
    all = true; // every bottom level reads the new buffer
  }
  u32 first = all ? 0 : stillTriangles_;
  dev.writeBuffer(cornerBuffer_, (u64)first * 3 * sizeof(vec3), corners.data() + (size_t)first * 3, bytes - (u64)first * 3 * sizeof(vec3));
  // The triangles [start, start + count) as a bottom level; kept (and rebuilt
  // in place) while the range is the same.
  auto group = [&](SceneAccel& a, u32 start, u32 count, bool opaque, const char* name) {
    if (a.handle && a.start == start && a.count == count && !all) return;
    dev.destroy(a.handle);
    a = {{}, start, count};
    if (count == 0) return;
    AccelDesc d{.geometryCount = 1, .name = name};
    d.geometries[0] = {cornerBuffer_, (u64)start * 3 * sizeof(vec3), count, false, opaque};
    a.handle = dev.createAccel(d);
  };
  if (all) group(stillAccel_, 0, stillTriangles_, true, "path tracer still meshes");
  group(movingAccel_, stillTriangles_, movingTriangles_, true, "path tracer moving meshes");
  u32 sprites = (u32)tris_.size() - stillTriangles_ - movingTriangles_;
  group(spriteAccel_, stillTriangles_ + movingTriangles_, sprites, false, "path tracer sprites"); // not opaque: the shader tests the texels
  stillAccelDirty_ |= all;
  dynamicAccelDirty_ = true;
}

// Builds what changed and the top level over it. The still meshes change with
// the still set, the moving meshes and sprites with any change, the seated
// crowd with its boxes (a load, or a refit during an event), the actors every
// frame. The crowd's bottom levels are re-created when a crowd loads (a new
// boxes buffer, a new count).
void PathTracer::buildAccelerationStructures(CommandList& cmd) {
  Device& dev = r_.device();
  CrowdRenderer& crowd = r_.crowd();
  bool changed = stillAccelDirty_ || dynamicAccelDirty_;
  if (stillAccelDirty_ && stillAccel_.handle) cmd.buildAccel(stillAccel_.handle);
  if (dynamicAccelDirty_) {
    if (movingAccel_.handle) cmd.buildAccel(movingAccel_.handle);
    if (spriteAccel_.handle) cmd.buildAccel(spriteAccel_.handle);
  }
  stillAccelDirty_ = dynamicAccelDirty_ = false;
  u32 seated = crowd.active() ? crowd.seatedPeople() : 0;
  if (crowd.active() && (crowd.boxes().id != crowdBoxesId_ || seated != seatedCount_)) {
    dev.destroy(seatedAccel_);
    dev.destroy(actorAccel_);
    seatedAccel_ = {};
    if (seated > 0) {
      AccelDesc d{.geometryCount = 1, .name = "crowd seated people"};
      d.geometries[0] = {crowd.boxes(), 0, seated, true, false};
      seatedAccel_ = dev.createAccel(d);
    }
    AccelDesc d{.geometryCount = 1, .name = "crowd actors"};
    d.geometries[0] = {crowd.boxes(), (u64)seated * sizeof(Aabb), CrowdRenderer::kMaxActors, true, false};
    actorAccel_ = dev.createAccel(d);
    crowdBoxesId_ = crowd.boxes().id;
    seatedCount_ = seated;
    seatedVersion_ = ~0ull;
  }
  if (seatedAccel_ && crowd.boxesVersion() != seatedVersion_) {
    cmd.buildAccel(seatedAccel_);
    seatedVersion_ = crowd.boxesVersion();
    changed = true;
  }
  bool actors = crowd.active() && crowd.actors() > 0 && actorAccel_;
  if (actors && r_.frameIndex() != actorsFrame_) {
    cmd.buildAccel(actorAccel_);
    actorsFrame_ = r_.frameIndex();
    changed = true;
  }
  // The top level: rebuilt when a bottom level was (its contents moved) or the
  // set of instances changed. InstanceID = the instance's first triangle or person.
  AccelInstance instances[kTopLevelInstances];
  u32 count = 0;
  for (const SceneAccel* a : {&stillAccel_, &movingAccel_, &spriteAccel_})
    if (a->handle) instances[count++] = {.bottom = a->handle, .id = a->start};
  if (crowd.active() && seatedAccel_) instances[count++] = {.bottom = seatedAccel_, .id = 0, .mask = 2}; // kInstanceSeated (pathtrace.hlsl)
  if (actors) instances[count++] = {.bottom = actorAccel_, .id = seated};
  u64 set = 0;
  for (u32 i = 0; i < count; i++) set = set * 31 + instances[i].bottom.id + 1;
  if (changed || set != topLevelSet_) cmd.buildAccel(topLevel_, {instances, count});
  topLevelSet_ = set;
}

// ---------------------------------------------------------------- frames

// The scene's GPU data, up to date for this frame (steps 1 and 2 of render).
void PathTracer::prepareScene(CommandList& cmd, Scene& scene, Assets& assets, const Target& target, vec3& cameraPosition) {
  vec3 cameraRight;
  spriteCamera(scene, target, cameraRight, cameraPosition);
  updateScene(scene, assets, cameraRight, cameraPosition);
  if (hardware_) buildAccelerationStructures(cmd);
}

// One path-traced frame into `target`, in five steps:
//   1. the sprite camera   2. the scene (rebuilt only where it changed)
//   3. the frame's constants   4. the history (what last frame's light is worth)
//   5. the GPU passes: trace, keep normal/depth, denoise, compose.
void PathTracer::render(CommandList& cmd, Scene& scene, Assets& assets, const mat4& view, const mat4& proj, const Target& target) {
  vec3 cameraPosition;
  prepareScene(cmd, scene, assets, target, cameraPosition);
  const Texture* palette = assets.texture(scene.settings.palette); // white 1x1 when unset
  bindScene(palette);
  TraceData d = frameData(scene, view, proj, target, cameraPosition);
  bool denoise = scene.settings.denoise;
  u32 parity = 0;
  if (!advanceHistory(d, view, proj, target, palette->handle, denoise, parity)) return; // settled: keep the image
  recordPasses(cmd, d, target, buffers(target, denoise, palette->handle), parity, denoise);
}

// Raster point-light shadows: traces into `mask` (R8, `size` pixels, the
// raster camera's view) which point lights each pixel cannot see
// (pt_lightmask_hw.hlsl). Returns false, drawing nothing, without ray-tracing
// hardware or point lights: then point lights cast no raster shadows.
bool PathTracer::renderLightMask(CommandList& cmd, Scene& scene, Assets& assets, const mat4& view, const mat4& proj, TextureHandle mask, vec2 size) {
  if (!hardware_ || gatherLights(scene, vec3(glm::inverse(view)[3])).pointCount == 0) return false;
  Target target;
  target.viewport = vec4(0.0f, 0.0f, size.x, size.y);
  target.textureSize = size;
  target.spriteCamera = glm::inverse(view);
  vec3 cameraPosition;
  prepareScene(cmd, scene, assets, target, cameraPosition);
  bindScene(assets.texture(scene.settings.palette));
  TraceData d = frameData(scene, view, proj, target, cameraPosition);
  u32 offset = r_.pushUniform(&d, sizeof(d));
  RenderPassDesc pass;
  pass.name = "point-light shadow mask";
  pass.color[0].texture = mask; // every pixel is written
  cmd.beginRenderPass(pass);
  cmd.setPipeline(lightMaskPipeline_);
  cmd.setBindGroup(0, group_, {&offset, 1});
  r_.crowd().bindTrace(cmd);
  cmd.draw(3);
  cmd.endRenderPass();
  return true;
}

// Where billboard sprites turn to. Probe captures skip sprites for primary
// rays (they are drawn directly), so there sprite cards only cast shadows:
// face them towards the sun. Then turning the camera does not change the
// scene, rebuild the BVH and reset every probe face's average.
void PathTracer::spriteCamera(Scene& scene, const Target& target, vec3& cameraRight, vec3& cameraPosition) {
  cameraRight = vec3(target.spriteCamera[0]);
  cameraPosition = vec3(target.spriteCamera[3]);
  if (target.skipSprites) {
    vec3 sun, sunColor;
    findSun(scene, sun, sunColor);
    cameraRight = fabsf(sun.y) < 0.999f ? glm::cross(vec3(0, 1, 0), sun) : vec3(1, 0, 0);
    cameraPosition = sun * 10000.0f;
  }
}

// The bind group of the scene buffers (BVH, triangles, lights, atlas, palette).
void PathTracer::bindScene(const Texture* palette) {
  if (!group_ || palette->handle.id != paletteId_) {
    Device& dev = r_.device();
    if (group_) dev.destroy(group_);
    BindGroupDesc g;
    g.layout = layout_;
    g.entries[0].buffer = r_.uniformBuffer();
    g.entries[0].size = sizeof(TraceData);
    g.entries[1].buffer = nodeBuffer_;
    g.entries[2].buffer = triBuffer_;
    g.entries[3].buffer = lightBuffer_;
    g.entries[4].texture = atlas_;
    g.entries[5].texture = palette->handle;
    g.entries[6].accel = topLevel_; // hardware rays only (null otherwise)
    group_ = dev.createBindGroup(g);
    paletteId_ = palette->handle.id;
  }
}

// Everything the trace shader needs this frame, except the history fields.
TraceData PathTracer::frameData(Scene& scene, const mat4& view, const mat4& proj, const Target& target, vec3 cameraPosition) {
  TraceData d{};
  d.invViewProj = glm::inverse(proj * view);
  d.view = view;
  SceneLights lights = gatherLights(scene, cameraPosition);
  d.sunDirection = lights.sunDirection;
  d.sunColor = lights.sunColor;
  for (u32 i = 0; i < lights.pointCount; i++) d.pointLights[i] = lights.points[i];
  d.pointLightCount = lights.pointCount;
  if (r_.crowd().active() || !movingBoxes_.empty()) {
    d.historyStill = kStillHistory;
    d.historyMoving = kMovingHistory;
    d.historyReflected = kReflectedHistory;
  }
  d.movingBoxCount = (u32)movingBoxes_.size();
  for (u32 k = 0; k < d.movingBoxCount; k++) {
    d.movingMin[k] = vec4(movingBoxes_[k].min, 0.0f);
    d.movingMax[k] = vec4(movingBoxes_[k].max, 0.0f);
  }
  // Clouds frozen at time 0: their slow drift would change this data every
  // frame and restart the accumulation; it is invisible in the bounce light.
  d.atmosphere = makeAtmosphere(scene, 0.0);
  d.samplesPerPixel = (u32)std::max(target.samples > 0 ? target.samples : scene.settings.ptSamples, 0);
  d.bounces = (u32)std::max(scene.settings.ptBounces, 0);
  d.toonBands = (u32)std::max(scene.settings.toonBands, 0);
  d.emissiveTriangleCount = lightCount_;
  d.texelsPerUnit = (f32)std::max(scene.settings.texelsPerUnit, 1);
  d.texelLightingOn = scene.settings.texelLighting;
  d.primaryRaysSkipSprites = target.skipSprites;
  // Ramp shading needs to know what "fully lit" is. Fixed, as in the raster
  // path: a white surface facing an intensity-3 white light (0.954), plus what a
  // typical daytime sky adds by bouncing (~0.25). A dim night then lands on the
  // dark end of each ramp instead of being stretched to full brightness.
  f32 fullyLit = 3.0f * glm::one_over_pi<f32>() + 0.25f;
  bool ramps = scene.settings.rampShading && !scene.settings.palette.empty();
  d.rampShadingOn = ramps;
  d.rampShadowSteps = (u32)glm::clamp(scene.settings.rampShadowSteps, 0, 15);
  d.fullyLitLuminance = fullyLit;
  return d;
}

// Decides how much of last frame's light this frame may reuse and fills the
// history fields of `d`. Returns false when the target has settled (nothing
// changed for settleFrames frames): then there is nothing to trace.
bool PathTracer::advanceHistory(TraceData& d, const mat4& view, const mat4& proj, const Target& target, TextureHandle palette, bool denoise,
                                u32& parity) {
  CrowdRenderer& crowd = r_.crowd();
  // Anything else that changes the image restarts the history. The camera is
  // left out: a moved camera reprojects last frame's light instead.
  TraceData keyData = d;
  keyData.invViewProj = mat4(0.0f);
  keyData.view = mat4(0.0f);
  keyData.movingBoxCount = 0; // what moves restarts only the pixels it touches (the shader)
  for (int k = 0; k < 4; k++) keyData.movingMin[k] = keyData.movingMax[k] = vec4(0.0f);
  u64 vh = hashBytes(14695981039346656037ull, &keyData, sizeof(keyData));
  u32 key[5] = {target.color.id, target.normalDepth.id, target.capture ? 1u : 0u, palette.id, denoise ? 1u : 0u};
  vh = hashBytes(vh, key, sizeof(key));
  vh = hashBytes(vh, &target.viewport, sizeof(vec4));
  u64 crowdVersion = crowd.active() ? crowd.version() : 0; // the people's poses are not hashed: they move every frame by design
  vh = hashBytes(vh, &crowdVersion, sizeof(crowdVersion));
  History& h = history_[target.slot];
  // The history lives in shared targets. If this slot was not traced the
  // previous frame, another mode drew there, or the targets were recreated
  // (possibly with the same handle ids): the history is not ours.
  bool continuous = vh == h.viewHash && r_.frameIndex() == h.lastFrame + 1;
  if (!continuous) h.frame = 0;
  h.viewHash = vh;
  h.lastFrame = r_.frameIndex();
  // Settled: nothing changed for settleFrames frames, so the image is as good as
  // it gets for this target; leave it in place (probe atlases are never cleared
  // in path-traced mode). A moved camera or moving people never settle.
  mat4 viewProj = proj * view;
  bool still = continuous && viewProj == h.prevViewProj;
  h.stillFrames = still ? h.stillFrames : 0;
  if (target.settleFrames > 0 && h.stillFrames >= target.settleFrames && !crowd.active()) return false;
  if (h.stillFrames < kMaxAccumulatedFrames) h.stillFrames++;
  d.frameIndex = h.frame;
  if (h.frame < kMaxAccumulatedFrames) h.frame++;
  d.prevViewProj = h.prevViewProj;
  d.prevView = h.prevView;
  d.viewportOrigin = vec2(target.viewport.x, target.viewport.y);
  d.viewportSize = vec2(target.viewport.z, target.viewport.w);
  d.reuseHistory = continuous;
  d.maxHistoryFrames = (f32)(kMaxAccumulatedFrames - 1);
  parity = h.parity;
  h.parity ^= 1u;
  h.prevViewProj = viewProj;
  h.prevView = view;
  return true;
}

// Records the GPU passes of one frame (see the header comment of render()).
void PathTracer::recordPasses(CommandList& cmd, const TraceData& d, const Target& target, Buffers& buf, u32 parity, bool denoise) {
  u32 offset = r_.pushUniform(&d, sizeof(d));
  const vec4& v = target.viewport;
  auto region = [&] {
    cmd.setViewport(v.x, v.y, v.z, v.w);
    cmd.setScissor((i32)v.x, (i32)v.y, (u32)v.z, (u32)v.w);
  };

  // 1. trace: light averaged with last frame's (reprojected), normal/depth, surface color, glow
  RenderPassDesc pass;
  pass.name = "pathtrace";
  pass.colorCount = 4;
  pass.color[0].texture = buf.light[parity];
  pass.color[1].texture = target.normalDepth;
  pass.color[2].texture = buf.albedo;
  pass.color[3].texture = buf.glow[parity];
  // Load, never clear: a clear would wipe the whole texture, and probe atlases
  // hold six faces with separate histories. Every traced pixel is overwritten.
  for (int k = 0; k < 4; k++) pass.color[k].load = LoadOp::Load;
  cmd.beginRenderPass(pass);
  region();
  cmd.setPipeline(pipelines_[target.capture ? 1 : 0]);
  cmd.setBindGroup(0, group_, {&offset, 1});
  r_.crowd().bindTrace(cmd);
  cmd.setBindGroup(2, buf.reproject[parity]);
  cmd.draw(3);
  cmd.endRenderPass();

  // Keep this frame's normal/depth for the next frame's disocclusion test.
  RenderPassDesc cp0;
  cp0.name = "pt keep normal/depth";
  cp0.color[0].texture = buf.prevNormalDepth;
  cp0.color[0].load = LoadOp::Load;
  cmd.beginRenderPass(cp0);
  region();
  cmd.setPipeline(copyPipelines_[target.capture ? 1 : 0]);
  cmd.setBindGroup(0, buf.copyNormalDepth);
  cmd.draw(3);
  cmd.endRenderPass();

  // 2. denoise the light: a-trous passes with growing tap spacing. The
  // brightness tolerance shrinks as samples accumulate, so the blur fades out
  // as the image converges and shadow edges come back sharp.
  if (denoise) {
    // Divided per pixel by sqrt(frames averaged) in the shader.
    f32 tolerance = 0.4f * d.fullyLitLuminance;
    for (int k = 0; k < kDenoisePasses; k++) {
      DenoiseData dd{vec2(v.x, v.y), vec2(v.z, v.w), (f32)(1 << k), tolerance};
      u32 dOffset = r_.pushUniform(&dd, sizeof(dd));
      RenderPassDesc dp;
      dp.name = "pt denoise";
      dp.color[0].texture = buf.scratch[k % 2];
      dp.color[0].load = LoadOp::Load;
      cmd.beginRenderPass(dp);
      region();
      cmd.setPipeline(denoisePipeline_);
      cmd.setBindGroup(0, buf.denoise[parity][k == 0 ? 0 : 1 + (k - 1) % 2], {&dOffset, 1});
      cmd.draw(3);
      cmd.endRenderPass();
    }
  }

  // 3. compose: surface color x light (or the palette ramp color), plus glow (emission + reflection)
  ComposeData cd{d.rampShadingOn, d.rampShadowSteps, d.fullyLitLuminance};
  u32 cOffset = r_.pushUniform(&cd, sizeof(cd));
  RenderPassDesc cp;
  cp.name = "pt compose";
  cp.color[0].texture = target.color;
  cp.color[0].load = LoadOp::Load;
  cmd.beginRenderPass(cp);
  region();
  cmd.setPipeline(composePipeline_);
  cmd.setBindGroup(0, buf.compose[parity], {&cOffset, 1});
  cmd.draw(3);
  cmd.endRenderPass();
}

} // namespace ace
