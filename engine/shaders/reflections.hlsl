// Screen-space reflections for the raster path, between the scene pass and
// the present pass.
//
// Mirror surfaces (ice) carry 1 + reflectivity in the scene color's alpha
// (written by mesh.hlsl). For each such pixel the mirrored view ray is marched
// through the depth buffer; where it passes just behind a surface, that
// surface's color is what the mirror shows. It is blended in with Schlick
// Fresnel, like the path tracer's reflections, and fades out near the screen
// edges. A ray that leaves the screen finds nothing and the surface keeps its
// own color: the limit of screen-space reflections, which the path tracer
// does not have. Every other pixel passes through unchanged.
#include "common.hlsli"
#include "fullscreen.hlsli"

[[vk::binding(0, 0)]] ConstantBuffer<ReflectionData> data : register(b0, space0);
[[vk::binding(1, 0)]] Texture2D colorTexture : register(t1, space0);       // rgb: linear HDR, a: 1 + reflectivity
[[vk::binding(2, 0)]] Texture2D normalDepthTexture : register(t2, space0); // xyz: world normal, w: view depth

FullscreenVertex vsMain(uint id : SV_VertexID) { return fullscreenTriangle(id); }

// View-space point on the ray through `uv` (0..1, y down) at view depth `depth`.
// Works for perspective and orthographic cameras alike.
float3 viewPosition(float2 uv, float depth) {
  float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
  float4 a = mul(data.invProj, float4(ndc, 0.0, 1.0));
  float4 b = mul(data.invProj, float4(ndc, 1.0, 1.0));
  float3 nearPoint = a.xyz / a.w, farPoint = b.xyz / b.w;
  float t = (depth + nearPoint.z) / (nearPoint.z - farPoint.z); // view depth is -z
  return lerp(nearPoint, farPoint, t);
}

// Where a view-space point lands on screen (uv 0..1, y down).
float2 screenUv(float3 p) {
  float4 clip = mul(data.proj, float4(p, 1.0));
  float2 ndc = clip.xy / clip.w;
  return float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
}

// How far the ray point lies behind the scene surface drawn at its pixel
// (negative: in front of it, or nothing there but sky).
float depthBehind(float3 p, float2 size) {
  float scene = normalDepthTexture.Load(int3(int2(screenUv(p) * size), 0)).w;
  return scene > kSkyDepth ? -1.0 : -p.z - scene;
}

float4 fsMain(FullscreenVertex i) : SV_Target0 {
  int2 pixel = int2(i.position.xy);
  float4 color = colorTexture.Load(int3(pixel, 0));
  float reflectivity = color.a - 1.0;
  if (reflectivity <= 0.0) return color;

  uint w, h;
  colorTexture.GetDimensions(w, h);
  float2 size = float2(w, h);
  float2 uv = (float2(pixel) + 0.5) / size;
  float4 nd = normalDepthTexture.Load(int3(pixel, 0));
  float3 p = viewPosition(uv, nd.w);
  float3 view = normalize(p - viewPosition(uv, nd.w - 1.0)); // camera towards the surface
  float3 n = normalize(mul(data.view, float4(nd.xyz, 0.0)).xyz);
  float3 r = reflect(view, n);
  float fresnel = reflectivity + (1.0 - reflectivity) * pow(1.0 - saturate(-dot(view, n)), 5.0);

  // March the reflected ray. The first step that passes behind a surface ends
  // the march: close behind it is a hit, refined by halving the last step;
  // far behind it the ray went behind an object instead, and finds nothing.
  float stepLength = data.maxDistance / float(data.steps);
  float3 start = p + n * 0.02; // off the surface, so it does not find itself
  float3 before = start;
  bool found = false;
  float2 hitUv = 0;
  for (uint k = 1; k <= data.steps; k++) {
    float3 q = start + r * (stepLength * float(k));
    float2 quv = screenUv(q);
    if (q.z >= 0.0 || any(quv < 0.0) || any(quv >= 1.0)) break; // behind the camera or off screen
    float behind = depthBehind(q, size);
    if (behind > 0.0) {
      if (behind < stepLength * 2.0 + 0.02 * -q.z) {
        float3 after = q;
        for (int s = 0; s < 5; s++) {
          float3 mid = (before + after) * 0.5;
          if (depthBehind(mid, size) > 0.0) after = mid;
          else before = mid;
        }
        hitUv = screenUv(after);
        found = true;
      }
      break;
    }
    before = q;
  }
  if (!found) return color;

  float2 edge = min(hitUv, 1.0 - hitUv);
  float fade = saturate(min(edge.x, edge.y) * 10.0); // no hard cut where the screen ends
  float3 reflected = colorTexture.Load(int3(int2(hitUv * size), 0)).rgb;
  return float4(lerp(color.rgb, reflected, fresnel * fade), color.a);
}
