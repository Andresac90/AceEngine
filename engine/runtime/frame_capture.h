// Offscreen frames for screenshots, frame dumps and automated tests: the
// player and the editor render into this texture instead of the window
// (a hidden window has no drawables on macOS), then save it as a PNG.
#pragma once
#include "rhi/rhi.h"

namespace ace {

class FrameCapture {
public:
  // The render target, created on first use at the backbuffer's size and the given format.
  rhi::TextureHandle target(rhi::Device& device, rhi::Format format);
  u32 width() const { return width_; }
  u32 height() const { return height_; }
  // Waits for the GPU, reads the target back and writes it as an RGBA PNG.
  bool save(rhi::Device& device, const std::string& path);
  void destroy(rhi::Device& device);

private:
  rhi::TextureHandle texture_;
  rhi::Format format_ = rhi::Format::RGBA8_SRGB;
  u32 width_ = 0, height_ = 0;
};

} // namespace ace
