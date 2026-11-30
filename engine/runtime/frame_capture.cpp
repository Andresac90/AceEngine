#include "runtime/frame_capture.h"
#include "runtime/project.h"
#include <utility>

namespace ace {

rhi::TextureHandle FrameCapture::target(rhi::Device& device, rhi::Format format) {
  if (!texture_) {
    width_ = device.backbufferWidth();
    height_ = device.backbufferHeight();
    format_ = format;
    texture_ = device.createTexture({width_, height_, format, rhi::TextureUsage_RenderTarget | rhi::TextureUsage_Sampled, "offscreen frame"});
  }
  return texture_;
}

bool FrameCapture::save(rhi::Device& device, const std::string& path) {
  if (!texture_) return false;
  device.waitIdle();
  std::vector<u8> pixels;
  if (!device.readTexture(texture_, pixels)) return false;
  if (format_ == rhi::Format::BGRA8 || format_ == rhi::Format::BGRA8_SRGB)
    for (size_t i = 0; i + 3 < pixels.size(); i += 4) std::swap(pixels[i], pixels[i + 2]); // BGRA -> RGBA
  return savePng(path, width_, height_, pixels.data());
}

void FrameCapture::destroy(rhi::Device& device) {
  if (texture_) device.destroy(texture_);
  texture_ = {};
}

} // namespace ace
