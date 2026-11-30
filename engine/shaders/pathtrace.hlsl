// Path-traced scene pass. A fragment shader traces the rays: by walking a BVH
// in software (this file), which runs on every backend and device, or with the
// GPU's ray-tracing hardware (pathtrace_hw.hlsl compiles this file with
// ACE_HARDWARE_RAYS; see trace()). Pixel-art resolutions keep the ray count tiny. Output matches the raster pass: linear HDR color in
// target 0 (alpha = accumulation blend weight) and normal/depth in target 1.
//
// It follows the same pixel-art rules as mesh.hlsl: unfiltered textures (from
// one atlas), optional world-space texel mapping, cutout sprites, and lighting
// gathered at the texel centre with a per-texel random seed, so soft shadows
// and bounce light land on the texture's pixel grid instead of the screen's.
#include "common.hlsli"
#include "fullscreen.hlsli"
#include "crowd.hlsli"

[[vk::binding(0, 0)]] ConstantBuffer<TraceData> data : register(b0, space0);
[[vk::binding(1, 0)]] StructuredBuffer<BvhNode> nodes : register(t1, space0);
[[vk::binding(2, 0)]] StructuredBuffer<Triangle> triangles : register(t2, space0);
[[vk::binding(3, 0)]] StructuredBuffer<EmissiveTriangle> lights : register(t3, space0);
[[vk::binding(4, 0)]] Texture2D atlasTexture : register(t4, space0);
[[vk::binding(5, 0)]] Texture2D paletteTexture : register(t5, space0); // ramp shading

// The crowd (render/crowd.h): a top level over people, then rest-pose part BVHs.
// A cbuffer holding the struct (not ConstantBuffer<CrowdData>), so `crowd` is a plain
// struct value that can be passed to the crowd.hlsli functions.
[[vk::binding(0, 1)]] cbuffer CrowdConstants : register(b0, space1) { CrowdData crowd; };
[[vk::binding(1, 1)]] StructuredBuffer<BvhNode> crowdNodes : register(t1, space1);
[[vk::binding(2, 1)]] StructuredBuffer<CrowdMember> crowdMembers : register(t2, space1);
[[vk::binding(3, 1)]] StructuredBuffer<float4> crowdTable : register(t3, space1);
[[vk::binding(4, 1)]] StructuredBuffer<CrowdTriangle> crowdTris : register(t4, space1);
static const uint kNoMember = 0xFFFFFFFFu;

// What a ray looks for: pass these to trace(), combined with |.
static const uint kRayClosestHit = 0;   // the nearest surface (camera rays, bounces, reflections)
static const uint kRayAnyHit = 1;       // stop at the first surface found (shadow rays)
static const uint kRaySkipSprites = 2;  // pass through sprite cards (probe captures draw them separately)
// Rays that only carry bounced light (bounces, and shadow rays from bounce
// vertices) see each crowd body part as one box (its rest-pose bounds, moved
// by the current pose) instead of its triangles: a proxy, like the simplified
// scenes games trace for indirect light. Camera rays, reflections and the
// first hit's shadow rays stay exact: their result is seen directly.
static const uint kRayCrowdProxies = 4;
// Report (Hit.crossedMoving) when the ray passes something that moves in front
// of what it hit (a crowd person's box, or a box around a moving mesh or a
// changing sprite): that pixel may change next frame, so it keeps a short history.
static const uint kRayTrackMoving = 8;
// Pass through the seated crowd (the raster light mask's shadow rays: 18,000
// people packed in the stands are most of their cost, and fans shadowing fans
// is left to the path tracer). Hardware rays: instance mask bit 2.
static const uint kRaySkipSeated = 16;
static const uint kInstanceSeated = 2u; // instance mask of the seated crowd; everything else is 1
static const uint kProxyTri = 0xFFFFFFFEu; // Hit.tri of a proxy hit

// Light and surface are kept apart so the light can be denoised without
// blurring textures (pt_denoise.hlsl), and palette ramps are chosen from the
// denoised light (pt_compose.hlsl).
struct FsOut {
  float4 color : SV_Target0;       // rgb: light arriving at the surface (averaged over frames), a: frames averaged
  float4 normalDepth : SV_Target1;
  float4 albedo : SV_Target2;      // rgb: surface color, a: 1 = may use palette ramps (0 for sprites)
  // Glow: light the surface gives off itself, plus on mirror surfaces (ice)
  // the reflection, averaged over frames like the light. Compose adds it after
  // the surface color, so a reflection is neither tinted by that color nor
  // denoised as diffuse light.
  float4 emission : SV_Target3;
};

FullscreenVertex vsMain(uint id : SV_VertexID) { return fullscreenTriangle(id); }

uint pcg(inout uint state) {
  state = state * 747796405u + 2891336453u;
  uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
  return (word >> 22u) ^ word;
}
float rand(inout uint state) { return float(pcg(state) >> 8) * (1.0 / 16777216.0); }

float3 faceNormal(Triangle t) { return normalize(cross(t.e1, t.e2)); }

// Integer texel coordinate of a point on the triangle (same mapping as mesh.hlsl).
float2 texelAt(Triangle t, float3 pos, float u, float v) {
  if ((t.flags & kTriWorldTexels) != 0) {
    float3 a = abs(faceNormal(t));
    float2 plane = a.y >= a.x && a.y >= a.z ? pos.xz : (a.x >= a.z ? float2(-pos.z, -pos.y) : float2(pos.x, -pos.y));
    return floor(plane * data.texelsPerUnit);
  }
  float2 uv = t.uv0 * (1.0 - u - v) + t.uv1 * u + t.uv2 * v;
  return floor(uv * t.atlasSize);
}

