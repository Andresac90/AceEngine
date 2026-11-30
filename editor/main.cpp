// Level editor entry point (also the executable inside AceEngine.app).
//
//   ace_editor                          reopen the last project, or ask for one (folder picker)
//   ace_editor [project_dir]            open that project
//   ace_editor --new <dir>              create a starter project there and open it
//   options: --backend metal|vulkan|d3d12, --validation, --software-rays (no ray-tracing hardware),
//            --export macos|ios-simulator|ios-device   run File > Export, exit when done
//            --focus <panel>   show a panel: Render, Palette, Assets, Console, Shaders, ShaderGraph or Commands
//            --autotest   scripted interaction test; exits non-zero on failure (use a project copy)
//            --screenshot out.png [--frames N] [--select <entity>] [--play]   (automated UI capture)
#include "editor.h"
#include "projects.h"
#include "runtime/frame_capture.h"
#include <SDL3/SDL_main.h>
#include <imgui_impl_sdl3.h>

using namespace ace;

namespace {

struct Options {
  std::string projectDir, screenshot, select, exportTarget, focusName;
  bool play = false, autotest = false;
  int frames = 0; // stop after this many frames (0 = run until closed)
  AppDesc app;
  // Automated runs render offscreen into a hidden window: no window flashes up,
  // and they keep working while the display is asleep. They never ask questions
  // and never touch the remembered project or saved layout.
  bool automated() const { return !screenshot.empty() || autotest || !exportTarget.empty(); }
};

// Returns the process exit code to stop with (after logging why), or 0 to run.
int parseOptions(int argc, char** argv, Options& o) {
  o.app.title = "AceEngine";
  o.app.width = 1600;
  o.app.height = 900;
  for (int i = 1; i < argc; i++) {
    std::string a = argv[i];
    auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
    if (a == "--new") {
      o.projectDir = next();
      if (o.projectDir.empty() || !createProject(o.projectDir)) {
        ACE_ERROR("could not create a project at '%s'", o.projectDir.c_str());
        return 1;
      }
    } else if (a == "--backend") {
      std::string name = next();
      if (!parseBackend(name, o.app.backend)) {
        ACE_ERROR("backend '%s' is unknown or not available in this build", name.c_str());
        return 2;
      }
    } else if (a == "--validation") o.app.validation = true;
    else if (a == "--software-rays") o.app.softwareRays = true;
    else if (a == "--screenshot") o.screenshot = next();
    else if (a == "--frames") o.frames = atoi(next().c_str());
    else if (a == "--select") o.select = next();
    else if (a == "--play") o.play = true;
    else if (a == "--autotest") o.autotest = true;
    else if (a == "--export") o.exportTarget = next();
    else if (a == "--focus") o.focusName = next();
    else if (a.rfind("-psn_", 0) == 0) continue; // macOS may pass a process serial number to apps opened from Finder
    else if (a[0] != '-') o.projectDir = a;
    else {
      ACE_ERROR("unknown option %s", a.c_str());
      return 2;
    }
  }
  if (!o.screenshot.empty() && o.frames <= 0) o.frames = 10;
  o.app.hidden = o.automated();
  if (o.automated() && o.projectDir.empty()) o.projectDir = lastProject(); // read-only: automated runs never change it
  if (o.automated() && o.projectDir.empty()) {
    ACE_ERROR("automated runs need a project folder argument (no project is remembered)");
    return 2;
  }
  return 0;
}

enum class SessionEnd { Quit, OpenOtherProject, Failed, BadArgument };

// Runs the editor on one project until the user quits, opens another project
// (File > Open Project: `nextProject` is set) or an automated run ends.
SessionEnd runEditor(App& app, const Project& project, const Options& opt, std::string& nextProject) {
  rhi::Device& device = *app.device;
  Editor editor(app, project, opt.automated());
  if (!opt.select.empty()) editor.select(opt.select);
  if (opt.play) editor.play();
  editor.autotest = opt.autotest;
  editor.focusWindow = opt.focusName;
  if (!opt.exportTarget.empty() && !editor.exportTarget(opt.exportTarget)) {
    ACE_ERROR("unknown export target '%s' (macos, ios-simulator, ios-device)", opt.exportTarget.c_str());
    return SessionEnd::BadArgument;
  }

  FrameCapture capture; // offscreen target of automated runs
  int autotestResult = 0;
  bool openOther = false;
  for (int frame = 0;;) {
    if (!app.pump([&](const SDL_Event& e) { editor.onEvent(e); })) {
      if (editor.confirmLeave()) break; // quit (Cmd+Q, window close)
      continue;
    }
    editor.buildUi();
    if (!editor.requestedProject.empty()) { // File > Open Project
      ImGui::EndFrame();
      nextProject = editor.requestedProject;
      openOther = true;
      break;
    }
    rhi::CommandList* cmd = device.beginFrame(!opt.automated());
    if (!cmd) {
      ImGui::EndFrame();
      continue;
    }
    // Offscreen: same format as the window would use, so the UI pipeline matches.
    editor.render(*cmd, opt.automated() ? capture.target(device, device.backbufferFormat()) : device.backbuffer());
    device.endFrame();
    if (opt.frames > 0 && ++frame >= opt.frames) break;
    if (opt.autotest && (autotestResult = editor.autotestResult()) != 0) break;
    if (!opt.exportTarget.empty() && editor.exportResult() != 0) break;
  }

  bool failed = (opt.autotest && autotestResult != 1) || (!opt.exportTarget.empty() && editor.exportResult() != 1);
  if (!failed && !opt.screenshot.empty() && capture.save(device, opt.screenshot)) ACE_INFO("wrote %s", opt.screenshot.c_str());
  device.waitIdle();
  capture.destroy(device);
  return failed ? SessionEnd::Failed : (openOther ? SessionEnd::OpenOtherProject : SessionEnd::Quit);
}

} // namespace

int main(int argc, char** argv) {
  Options opt;
  if (int exitCode = parseOptions(argc, argv, opt)) return exitCode;

  App app;
  if (!app.init(opt.app)) return 1;
  app.allowMouseLock = false; // play mode inside the editor looks with right-drag instead

  std::string projectDir = opt.projectDir;
  if (projectDir.empty()) projectDir = lastProject();
  if (projectDir.empty()) projectDir = chooseProject(app.window);
  while (!projectDir.empty()) {
    Project project;
    if (!project.load(projectDir)) {
      if (opt.automated()) return 1;
      SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Could not open the project", ("Could not read\n" + projectDir + "/project.json").c_str(),
                               app.window);
      projectDir = chooseProject(app.window);
      continue;
    }
    if (!opt.automated()) rememberProject(projectDir);
    std::string nextProject;
    SessionEnd end = runEditor(app, project, opt, nextProject);
    if (end == SessionEnd::Failed) return 1;
    if (end == SessionEnd::BadArgument) return 2;
    projectDir = end == SessionEnd::OpenOtherProject ? nextProject : std::string();
  }
  return 0;
}
