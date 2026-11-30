// Work handed to other programs: app export (tools/export_*.sh on a background
// thread), opening files in a code editor, and new Lua script templates.
#include "widgets.h"
#ifdef __APPLE__
#include <spawn.h>
#endif

namespace ace {

using namespace editor_ui; // widgets.h: cards, chips, col (colors), Icon

void Editor::flushExportLog() {
  std::lock_guard<std::mutex> lock(exportMutex_);
  for (const std::string& line : exportLines_) {
    if (line.find("FAILED") != std::string::npos || line.find("error") != std::string::npos) ACE_ERROR("%s", line.c_str());
    else ACE_INFO("%s", line.c_str());
  }
  exportLines_.clear();
}

void Editor::startExport(const char* script, const char* extraArg) {
#ifdef _WIN32
  ACE_ERROR("exporting from the editor is not supported on Windows yet; see docs/HANDOFF.md");
  (void)script;
  (void)extraArg;
#else
  if (exporting_) return;
  if (exportThread_.joinable()) exportThread_.join();
  auto quote = [](const std::string& s) { // single-quote for sh, escaping embedded quotes
    std::string out = "'";
    for (char c : s) out += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return out + "'";
  };
  std::string command = quote(std::string(ACE_SOURCE_DIR) + "/tools/" + script) + " " + quote(project_.dir);
  if (extraArg) command += std::string(" ") + extraArg;
  command += " 2>&1";
  ACE_INFO("export: %s", command.c_str());
  exporting_ = true;
  exportResult_ = 0;
  exportThread_ = std::thread([this, command] {
    auto emit = [this](std::string line) {
      std::lock_guard<std::mutex> lock(exportMutex_);
      exportLines_.push_back(std::move(line));
    };
    FILE* pipe = popen(command.c_str(), "r");
    if (!pipe) {
      emit("export: could not start the export script");
      exportResult_ = -1;
    } else {
      char buffer[1024];
      while (fgets(buffer, sizeof(buffer), pipe)) {
        std::string line(buffer);
        while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
        emit(line);
      }
      int status = pclose(pipe);
      emit(status == 0 ? "export: done" : "export: FAILED (see the lines above)");
      exportResult_ = status == 0 ? 1 : -1;
    }
    exporting_ = false;
  });
#endif
}

// Open (or create, then open) the entity's Lua script in a code editor.
bool Editor::drawScriptButtons(Script& script) {
  std::error_code ec;
  bool exists = !script.path.empty() && std::filesystem::is_regular_file(project_.path(script.path), ec);
  if (exists) {
    if (ImGui::Button("Open script", ImVec2(-1, 0))) openInCodeEditor(project_.path(script.path));
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Edit %s. Saving it while the game runs reloads it.", script.path.c_str());
    return false;
  }
  if (!ImGui::Button(script.path.empty() ? "New script" : "Create this script", ImVec2(-1, 0))) return false;
  std::string path = script.path.empty() ? newScriptPath(scene_.reg.get<Name>(selected_).value) : script.path;
  if (!writeScriptTemplate(path, scene_.reg.get<Name>(selected_).value)) return false;
  script.path = path;
  assetsRefreshed_ = -10.0;
  openInCodeEditor(project_.path(path));
  return true;
}

// scripts/<name>.lua, made file-name safe and unique.
std::string Editor::newScriptPath(const std::string& entityName) {
  std::string base;
  for (char c : entityName) base += isalnum((unsigned char)c) ? (char)tolower((unsigned char)c) : '_';
  if (base.empty()) base = "script";
  std::string path = "scripts/" + base + ".lua";
  for (int n = 2; std::filesystem::exists(project_.path(path)); n++) path = "scripts/" + base + "_" + std::to_string(n) + ".lua";
  return path;
}

bool Editor::writeScriptTemplate(const std::string& relativePath, const std::string& entityName) {
  std::error_code ec;
  std::filesystem::path file = project_.path(relativePath);
  if (std::filesystem::exists(file, ec)) return true; // never overwrite someone's script
  std::filesystem::create_directories(file.parent_path(), ec);
  std::string text = "-- " + entityName + R"(: what this script does.
-- Functions: docs/SCRIPTING.md in the engine (ace.position, ace.key, ace.move, ...).
-- Saving this file while the game runs reloads it.
local Script = {}

function Script:start()
  -- Runs once, when play starts.
end

function Script:update(dt)
  -- Runs every frame; dt is the time since the last frame, in seconds.
  -- local x, y, z = ace.position(self.entity)
end

return Script
)";
  if (!writeTextFile(file.string(), text)) {
    ACE_ERROR("could not write %s", relativePath.c_str());
    return false;
  }
  ACE_INFO("created %s", relativePath.c_str());
  return true;
}

void Editor::openInCodeEditor(const std::string& file) {
  if (automated_) { // tests must not launch apps on the user's desktop
    ACE_INFO("would open %s", file.c_str());
    return;
  }
#ifdef __APPLE__
  // VS Code if it is installed (it knows Lua); otherwise the app macOS associates with .lua.
  std::error_code ec;
  if (std::filesystem::exists("/Applications/Visual Studio Code.app", ec)) {
    pid_t pid;
    const char* args[] = {"open", "-a", "Visual Studio Code", file.c_str(), nullptr};
    if (posix_spawnp(&pid, "open", nullptr, nullptr, (char* const*)args, nullptr) == 0) return;
  }
#endif
  // file:///C:/dir/x.lua on Windows, file:///dir/x.lua elsewhere.
  std::string path = std::filesystem::absolute(file).generic_string();
  if (path.empty() || path[0] != '/') path = "/" + path;
  std::string url = "file://";
  for (unsigned char c : path) { // percent-encode all but safe characters
    if (isalnum(c) || strchr("/-_.~:", c)) url += (char)c;
    else {
      char hex[4];
      snprintf(hex, sizeof(hex), "%%%02X", c);
      url += hex;
    }
  }
  if (!SDL_OpenURL(url.c_str())) ACE_ERROR("could not open %s: %s", file.c_str(), SDL_GetError());
}

bool Editor::exportTarget(const std::string& target) {
  if (target == "macos") startExport("export_macos.sh", nullptr);
  else if (target == "ios-simulator") startExport("export_ios.sh", "simulator");
  else if (target == "ios-device") startExport("export_ios.sh", "device");
  else return false;
  return true;
}

} // namespace ace