// Linear surface color at barycentrics (u, v): the material color times the
// interpolated vertex colors, as mesh.hlsl does (vertex colors are sRGB).
float3 surfaceColor(Triangle t, float u, float v) {
  float3 c[3];
  float packed[3] = {t.packedColor0, t.packedColor1, t.packedColor2};
  for (int k = 0; k < 3; k++) {
    uint bits = uint(packed[k]);
    c[k] = srgbToLinear(float3(bits & 255u, (bits >> 8) & 255u, (bits >> 16) & 255u) / 255.0);
  }
  return t.color.rgb * (c[0] * (1.0 - u - v) + c[1] * u + c[2] * v);
}

// Unfiltered, repeating lookup of the triangle's texture inside the atlas.
float4 texelColor(Triangle t, float2 texel) {
  if ((t.flags & kTriTextured) == 0) return float4(1, 1, 1, 1);
  float2 wrapped = texel - floor(texel / t.atlasSize) * t.atlasSize;
  return atlasTexture.Load(int3(int2(t.atlasOrigin + wrapped), 0));
}

struct Hit {
  float t;
  uint tri;    // scene triangle, or crowd triangle when member != kNoMember
  float u, v;
  uint member; // crowd person hit, or kNoMember
  uint bone;
  bool crossedMoving; // kRayTrackMoving: something that moves lies in front of the hit
};

// boxEntry's answer when the ray misses the box (any real distance is smaller).
static const float kMissed = 1e30;

// Distance at which the ray enters the box (0 if it starts inside), or kMissed.
float boxEntry(float3 origin, float3 invDir, float3 bmin, float3 bmax, float tMax) {
  float3 t0 = (bmin - origin) * invDir;
  float3 t1 = (bmax - origin) * invDir;
  float3 lo = min(t0, t1), hi = max(t0, t1);
  float tNear = max(max(lo.x, lo.y), max(lo.z, 0.0));
  float tFar = min(min(hi.x, hi.y), min(hi.z, tMax));
  return tNear <= tFar ? tNear : kMissed;
}

// Whether the ray enters one of the boxes around what moved since the last
// frame (TraceData.moving*, filled by PathTracer::updateScene) before tMax.
bool passesMovingBox(float3 origin, float3 invDir, float tMax) {
  for (uint k = 0; k < data.movingBoxCount; k++)
    if (boxEntry(origin, invDir, data.movingMin[k].xyz, data.movingMax[k].xyz, tMax) < kMissed) return true;
  return false;
}

// Moller-Trumbore ray/triangle test. The triangle is corner v0 plus edges e1
// and e2. True when the ray's line crosses the triangle; then t is the distance
// along `dir` and (u, v) the barycentric weights of corners 1 and 2. The caller
// checks t against its range. `parallel`: |det| below this means the ray runs
// along the triangle's plane (no single crossing point).
bool rayTriangle(float3 origin, float3 dir, float3 v0, float3 e1, float3 e2, float parallel, out float t, out float u, out float v) {
  t = 0.0;
  v = 0.0;
  float3 p = cross(dir, e2);
  float det = dot(e1, p);
  u = 0.0;
  if (abs(det) < parallel) return false;
  float inv = 1.0 / det;
  float3 s = origin - v0;
  u = dot(s, p) * inv;
  if (u < 0.0 || u > 1.0) return false;
  float3 q = cross(s, e1);
  v = dot(dir, q) * inv;
  if (v < 0.0 || u + v > 1.0) return false;
  t = dot(e2, q) * inv;
  return true;
}

// One rest-pose part: the ray is already in that part's rest space. A rigid
// map keeps the ray straight and keeps its parameter t, so hits compare
// directly with the rest of the scene.
bool tracePart(uint root, float3 origin, float3 dir, uint rayFlags, inout Hit hit, uint member, uint bone) {
  float3 invDir = 1.0 / dir;
  uint stack[16];
  int sp = 0;
  bool found = false;
  stack[sp++] = root;
  while (sp > 0) {
    BvhNode node = crowdNodes[stack[--sp]];
    if (boxEntry(origin, invDir, node.boxMin, node.boxMax, hit.t) >= kMissed) continue;
    uint first = node.leftFirst, count = node.count;
    if (count == 0) {
      if (sp < 14) { stack[sp++] = first + 1; stack[sp++] = first; }
      continue;
    }
    for (uint i = first; i < first + count; i++) {
      CrowdTriangle tri = crowdTris[i];
      float t, u, v;
      if (!rayTriangle(origin, dir, tri.v0, tri.e1, tri.e2, 1e-12, t, u, v)) continue; // rest space: small parts, tiny det
      if (t <= 1e-4 || t >= hit.t) continue;
      hit.t = t;
      hit.tri = i;
      hit.u = u;
      hit.v = v;
      hit.member = member;
      hit.bone = bone;
      found = true;
      if ((rayFlags & kRayAnyHit) != 0) return true;
    }
  }
  return found;
}

// One person: into character space (yaw, scale), then per bone into rest space
// with the inverse of that bone's pose, evaluated now (crowd.hlsli).
// Table index of a bone's box in character space, valid for the pose shown
// now: a held frame has its own exact box; a crossfade uses the pair's box.
uint crowdBoneBox(CrowdAnim anim, uint bone) {
  if (anim.weight <= 0.0) return anim.frameA + bone * 4u + 2u;
  if (anim.weight >= 1.0) return anim.frameB + bone * 4u + 2u;
  uint clips = crowd.clipsPerModel;
  return crowd.pairBoxBase + (((anim.model * clips + anim.clipA) * clips + anim.clipB) * kCrowdBones + bone) * 2u;
}

