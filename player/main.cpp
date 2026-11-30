// Game player: loads a project and runs its start scene. This is the executable
// that ships with an exported game; the editor is not involved.
//
//   ace_player [project_dir] [--backend metal|vulkan|d3d12] [--scene file]
//              [--screenshot out.png] [--frames N] [--validation]
//              [--hold <key>]...   keep a key pressed (scripted play tests)
//              [--fixed-dt <seconds>]   every frame advances exactly this much
//              [--frames-to <prefix>]   save every frame as <prefix>0000.png, ... (offscreen)
//              [--software-rays]   path trace without ray-tracing hardware
//              [--timing <first>]   print median / 90th percentile frame time of the frames
//                                   from <first> on (one frame in flight: max of CPU and GPU)
//
// Without a project_dir it runs the "project" folder next to the executable.
#include "platform/app.h"
#include "render/renderer.h"
#include "runtime/frame_capture.h"
#include "runtime/project.h"
#include "script/script.h"
#include <SDL3/SDL_main.h>
#include <algorithm>

using namespace ace;

namespace {

struct Options {
  std::string projectDir, scene, screenshot, framesPrefix;
  AppDesc app;
  f32 fixedDt = 0.0f;
  int frames = 0;      // stop after this many frames (0 = run until closed)
  int timingFrom = -1; // first frame to time (-1 = no timing)
  std::vector<SDL_Scancode> held;
  bool offscreen() const { return !screenshot.empty(); }
};

// Returns false (after logging why) on a bad command line.
bool parseOptions(int argc, char** argv, Options& o) {
  for (int i = 1; i < argc; i++) {
    std::string a = argv[i];
    auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
    if (a == "--backend") {
      std::string name = next();
      if (!parseBackend(name, o.app.backend)) {
        ACE_ERROR("backend '%s' is unknown or not available in this build", name.c_str());
        return false;
      }
    } else if (a == "--scene") o.scene = next();
    else if (a == "--screenshot") o.screenshot = next();
    else if (a == "--frames") o.frames = atoi(next().c_str());
    else if (a == "--validation") o.app.validation = true;
    else if (a == "--software-rays") o.app.softwareRays = true;
    else if (a == "--fixed-dt") o.fixedDt = (f32)atof(next().c_str());
    else if (a == "--frames-to") o.framesPrefix = next();
    else if (a == "--timing") o.timingFrom = atoi(next().c_str());
    else if (a == "--hold") {
      std::string name = next();
      SDL_Scancode code = SDL_GetScancodeFromName(name.c_str());
      if (code == SDL_SCANCODE_UNKNOWN) {
        ACE_ERROR("unknown key '%s' (use SDL key names such as W, Space, Left)", name.c_str());
        return false;
      }
      o.held.push_back(code);
    } else if (a[0] != '-') o.projectDir = a;
    else {
      ACE_ERROR("unknown option %s", a.c_str());
      return false;
    }
  }
  if (!o.screenshot.empty() && o.frames <= 0) o.frames = 8;
  if (!o.framesPrefix.empty() && o.screenshot.empty()) o.screenshot = o.framesPrefix + "last.png";
  // The project is looked up before SDL starts, so resolve the base path by hand.
  if (o.projectDir.empty()) o.projectDir = std::string(SDL_GetBasePath() ? SDL_GetBasePath() : "./") + "project";
  return true;
}

// Median and 90th percentile of the measured frame times.
void printTiming(std::vector<f64> frameMs) {
  if (frameMs.empty()) return;
  std::sort(frameMs.begin(), frameMs.end());
  ACE_INFO("timing: %zu frames, median %.2f ms, 90th percentile %.2f ms", frameMs.size(), frameMs[frameMs.size() / 2],
           frameMs[std::min(frameMs.size() - 1, frameMs.size() * 9 / 10)]);
}

} // namespace

int main(int argc, char** argv) {
  Options opt;
  if (!parseOptions(argc, argv, opt)) return 2;
  Project project;
  if (!project.load(opt.projectDir)) return 1;
  opt.app.title = project.name;
  opt.app.width = project.width;
  opt.app.height = project.height;
  opt.app.hidden = opt.offscreen();

  App app;
  if (!app.init(opt.app)) return 1;
  app.fixedDt = opt.fixedDt;
  rhi::Device& device = *app.device;
  ACE_INFO("%s running on %s", project.name.c_str(), rhi::backendName(device.backend()));
  {
    Renderer renderer(device);
    Assets assets(device, project.dir);
    Scene scene;
    if (!scene.load(project.path(opt.scene.empty() ? project.startScene : opt.scene))) return 1;
    ScriptSystem scripts(scene, assets, app.input);
    FrameCapture capture; // offscreen target, used only with --screenshot / --frames-to
    std::vector<f64> frameMs;
    u64 lastTick = 0;

    for (int frame = 0; app.pump();) {
      if (opt.timingFrom >= 0) { // time from one loop start to the next
        u64 now = SDL_GetTicksNS();
        if (lastTick && frame > opt.timingFrom) frameMs.push_back((f64)(now - lastTick) / 1e6);
        lastTick = now;
      }

      // Gameplay: input, scripts, level changes, then the scene's transforms.
      for (SDL_Scancode code : opt.held) app.input.down[code] = true;
      scripts.update(app.dt);
      if (!scripts.pendingScene.empty()) {
        std::string next = std::exchange(scripts.pendingScene, std::string());
        if (scene.load(project.path(next))) scripts.restart(); // on failure the current level keeps running
      }
      scene.updateTransforms();

      // Rendering, from the scene's camera (or a default view if it has none).
      rhi::CommandList* cmd = device.beginFrame(!opt.offscreen());
      if (!cmd) continue;
      renderer.beginFrame(app.time);
      CameraView view;
      if (!Renderer::findCamera(scene, view)) view.world = glm::inverse(glm::lookAt(vec3(8, 8, 8), vec3(0), vec3(0, 1, 0)));
      if (opt.offscreen()) {
        rhi::TextureHandle target = capture.target(device, rhi::Format::RGBA8_SRGB);
        renderer.render(*cmd, scene, assets, view, target, rhi::Format::RGBA8_SRGB, capture.width(), capture.height(), scripts.texts);
      } else {
        renderer.render(*cmd, scene, assets, view, device.backbuffer(), device.backbufferFormat(), device.backbufferWidth(),
                        device.backbufferHeight(), scripts.texts);
      }
      device.endFrame();
      scripts.gameSize = renderer.gameSize();

      if (!opt.framesPrefix.empty()) { // every frame, for stability measurements
        char name[32];
        snprintf(name, sizeof(name), "%04d.png", frame);
        if (!capture.save(device, opt.framesPrefix + name)) {
          ACE_ERROR("could not write %s%s", opt.framesPrefix.c_str(), name);
          return 1;
        }
      }
      if (opt.frames > 0 && ++frame >= opt.frames) break;
    }

    printTiming(frameMs);
    if (opt.offscreen()) {
      if (!capture.save(device, opt.screenshot)) {
        ACE_ERROR("could not write screenshot %s", opt.screenshot.c_str());
        return 1;
      }
      ACE_INFO("wrote %s (%ux%u)", opt.screenshot.c_str(), capture.width(), capture.height());
    }
    device.waitIdle();
    capture.destroy(device);
  }
  return 0;
}
