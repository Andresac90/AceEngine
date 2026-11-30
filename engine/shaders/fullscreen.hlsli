// The vertex shader of every fullscreen pass (present, path tracer, denoise,
// compose, copy, probe post): one triangle that covers the whole target, made
// from the vertex index alone. Draw 3 vertices with no vertex buffer.
//
//   vertex 0 -> uv (0, 0) -> clip (-1,  1)   top left
//   vertex 1 -> uv (2, 0) -> clip ( 3,  1)   far past the right edge
//   vertex 2 -> uv (0, 2) -> clip (-1, -3)   far below the bottom edge
//
// The rasterizer clips the overshoot, and uv runs 0..1 across the visible
// part (y down). One triangle instead of two: no diagonal seam where two
// triangles would each shade the pixels along it.
#ifndef ACE_FULLSCREEN_HLSLI
#define ACE_FULLSCREEN_HLSLI

struct FullscreenVertex {
  float4 position : SV_Position;
  float2 uv : TEXCOORD0;
};

FullscreenVertex fullscreenTriangle(uint id) {
  FullscreenVertex o;
  o.uv = float2((id << 1) & 2, id & 2);
  o.position = float4(o.uv.x * 2.0 - 1.0, 1.0 - o.uv.y * 2.0, 0.0, 1.0);
  return o;
}

#endif