bool traceMember(uint mi, float3 origin, float3 dir, uint rayFlags, inout Hit hit) {
  CrowdMember m = crowdMembers[mi];
  float invScale = 1.0 / m.scale;
  float3 oc = crowdDirToCharacter(m, origin - m.feet) * invScale;
  float3 dc = crowdDirToCharacter(m, dir) * invScale;
  float3 invDc = 1.0 / dc;
  CrowdAnim anim = crowdAnim(crowdTable, crowd, m);
  bool found = false;
  for (uint bone = 0; bone < kCrowdBones; bone++) {
    // Part header: x (bits) its rest-pose BVH root, y 1 = the model has this part.
    float4 part = crowdTable[crowd.partHeaderBase + anim.model * kCrowdBones + bone];
    if (part.y < 0.5) continue;
    // The bone's box for the pose shown now: missing it skips the pose
    // evaluation and the triangles.
    uint box = crowdBoneBox(anim, bone);
    float tBox = boxEntry(oc, invDc, crowdTable[box].xyz, crowdTable[box + 1u].xyz, hit.t);
    if (tBox >= kMissed) continue;
    if ((rayFlags & kRayCrowdProxies) != 0) {
      // Rays that only carry bounced light stop at the box itself (a proxy,
      // see kRayCrowdProxies): that light is averaged, so the shape barely
      // shows. A ray starting inside the box (leaving this part) passes through.
      if (tBox > 1e-4) {
        hit.t = tBox;
        hit.tri = kProxyTri;
        hit.u = hit.v = 0.0;
        hit.member = mi;
        hit.bone = bone;
        found = true;
        if ((rayFlags & kRayAnyHit) != 0) return true;
      }
      continue;
    }
    CrowdPose p = crowdBonePose(crowdTable, crowd, anim, bone);
    float4 inverse = float4(-p.q.xyz, p.q.w);
    float3 orr = quatRotate(inverse, oc - p.t), drr = quatRotate(inverse, dc);
    if (tracePart(asuint(part.x), orr, drr, rayFlags, hit, mi, bone)) {
      found = true;
      if ((rayFlags & kRayAnyHit) != 0) return true;
    }
  }
  return found;
}

#ifndef ACE_HARDWARE_RAYS
// Software ray tracing: a BVH walk in this shader, on any GPU.

// Both top levels: seated people (built once over pose-conservative boxes)
// and the moving actors (rebuilt every frame on the CPU).
bool traceCrowd(float3 origin, float3 dir, uint rayFlags, inout Hit hit) {
  if (crowd.present == 0) return false;
  float3 invDir = 1.0 / dir;
  bool found = false;
  for (int level = (rayFlags & kRaySkipSeated) != 0 ? 1 : 0; level < 2; level++) {
    if (level == 1 && crowd.dynamicRoot < 0) break;
    uint root = level == 0 ? 0u : uint(crowd.dynamicRoot);
    uint stack[32];
    float stackT[32];
    int sp = 0;
    BvhNode r = crowdNodes[root];
    float tr = boxEntry(origin, invDir, r.boxMin, r.boxMax, hit.t);
    if (tr >= kMissed) continue;
    stack[sp] = root;
    stackT[sp++] = tr;
    while (sp > 0) {
      sp--;
      if (stackT[sp] > hit.t) continue;
      BvhNode node = crowdNodes[stack[sp]];
      uint first = node.leftFirst, count = node.count;
      if (count == 0) {
        BvhNode a = crowdNodes[first], b = crowdNodes[first + 1];
        float ta = boxEntry(origin, invDir, a.boxMin, a.boxMax, hit.t);
        float tb = boxEntry(origin, invDir, b.boxMin, b.boxMax, hit.t);
        uint na = first, nb = first + 1;
        if (tb < ta) {
          float tt = ta; ta = tb; tb = tt;
          na = first + 1; nb = first;
        }
        if (tb < kMissed && sp < 31) { stack[sp] = nb; stackT[sp++] = tb; }
        if (ta < kMissed && sp < 31) { stack[sp] = na; stackT[sp++] = ta; }
        continue;
      }
      if ((rayFlags & kRayTrackMoving) != 0) hit.crossedMoving = true; // this person's box lies in front of the closest hit so far
      for (uint i = first; i < first + count; i++) {
        if (traceMember(i, origin, dir, rayFlags, hit)) {
          found = true;
          if ((rayFlags & kRayAnyHit) != 0) return true;
        }
      }
    }
  }
  return found;
}

// Traces one ray through the scene triangles and the crowd. `rayFlags`: the
// kRay* constants above. Returns whether anything was hit before tMax.
bool trace(float3 origin, float3 dir, float tMax, uint rayFlags, out Hit hit) {
  hit.t = tMax;
  hit.tri = 0;
  hit.u = 0;
  hit.v = 0;
  hit.member = kNoMember;
  hit.bone = 0;
  hit.crossedMoving = false;
  bool found = false;
  float3 invDir = 1.0 / dir;
  // Front to back: the nearer child first, so closest hits shrink hit.t early
  // and whole subtrees behind them are skipped. Stack entries carry the entry
  // distance, re-checked when popped.
  uint stack[48];
  float stackT[48];
  int sp = 0;
  BvhNode root = nodes[0];
  stack[0] = 0;
  stackT[0] = 0.0;
  if (boxEntry(origin, invDir, root.boxMin, root.boxMax, hit.t) < kMissed) {
    stack[sp] = 0;
    stackT[sp++] = 0.0;
  }
  while (sp > 0) {
    sp--;
    if (stackT[sp] > hit.t) continue;
    BvhNode node = nodes[stack[sp]];
    uint first = node.leftFirst;
    uint count = node.count;
    if (count == 0) {
      BvhNode a = nodes[first], b = nodes[first + 1];
      float ta = boxEntry(origin, invDir, a.boxMin, a.boxMax, hit.t);
      float tb = boxEntry(origin, invDir, b.boxMin, b.boxMax, hit.t);
      uint na = first, nb = first + 1;
      if (tb < ta) { // a = nearer
        float tt = ta; ta = tb; tb = tt;
        na = first + 1; nb = first;
      }
      if (tb < kMissed && sp < 47) { stack[sp] = nb; stackT[sp++] = tb; }
      if (ta < kMissed && sp < 47) { stack[sp] = na; stackT[sp++] = ta; }
      continue;
    }
    for (uint i = first; i < first + count; i++) {
      Triangle tri = triangles[i];
      float t, u, v;
      if (!rayTriangle(origin, dir, tri.v0, tri.e1, tri.e2, 1e-9, t, u, v)) continue;
      if (t <= 1e-4 || t >= hit.t) continue;
      if ((rayFlags & kRaySkipSprites) != 0 && (tri.flags & kTriSprite) != 0) continue;
      // Sprites: transparent texels let the ray through.
      if ((tri.flags & kTriSprite) != 0 && texelColor(tri, texelAt(tri, origin + dir * t, u, v)).a < 0.5) continue;
      hit.t = t;
      hit.tri = i;
      hit.u = u;
      hit.v = v;
      found = true;
      if ((rayFlags & kRayAnyHit) != 0) return true;
    }
  }
  if (traceCrowd(origin, dir, rayFlags, hit)) found = true;
  if ((rayFlags & kRayTrackMoving) != 0 && passesMovingBox(origin, invDir, hit.t)) hit.crossedMoving = true;
  return found;
}

