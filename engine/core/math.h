#pragma once
#include "core/base.h"
#include <cmath>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/matrix_decompose.hpp>

namespace ace {
using glm::mat3;
using glm::mat4;
using glm::quat;
using glm::vec2;
using glm::vec3;
using glm::vec4;

struct Aabb {
  vec3 min{1e30f}, max{-1e30f};
  void grow(vec3 p) {
    min = glm::min(min, p);
    max = glm::max(max, p);
  }
};

// Colors in scene files, textures and the editor are sRGB; shading happens in
// linear space. These are the exact sRGB curves, the same ones the GPU applies
// when it reads an sRGB texture, so a color looks the same whether it comes
// from a texture, a material or a vertex (shaders/color.hlsli has the GPU copy).
inline f32 srgbToLinear(f32 c) {
  c = glm::clamp(c, 0.0f, 1.0f);
  return c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f);
}
inline f32 linearToSrgb(f32 c) {
  c = glm::clamp(c, 0.0f, 1.0f);
  return c <= 0.0031308f ? c * 12.92f : 1.055f * powf(c, 1.0f / 2.4f) - 0.055f;
}
// Light colors may be brighter than 1 (intensity is separate, but a scene file
// can hold any number): values above 1 keep growing along the same curve.
inline vec3 toLinear(vec3 c) {
  auto one = [](f32 v) { return v <= 1.0f ? srgbToLinear(v) : powf((v + 0.055f) / 1.055f, 2.4f); };
  return vec3(one(c.r), one(c.g), one(c.b));
}
inline vec4 toLinear(vec4 c) { return vec4(toLinear(vec3(c)), c.a); }

// Conventions (identical on every backend): right-handed world, +Y up, cameras
// look down -Z, clip-space depth 0..1, +Y up in NDC, counter-clockwise front faces.
} // namespace ace
