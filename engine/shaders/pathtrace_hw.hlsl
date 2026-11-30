// The path tracer with hardware ray tracing (inline ray queries: DXR 1.1,
// VK_KHR_ray_query). Everything but trace() is pathtrace.hlsl; the renderer
// uses this variant when the device has ray queries (PathTracer::hardware_).
#define ACE_HARDWARE_RAYS 1
#include "pathtrace.hlsl"