#else
// Hardware ray tracing (compiled as pathtrace_hw): the GPU's ray-tracing units
// find what a ray hits, and the shading above and below is the same as the
// software walk's. The top level (PathTracer::buildAccelerationStructures)
// holds up to five instances, each with InstanceID() = the index of its first
// item, so an item is InstanceID() + PrimitiveIndex():
//  - the scene's still meshes, moving meshes and sprite cards, whose
//    transparent texels the shader rejects (indices into triangles[]);
//  - the seated people's and the moving actors' boxes, one per person
//    (indices into crowdMembers[]). The hardware only finds the boxes a ray
//    passes; inside one, traceMember runs the same per-bone test as the
//    software walk.
[[vk::binding(6, 0)]] RaytracingAccelerationStructure sceneAccel : register(t6, space0);
[[vk::binding(5, 1)]] StructuredBuffer<float> crowdBoxes : register(t5, space1); // per member: min xyz, max xyz

bool trace(float3 origin, float3 dir, float tMax, uint rayFlags, out Hit hit) {
  hit.t = tMax;
  hit.tri = 0;
  hit.u = 0;
  hit.v = 0;
  hit.member = kNoMember;
  hit.bone = 0;
  hit.crossedMoving = false;
  RayDesc ray;
  ray.Origin = origin;
  ray.Direction = dir;
  ray.TMin = 1e-4; // as the software walk: hits closer than this are the surface the ray left
  ray.TMax = tMax;
  RayQuery<RAY_FLAG_NONE> q;
  uint instanceMask = (rayFlags & kRaySkipSeated) != 0 ? 0xFFu & ~kInstanceSeated : 0xFFu;
  q.TraceRayInline(sceneAccel, (rayFlags & kRayAnyHit) != 0 ? RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH : RAY_FLAG_NONE, instanceMask, ray);
  Hit person = hit; // the nearest person found so far
  float3 invDir = 1.0 / dir;
  while (q.Proceed()) {
    float closest = q.CommittedStatus() == COMMITTED_NOTHING ? tMax : q.CommittedRayT();
    if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
      // A sprite card: transparent texels let the ray through.
      if ((rayFlags & kRaySkipSprites) != 0) continue;
      Triangle tri = triangles[q.CandidateInstanceID() + q.CandidatePrimitiveIndex()];
      float2 uv = q.CandidateTriangleBarycentrics();
      if (texelColor(tri, texelAt(tri, origin + dir * q.CandidateTriangleRayT(), uv.x, uv.y)).a >= 0.5) q.CommitNonOpaqueTriangleHit();
      continue;
    }
    // A crowd person's box.
    uint mi = q.CandidateInstanceID() + q.CandidatePrimitiveIndex();
    if ((rayFlags & kRayTrackMoving) != 0) {
      uint b = mi * 6u;
      float3 lo = float3(crowdBoxes[b], crowdBoxes[b + 1u], crowdBoxes[b + 2u]);
      float3 hi = float3(crowdBoxes[b + 3u], crowdBoxes[b + 4u], crowdBoxes[b + 5u]);
      if (boxEntry(origin, invDir, lo, hi, closest) < kMissed) hit.crossedMoving = true; // this person's box lies in front of the closest hit so far
    }
    Hit h = person;
    h.t = closest;
    if (traceMember(mi, origin, dir, rayFlags, h)) {
      person = h;
      q.CommitProceduralPrimitiveHit(h.t);
    }
  }
  bool found = true;
  if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
    hit.t = q.CommittedRayT();
    hit.tri = q.CommittedInstanceID() + q.CommittedPrimitiveIndex();
    float2 uv = q.CommittedTriangleBarycentrics();
    hit.u = uv.x;
    hit.v = uv.y;
  } else if (q.CommittedStatus() == COMMITTED_PROCEDURAL_PRIMITIVE_HIT) {
    bool crossed = hit.crossedMoving;
    hit = person;
    hit.crossedMoving = crossed;
  } else {
    found = false;
  }
  if ((rayFlags & kRayTrackMoving) != 0 && passesMovingBox(origin, invDir, hit.t)) hit.crossedMoving = true;
  return found;
}
#endif

float3 shadingNormal(Triangle tri, Hit hit, float3 dir) {
  float3 n = normalize(tri.n0 * (1.0 - hit.u - hit.v) + tri.n1 * hit.u + tri.n2 * hit.v);
  return dot(n, dir) > 0.0 ? -n : n;
}

float3 cosineSample(float3 n, inout uint rng) {
  float a = 6.2831853 * rand(rng);
  float z = rand(rng) * 2.0 - 1.0;
  float r = sqrt(max(0.0, 1.0 - z * z));
  return normalize(n + float3(r * cos(a), r * sin(a), z) * 0.999);
}

// Moves a point on the triangle to the centre of the texture texel it lies in.
float3 snapToTexel(Triangle t, float3 pos, float2 texel) {
  if ((t.flags & kTriWorldTexels) != 0) {
    float3 n = faceNormal(t);
    float3 a = abs(n);
    float2 c = (texel + 0.5) / data.texelsPerUnit;
    float3 v0 = t.v0;
    if (a.y >= a.x && a.y >= a.z) {
      pos.x = c.x;
      pos.z = c.y;
      pos.y = v0.y - (n.x * (pos.x - v0.x) + n.z * (pos.z - v0.z)) / n.y;
    } else if (a.x >= a.z) {
      pos.z = -c.x;
      pos.y = -c.y;
      pos.x = v0.x - (n.y * (pos.y - v0.y) + n.z * (pos.z - v0.z)) / n.x;
    } else {
      pos.x = c.x;
      pos.y = -c.y;
      pos.z = v0.z - (n.x * (pos.x - v0.x) + n.y * (pos.y - v0.y)) / n.z;
    }
    return pos;
  }
  // UV-mapped: find the barycentric coordinates of the texel centre.
  float2 target = (texel + 0.5) / t.atlasSize - t.uv0;
  float2 d1 = t.uv1 - t.uv0, d2 = t.uv2 - t.uv0;
  float det = d1.x * d2.y - d1.y * d2.x;
  if (abs(det) < 1e-12) return pos;
  float u = (target.x * d2.y - target.y * d2.x) / det;
  float v = (d1.x * target.y - d1.y * target.x) / det;
  return t.v0 + t.e1 * u + t.e2 * v;
}

// What a ray hit, ready to shade: scene triangles and crowd people alike.
struct Surface {
  float3 pos, n;     // hit point (moved to its texel centre when snapped), normal facing the ray
  float3 albedo;     // linear surface color (texture included)
  float3 emission;
  float reflectivity, roughness;
  bool sprite;       // a flat drawing lit as a whole (cutout sprite cards)
  bool seeded;       // texel-space lighting applies: (seed, seedLow) identify the texel
  uint seed, seedLow; // the random seed is seed ^ (seedLow + frame * 26699 + 1)
};

// Crowd person at a hit: rest-space triangle -> world through the bone pose.
// With `snap`, the point moves to the centre of its rest-space texel (texels
// projected along the triangle's dominant axis), so lighting pixels stick to
// the body however it bends.
// A proxy hit (see kRayCrowdProxies): the face of the bone's box, in the person's main color.
Surface crowdProxySurface(Hit h, float3 origin, float3 dir) {
  CrowdMember m = crowdMembers[h.member];
  uint box = crowdBoneBox(crowdAnim(crowdTable, crowd, m), h.bone);
  float3 lo = crowdTable[box].xyz, hi = crowdTable[box + 1u].xyz;
  Surface s;
  s.pos = origin + dir * h.t;
  float3 local = crowdDirToCharacter(m, s.pos - m.feet) / m.scale;
  float3 d = (local - (lo + hi) * 0.5) / max((hi - lo) * 0.5, 1e-4);
  float3 a = abs(d);
  float3 nLocal = a.x >= a.y && a.x >= a.z ? float3(sign(d.x), 0, 0) : (a.y >= a.z ? float3(0, sign(d.y), 0) : float3(0, 0, sign(d.z)));
  s.n = crowdDirToWorld(m, nLocal);
  if (dot(s.n, dir) > 0.0) s.n = -s.n;
  s.albedo = crowdColor(-1.0, m);
  s.emission = 0;
  s.reflectivity = 0;
  s.roughness = 0;
  s.sprite = false;
  s.seeded = false;
  s.seed = 0;
  s.seedLow = 0;
  return s;
}

Surface crowdSurface(Hit h, float3 dir, bool snap) {
  CrowdMember m = crowdMembers[h.member];
  CrowdTriangle tri = crowdTris[h.tri];
  CrowdPose p = crowdPose(crowdTable, crowd, m, h.bone);
  float u = h.u, v = h.v;
  float3 rest = tri.v0 + tri.e1 * u + tri.e2 * v;
  Surface s;
  s.seeded = false;
  s.seed = 0;
  s.seedLow = 0;
  if (snap && data.texelLightingOn != 0) {
    float3 fn = cross(tri.e1, tri.e2);
    float3 a = abs(fn);
    float tpu = data.texelsPerUnit * 1.0;
    int axis = a.y >= a.x && a.y >= a.z ? 1 : (a.x >= a.z ? 0 : 2);
    float3 c = rest;
    int2 texel;
    if (axis == 1) { texel = int2(floor(rest.xz * tpu)); c.xz = (float2(texel) + 0.5) / tpu; c.y = tri.v0.y - (fn.x * (c.x - tri.v0.x) + fn.z * (c.z - tri.v0.z)) / fn.y; }
    else if (axis == 0) { texel = int2(floor(rest.zy * tpu)); c.zy = (float2(texel) + 0.5) / tpu; c.x = tri.v0.x - (fn.y * (c.y - tri.v0.y) + fn.z * (c.z - tri.v0.z)) / fn.x; }
    else { texel = int2(floor(rest.xy * tpu)); c.xy = (float2(texel) + 0.5) / tpu; c.z = tri.v0.z - (fn.x * (c.x - tri.v0.x) + fn.y * (c.y - tri.v0.y)) / fn.z; }
    // Barycentrics of the texel centre, kept inside the triangle.
    float3 d = c - tri.v0;
    float d11 = dot(tri.e1, tri.e1), d12 = dot(tri.e1, tri.e2), d22 = dot(tri.e2, tri.e2);
    float b1 = dot(d, tri.e1), b2 = dot(d, tri.e2), den = d11 * d22 - d12 * d12;
    if (abs(den) > 1e-20) {
      u = saturate((d22 * b1 - d12 * b2) / den);
      v = saturate((d11 * b2 - d12 * b1) / den);
      if (u + v > 1.0) { float k = 1.0 / (u + v); u *= k; v *= k; }
      rest = tri.v0 + tri.e1 * u + tri.e2 * v;
    }
    s.seeded = true;
    s.seed = pcgHash(uint(texel.x) * 73856093u ^ uint(texel.y) * 19349663u ^ (h.member * 9u + h.bone) * 83492791u ^ uint(axis));
  }
  float3 nRest = normalize(tri.n0 * (1.0 - u - v) + tri.n1 * u + tri.n2 * v);
  s.pos = crowdToWorld(m, quatRotate(p.q, rest) + p.t);
  s.n = crowdDirToWorld(m, quatRotate(p.q, nRest));
  if (dot(s.n, dir) > 0.0) s.n = -s.n;
  s.albedo = crowdColor(tri.colorCode, m);
  s.emission = 0;
  s.reflectivity = 0;
  s.roughness = 0;
  s.sprite = false;
  return s;
}

Surface describe(Hit h, float3 origin, float3 dir, bool snap) {
  if (h.member != kNoMember) return h.tri == kProxyTri ? crowdProxySurface(h, origin, dir) : crowdSurface(h, dir, snap);
  Triangle tri = triangles[h.tri];
  Surface s;
  s.pos = origin + dir * h.t;
  s.n = shadingNormal(tri, h, dir);
  float2 texel = texelAt(tri, s.pos, h.u, h.v);
  float3 tex = texelColor(tri, texel).rgb;
  s.albedo = surfaceColor(tri, h.u, h.v) * tex;
  s.emission = tri.emissive * tex; // emissive textures (screens, ribbon boards) glow in their own colors
  s.reflectivity = tri.reflectivity;
  s.roughness = tri.roughness;
  s.sprite = (tri.flags & kTriSprite) != 0;
  s.seeded = false;
  s.seed = 0;
  s.seedLow = 0;
  if (snap && (tri.flags & kTriTextured) != 0 && data.texelLightingOn != 0) {
    s.pos = snapToTexel(tri, s.pos, texel);
    s.seeded = true;
    // Integers only: the snapped position's float bits differ between GPU
    // compilers (one coordinate comes from a division), and a one-bit change
    // gave the texel different noise. The texel is whole numbers; the 1-unit
    // cell tells surfaces apart, its borders shifted off round coordinates.
    int3 cell = int3(floor(s.pos + 0.2929));
    s.seed = (uint(int(texel.x)) * 73856093u) ^ (uint(int(texel.y)) * 19349663u);
    s.seedLow = pcgHash(uint(cell.x) * 73856093u ^ uint(cell.y) * 19349663u ^ uint(cell.z) * 83492791u);
  }
  return s;
}

// Emissive triangle for a uniform random number: binary search of the
// cumulative probabilities (proportional to area x brightness), so big bright
// panels get most samples and tiny screen pixels few.
uint pickLight(float r, uint count) {
  uint lo = 0, hi = count - 1;
  while (lo < hi) {
    uint mid = (lo + hi) / 2;
    if (lights[mid].cumulativeProbability < r) lo = mid + 1;
    else hi = mid;
  }
  return lo;
}

// Point light k as seen from a surface point: the light it would add there
// before shadowing and banding (distance falloff x facing; 0 out of range or
// behind the surface), and the shadow ray that decides whether it does.
// Shared by the path tracer and the raster light mask (pt_lightmask_hw.hlsl).
float lampAmount(float3 pos, float3 n, bool sprite, uint k, out float3 rayOrigin, out float3 rayDir, out float rayLength) {
  float3 toLamp = data.pointLights[k].position - pos;
  float dist = length(toLamp);
  float fade = saturate(1.0 - dist / data.pointLights[k].range);
  toLamp /= max(dist, 1e-4);
  float facing = sprite ? 0.8 : dot(n, toLamp);
  // Sprite cards are lit as a whole: their ray starts in front of the card.
  rayOrigin = pos + (sprite ? toLamp * 0.75 : n * 1e-3);
  rayDir = toLamp;
  rayLength = max(dist - (sprite ? 0.76 : 2e-3), 1e-3);
  return fade > 0.0 && facing > 0.0 ? facing * fade * fade : 0.0;
}

// Light arriving at a surface point straight from the sun, the point lights
// and one emissive triangle (next-event estimation), all shadowed. `bandIt`
// marks the camera's first hit: toon bands as in the raster path, shadows
// with people's exact shapes (they are seen directly), and shadow rays that
// report passing a person's box (`movingInShadow`), since a moving person's
// shadow there changes from frame to frame; and every point light tested. At
// later vertices the light is only bounced on, so people cast the shadows of
// their boxes (proxies) and one point light is sampled.
float3 directLight(float3 pos, float3 n, bool sprite, bool bandIt, inout uint rng, inout bool movingInShadow) {
  float3 radiance = 0;
  uint shadowFlags = kRayAnyHit | (bandIt ? kRayTrackMoving : kRayCrowdProxies);
  float bands = float(data.toonBands);
  float3 offset = (sprite ? data.sunDirection * 0.75 : n * 1e-3);
  float ndl = sprite ? 0.8 : dot(n, data.sunDirection);
  if (ndl > 0.0) {
    Hit sh;
    bool blocked = trace(pos + offset, data.sunDirection, 1e30, shadowFlags, sh);
    movingInShadow = movingInShadow || sh.crossedMoving;
    if (!blocked) {
      float direct = ndl;
      if (bandIt && !sprite) direct = banded(ndl, bands, 0.0);
      radiance += data.sunColor * direct * kInvPi;
    }
  }
  // Point lights. At the camera's first hit every one is shadow-tested: that
  // light is seen directly, and picking one light per frame there left
  // texel-sized grey blotches on the arena ice (8 floods; a weak light is
  // picked rarely, so each pick swings the texel's average). At later vertices,
  // with more than 4 lights, one is picked in proportion to how much it could
  // add here and divided by that probability: bounced light is averaged anyway,
  // and shadow rays are the cost, not the lights.
  int lampCount = int(data.pointLightCount);
  int firstLamp = 0, lastLamp = lampCount;
  float lampWeight = 1.0;
  if (lampCount > 4 && !bandIt) {
    float weights[8];
    float sum = 0.0;
    for (int k = 0; k < lampCount; k++) {
      float d = length(data.pointLights[k].position - pos);
      float f = saturate(1.0 - d / data.pointLights[k].range);
      weights[k] = f * f * luminance(data.pointLights[k].color) + 1e-6;
      sum += weights[k];
    }
    float r = rand(rng) * sum;
    int pick = lampCount - 1;
    for (int k = 0; k < lampCount; k++) {
      if (r < weights[k]) { pick = k; break; }
      r -= weights[k];
    }
    firstLamp = pick;
    lastLamp = pick + 1;
    lampWeight = sum / weights[pick];
  }
  for (int k = firstLamp; k < lastLamp; k++) {
    float3 rayOrigin, rayDir;
    float rayLength;
    float amount = lampAmount(pos, n, sprite, uint(k), rayOrigin, rayDir, rayLength);
    if (amount <= 0.0) continue;
    Hit lh;
    bool blocked = trace(rayOrigin, rayDir, rayLength, shadowFlags, lh);
    movingInShadow = movingInShadow || lh.crossedMoving;
    if (blocked) continue;
    if (bandIt && !sprite) amount = banded(amount, bands, 0.0);
    radiance += data.pointLights[k].color * amount * kInvPi * lampWeight;
  }
  uint lightCount = data.emissiveTriangleCount;
  if (lightCount > 0) {
    EmissiveTriangle light = lights[pickLight(rand(rng), lightCount)];
    Triangle lt = triangles[light.triangleIndex];
    float su = sqrt(rand(rng));
    float bv = rand(rng) * su;
    float3 lp = lt.v0 + lt.e1 * (1.0 - su) + lt.e2 * bv; // uniform point on the triangle
    float3 toLight = lp - pos;
    float dist2 = max(dot(toLight, toLight), 1e-4);
    float dist = sqrt(dist2);
    toLight /= dist;
    float cosSurface = sprite ? 0.8 : dot(n, toLight);
    float cosLight = abs(dot(faceNormal(lt), toLight));
    if (cosSurface > 0.0 && cosLight > 0.0) {
      Hit lh;
      bool blocked = trace(pos + (sprite ? toLight * 0.75 : n * 1e-3), toLight, dist - (sprite ? 0.76 : 2e-3), shadowFlags, lh);
      movingInShadow = movingInShadow || lh.crossedMoving;
      if (!blocked) {
        float3 glow = lt.emissive * texelColor(lt, texelAt(lt, lp, 1.0 - su, bv)).rgb;
        radiance += glow * (cosSurface * cosLight / dist2 * light.area / light.probability * kInvPi);
      }
    }
  }
  return radiance;
}

// Light leaving `surf` along the path that reached it: direct light at each
// vertex plus a cosine-weighted continuation, `bounces` vertices long. Its
// albedo is applied (pass white to get the light arriving). `primary`: the
// first vertex is the camera's hit (banded, and tracks moving people's shadows).
float3 pathRadiance(Surface surf, int bounces, bool primary, inout uint rng, inout bool movingInShadow) {
  float3 throughput = 1, radiance = 0;
  for (int b = 0; b < bounces; b++) {
    // Emission seen directly is added by the caller; light reaching other
    // surfaces comes from sampling the emissive triangles. Counting it on
    // bounce hits as well would double it (and brings back sparkles).
    throughput *= surf.albedo;
    radiance += throughput * directLight(surf.pos, surf.n, surf.sprite, primary && b == 0, rng, movingInShadow);
    float3 offset = (surf.sprite ? data.sunDirection * 0.75 : surf.n * 1e-3);
    float3 next = cosineSample(surf.sprite ? data.sunDirection : surf.n, rng);
    Hit h;
    bool bounced = trace(surf.pos + offset, next, 1e30, kRayClosestHit | kRayCrowdProxies, h);
    if (!bounced) {
      radiance += throughput * skyRadiance(data.atmosphere, next, false);
      break;
    }
    surf = describe(h, surf.pos + offset, next, false);
  }
  return min(radiance, 16.0); // firefly clamp: slightly biased, removes single-pixel sparkles
}

// Everything above is the tracer itself; pt_lightmask_hw.hlsl reuses it
// (ACE_TRACE_LIBRARY) with its own fsMain.
#ifndef ACE_TRACE_LIBRARY
// Last frame's output of this target (temporal reprojection).
[[vk::binding(0, 2)]] Texture2D prevLight : register(t0, space2);        // rgb: averaged light, a: frames averaged
[[vk::binding(1, 2)]] Texture2D prevNormalDepth : register(t1, space2);
[[vk::binding(2, 2)]] Texture2D prevGlow : register(t2, space2);        // rgb: emission + averaged reflection

FsOut fsMain(FullscreenVertex i) {
  float2 ndc = float2(i.uv.x * 2.0 - 1.0, 1.0 - i.uv.y * 2.0);
  float4 nearP = mul(data.invViewProj, float4(ndc, 0.0, 1.0));
  float4 farP = mul(data.invViewProj, float4(ndc, 1.0, 1.0));
  float3 origin = nearP.xyz / nearP.w;
  float3 dir = normalize(farP.xyz / farP.w - origin);

  FsOut o;
  uint frame = data.frameIndex;
  o.color = float4(0, 0, 0, 0);
  o.normalDepth = float4(0, 1, 0, 10000.0);
  o.albedo = float4(0, 0, 0, 0);
  o.emission = float4(0, 0, 0, 0);

  Hit primary;
  uint primaryFlags = kRayClosestHit | kRayTrackMoving | (data.primaryRaysSkipSprites != 0 ? kRaySkipSprites : 0u);
  bool hitSomething = trace(origin, dir, 1e30, primaryFlags, primary);
  if (!hitSomething) return o; // sky: filled in by the present pass
  bool movingInFront = primary.crossedMoving;   // something that moves may cover this pixel next frame
  bool movingInReflection = false;              // set below if something that moves shows in the reflection
  bool movingInShadow = false;                  // set below if something that moves may shadow this point
  Surface ps = describe(primary, origin, dir, true);
  // Depth of the real hit, not of the texel centre: world-pixel splats are placed from it.
  o.normalDepth = float4(ps.n, -mul(data.view, float4(origin + dir * primary.t, 1.0)).z);
  // The first surface is traced as white: its color is applied after denoising.
  o.albedo = float4(ps.albedo, ps.sprite ? 0.0 : 1.0);
  o.emission = float4(ps.emission, 0.0);
  uint rng = uint(i.position.x) * 1973u + uint(i.position.y) * 9277u + frame * 26699u + 1u;
  // Texel-space lighting: every screen pixel showing this texel gathers light
  // from the same point with the same random numbers, so they agree exactly.
  if (ps.seeded) rng = ps.seed ^ (ps.seedLow + frame * 26699u + 1u);

  int spp = max(1, int(data.samplesPerPixel));
  int bounces = max(1, int(data.bounces));
  float3 total = 0;
  for (int s = 0; s < spp; s++) {
    // Every sample restarts at the primary hit: no anti-aliasing on purpose, the
    // pixel grid must stay hard.
    Surface surf = ps;
    surf.albedo = float3(1, 1, 1); // the light arriving: compose applies the surface color after denoising
    total += pathRadiance(surf, bounces, true, rng, movingInShadow);
  }
  float3 diffuse = total / float(spp);
  o.color.rgb = diffuse;
  float3 reflection = 0; // mirror reflection, already weighted by Fresnel

  // Reflection (ice): one ray per frame around the mirror direction, blurred
  // by `roughness` as frames accumulate. The direction comes from the camera
  // to the texel centre, so reflections are made of whole texels too.
  if (ps.reflectivity > 0.0 && !ps.sprite) {
    float3 view = normalize(ps.pos - origin);
    float cosi = saturate(-dot(view, ps.n));
    float fresnel = ps.reflectivity + (1.0 - ps.reflectivity) * pow(1.0 - cosi, 5.0);
    float3 r = reflect(view, ps.n);
    float3 jitter = float3(rand(rng), rand(rng), rand(rng)) * 2.0 - 1.0;
    float3 rr = normalize(r + jitter * ps.roughness);
    if (dot(rr, ps.n) <= 0.0) rr = r;
    Hit rh;
    float3 reflected;
    bool reflectedHit = trace(ps.pos + ps.n * 1e-3, rr, 1e30, kRayClosestHit | kRayTrackMoving, rh); // what moves moves in the mirror too
    movingInReflection = rh.crossedMoving && !movingInFront;
    if (reflectedHit) {
      // The reflected surface is lit by the full path (direct and bounce light),
      // so it looks as bright in the ice as it does seen directly.
      Surface rs = describe(rh, ps.pos + ps.n * 1e-3, rr, false);
      bool notTracked = false;
      reflected = rs.emission + pathRadiance(rs, bounces, false, rng, notTracked);
    } else {
      reflected = skyRadiance(data.atmosphere, rr, false);
    }
    // The diffuse part loses what the mirror takes. The reflection goes to the
    // glow output, so it is neither tinted by the surface color nor blurred
    // with the diffuse light.
    o.color.rgb = diffuse * (1.0 - fresnel);
    reflection = min(reflected, 16.0) * fresnel;
  }

  // Temporal accumulation with reprojection: find where this surface point
  // was on screen last frame; if the same surface was there (same depth and
  // facing: the disocclusion test), continue its average, else start over.
  float3 hitPoint = origin + dir * primary.t; // the real hit, not the texel centre
  float n = 0.0;
  float3 history = 0, glowHistory = 0;
  if (data.reuseHistory != 0) {
    float4 c = mul(data.prevViewProj, float4(hitPoint, 1.0));
    if (c.w > 1e-6) {
      float2 ndcPrev = c.xy / c.w;
      float2 px = data.viewportOrigin + float2(ndcPrev.x * 0.5 + 0.5, 0.5 - ndcPrev.y * 0.5) * data.viewportSize;
      if (all(px >= data.viewportOrigin) && all(px < data.viewportOrigin + data.viewportSize)) {
        int3 q = int3(int2(px), 0);
        float4 was = prevNormalDepth.Load(q);
        float expected = -mul(data.prevView, float4(hitPoint, 1.0)).z;
        if (abs(was.w - expected) <= 0.02 * expected + 0.02 && dot(was.xyz, ps.n) > 0.8) {
          float4 prev = prevLight.Load(q);
          n = prev.a;
          history = prev.rgb;
          glowHistory = prevGlow.Load(q).rgb;
        }
      }
    }
  }
  // How many frames to keep: while anything moves, still pixels too (bounce
  // light from what moves changes); less where something that moves may cover
  // this pixel, shows in its reflection or may shadow it (short, so it and its
  // shadow do not smear). The rest of the image still converges.
  if (data.historyStill > 0.0) n = min(n, data.historyStill);
  if (movingInReflection || movingInShadow) n = min(n, data.historyReflected);
  if (movingInFront) n = min(n, data.historyMoving);
  n = min(n, data.maxHistoryFrames);
  o.color.rgb = lerp(history, o.color.rgb, 1.0 / (n + 1.0));
  o.color.a = n + 1.0;
  // Only mirror surfaces average their glow: elsewhere emission is exact each
  // frame, so animated screens and boards never smear.
  if (ps.reflectivity > 0.0 && !ps.sprite) o.emission.rgb = lerp(glowHistory, ps.emission + reflection, 1.0 / (n + 1.0));
  return o;
}
#endif // ACE_TRACE_LIBRARY
