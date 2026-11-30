// Top bar (menus, play controls), Save As dialog and status bar.
#include "../widgets.h"
#include "../projects.h"

namespace ace {

using namespace editor_ui; // widgets.h: cards, chips, col (colors), Icon

// ---------------------------------------------------------------- bars

void Editor::drawCreateItems() {
  for (int i = 0; i < (int)std::size(kCreateLabels); i++) {
    if (i == 6) ImGui::Separator();
    if (ImGui::MenuItem(kCreateLabels[i])) {
      createItem(i);
      commit();
    }
    if (i == 1 && ImGui::IsItemHovered()) ImGui::SetTooltip("A textured, solid level-building brick (world-mapped texture + collider)");
    testRect(std::string("item:") + kCreateLabels[i]);
  }
}

void Editor::drawTopBar() {
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10, 10));
  ImGui::PushStyleColor(ImGuiCol_MenuBarBg, col::kBar);
  if (ImGui::BeginMainMenuBar()) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    f32 barH = ImGui::GetWindowHeight();
    // Logo, in the engine's own pixel font.
    ImVec2 p = ImGui::GetCursorScreenPos();
    f32 ls = fontSize(ui::fonts.pixelLarge);
    dl->AddText(ui::fonts.pixelLarge, ls, ImVec2(p.x + 4, p.y + (barH - ls) * 0.5f + 2), col::kAccent, "ACE");
    ImGui::Dummy(ImVec2(ui::fonts.pixelLarge->CalcTextSizeA(ls, FLT_MAX, 0, "ACE").x + 12, 1));

    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8, 6)); // menu contents
    bool fileMenu = ImGui::BeginMenu("File");
    testRect("menu:File");
    if (fileMenu) {
      if (ImGui::MenuItem("Open Project...")) {
        // An empty folder starts a new project.
        if (confirmLeave()) {
          std::string dir = chooseProject(app_.window);
          if (!dir.empty()) requestedProject = dir;
        }
      }
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("Pick a project folder, or an empty folder for a new project");
      ImGui::Separator();
      if (ImGui::MenuItem("New Scene")) newScene();
      testRect("item:New Scene");
      if (ImGui::BeginMenu("Open Scene")) {
        for (const std::string& f : assetFiles_)
          if (endsWith(f, ".scene.json") && ImGui::MenuItem(f.c_str(), nullptr, f == scenePath_)) openScene(f);
        ImGui::EndMenu();
      }
      if (ImGui::MenuItem("Save Scene", modKey("S").c_str())) saveScene();
      if (ImGui::MenuItem("Save Scene As...")) openSaveAs_ = true;
      testRect("item:Save Scene As...");
      ImGui::Separator();
      if (ImGui::MenuItem("Use As Start Scene", nullptr, project_.startScene == scenePath_)) {
        project_.startScene = scenePath_;
        project_.save();
      }
      if (ImGui::MenuItem("Reload Assets")) reloadAssets();
      if (ImGui::BeginMenu("Export", !exporting_)) {
        if (ImGui::MenuItem("macOS app")) exportTarget("macos");
        if (ImGui::MenuItem("iOS Simulator app")) exportTarget("ios-simulator");
        if (ImGui::MenuItem("iOS device app (unsigned)")) exportTarget("ios-device");
        ImGui::EndMenu();
      }
      if (exporting_) ImGui::TextDisabled("Exporting... (see Console)");
      ImGui::Separator();
      if (ImGui::MenuItem("Quit")) {
        SDL_Event quit{};
        quit.type = SDL_EVENT_QUIT;
        SDL_PushEvent(&quit);
      }
      ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Edit")) {
      if (ImGui::MenuItem("Undo", modKey("Z").c_str(), false, !playing_ && undoIndex_ > 0)) undo();
      if (ImGui::MenuItem("Redo", modKey("Shift+Z").c_str(), false, !playing_ && undoIndex_ + 1 < undoStack_.size())) redo();
      ImGui::Separator();
      if (ImGui::MenuItem("Copy", modKey("C").c_str(), false, selected_ != kNoEntity)) copySelection();
      if (ImGui::MenuItem("Paste", modKey("V").c_str())) paste();
      if (ImGui::MenuItem("Duplicate", modKey("D").c_str(), false, selected_ != kNoEntity)) duplicateRequest_ = true;
      if (ImGui::MenuItem("Delete", "Del", false, selected_ != kNoEntity)) deleteRequest_ = true;
      ImGui::Separator();
      if (ImGui::MenuItem("Select All", modKey("A").c_str())) selectAll(orderedEntities(scene_));
      if (ImGui::MenuItem("Frame Selection", "F", false, selected_ != kNoEntity)) frameSelection();
      ImGui::EndMenu();
    }
    bool createMenu = ImGui::BeginMenu("Create");
    testRect("menu:Create");
    if (createMenu) {
      ImGui::BeginDisabled(playing_);
      drawCreateItems();
      ImGui::EndDisabled();
      ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("View")) {
      if (ImGui::MenuItem("Command Palette", modKey("K").c_str())) openCommands();
      ImGui::Separator();
      if (ImGui::MenuItem("Scene List", nullptr, sceneOpen_)) sceneOpen_ = !sceneOpen_;
      if (ImGui::MenuItem("Inspector", nullptr, inspectorOpen_ && rightTab_ == 0)) inspectorOpen_ = true, rightTab_ = 0;
      if (ImGui::MenuItem("Render Settings", nullptr, inspectorOpen_ && rightTab_ == 1)) inspectorOpen_ = true, rightTab_ = 1;
      if (ImGui::MenuItem("Palette", nullptr, inspectorOpen_ && rightTab_ == 2)) inspectorOpen_ = true, rightTab_ = 2;
      if (ImGui::MenuItem("Assets", modKey("J").c_str(), drawerTab_ == 0)) toggleDrawer(drawerTab_, lastDrawerTab_, 0);
      if (ImGui::MenuItem("Console", nullptr, drawerTab_ == 1)) toggleDrawer(drawerTab_, lastDrawerTab_, 1);
      if (ImGui::MenuItem("Shaders", nullptr, drawerTab_ == 2)) toggleDrawer(drawerTab_, lastDrawerTab_, 2);
      ImGui::Separator();
      if (ImGui::MenuItem("Hide Panels", modKey("\\").c_str(), panelsHidden_)) panelsHidden_ = !panelsHidden_;
      if (ImGui::MenuItem("Orthographic", nullptr, camera_.orthographic)) camera_.orthographic = !camera_.orthographic;
      ImGui::EndMenu();
    }
    ImGui::PopStyleVar();

    // Where we are: project / scene, with a dot while there are unsaved changes.
    ImGui::Dummy(ImVec2(10, 1));
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(col::kFaint), "%s  /", project_.name.c_str());
    ImGui::TextUnformatted(stem(scenePath_).c_str());
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", scenePath_.c_str());
    if (dirty_) {
      ImVec2 r = ImGui::GetItemRectMax(), l = ImGui::GetItemRectMin();
      f32 cy = (l.y + r.y) * 0.5f;
      dl->AddRectFilled(ImVec2(r.x + 6, cy - 3), ImVec2(r.x + 12, cy + 3), col::kAccent);
      ImGui::Dummy(ImVec2(10, 1));
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("Unsaved changes (%s)", modKey("S").c_str());
    }

    // Transport, centered in the window. Each button is placed explicitly:
    // SameLine in a menu bar would put the second one at the top of the bar.
    const f32 btn = 26.0f, btnY = floorf((barH - btn) * 0.5f), midX = floorf(ImGui::GetWindowWidth() * 0.5f);
    ImGui::SetCursorPos(ImVec2(midX - btn - 1, btnY));
    if (ui::iconButton("##play", playing_ ? Icon::Stop : Icon::Play, playing_, playing_ ? "Stop (F5)" : "Play (F5)", btn)) setPlaying(!playing_);
    ImGui::SetCursorPos(ImVec2(midX + 1, btnY));
    ImGui::BeginDisabled(!playing_);
    if (ui::iconButton("##pause", Icon::Pause, paused_, "Pause (F6)", btn)) paused_ = !paused_;
    ImGui::EndDisabled();
    if (playing_) { // the mode, beside the transport (never over the game's own HUD)
      const char* label = paused_ ? "PAUSED" : "PLAYING";
      f32 ps = fontSize(ui::fonts.pixel);
      ImVec2 ts = ui::fonts.pixel->CalcTextSizeA(ps, FLT_MAX, 0, label);
      ImVec2 a(ImGui::GetWindowPos().x + midX + btn + 10, ImGui::GetWindowPos().y + floorf((barH - ps) * 0.5f) - 3);
      dl->AddRectFilled(a, ImVec2(a.x + ts.x + 12, a.y + ps + 5), paused_ ? col::kWarn : col::kPlay);
      dl->AddText(ui::fonts.pixel, ps, ImVec2(a.x + 6, a.y + 3), col::kBackdrop, label);
    }

    // The command palette's entry point, right-aligned like a search field.
    const f32 w = 300.0f, h = 26.0f;
    ImGui::SetCursorPos(ImVec2(ImGui::GetWindowWidth() - w - 12, (barH - h) * 0.5f));
    ImVec2 q = ImGui::GetCursorScreenPos();
    if (ImGui::InvisibleButton("##commands", ImVec2(w, h))) openCommands();
    dl->AddRectFilled(q, ImVec2(q.x + w, q.y + h), ImGui::IsItemHovered() ? col::kHover : col::kRaised);
    ui::icon(dl, ImVec2(q.x + 14, q.y + h * 0.5f), Icon::Search, col::kDim);
    f32 ty = q.y + (h - ImGui::GetFontSize()) * 0.5f;
    dl->AddText(ImVec2(q.x + 28, ty), col::kFaint, "Search or run a command");
    std::string keys = modKey("K");
    dl->AddText(ImVec2(q.x + w - 10 - ImGui::CalcTextSize(keys.c_str()).x, ty), col::kFaint, keys.c_str());
    ImGui::EndMainMenuBar();
  }
  ImGui::PopStyleColor();
  ImGui::PopStyleVar();
}

void Editor::drawSaveAs() {
  if (std::exchange(openSaveAs_, false)) {
    saveAsPath_ = scenePath_;
    ImGui::OpenPopup("Save Scene As");
  }
  if (!ImGui::BeginPopupModal("Save Scene As", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
  ImGui::TextUnformatted("Path inside the project:");
  ImGui::SetNextItemWidth(360);
  ImGui::InputText("##path", &saveAsPath_);
  testRect("saveas:path");
  // Keep saves inside the project folder.
  bool valid = !saveAsPath_.empty() && saveAsPath_[0] != '/' && saveAsPath_.find("..") == std::string::npos;
  ImGui::BeginDisabled(!valid);
  bool save = ImGui::Button("Save");
  testRect("saveas:save");
  if (save) {
    if (!endsWith(saveAsPath_, ".scene.json")) saveAsPath_ += ".scene.json";
    scenePath_ = saveAsPath_;
    saveScene();
    ImGui::CloseCurrentPopup();
  }
  ImGui::EndDisabled();
  ImGui::SameLine();
  if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
  ImGui::EndPopup();
}

void Editor::drawStatusBar() {
  ImGui::PushStyleColor(ImGuiCol_WindowBg, col::kBar);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10, 2));
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6, 3));
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6, 0));
  f32 h = ImGui::GetFrameHeight() + 4;
  if (ImGui::BeginViewportSideBar("##status", ImGui::GetMainViewport(), ImGuiDir_Down, h,
                                  ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav)) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    // What is selected.
    ImGui::AlignTextToFramePadding();
    if (selected_ != kNoEntity) {
      ImVec2 p = ImGui::GetCursorScreenPos();
      ImGui::Dummy(ImVec2(12, ImGui::GetFrameHeight()));
      ui::icon(dl, ImVec2(p.x + 5, p.y + ImGui::GetFrameHeight() * 0.5f), entityIcon(selected_), col::kAccent);
      ImGui::SameLine();
      ImGui::TextUnformatted(scene_.reg.get<Name>(selected_).value.c_str());
      if (!extraSelection_.empty()) {
        ImGui::SameLine();
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(col::kFaint), "+%zu", extraSelection_.size());
      }
    } else {
      ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(col::kFaint), "No selection");
    }

    // Right side: drawer toggles and stats.
    std::string stats = std::string(rhi::backendName(app_.device->backend())) + "   " + std::to_string((int)(ImGui::GetIO().Framerate + 0.5f)) + " fps";
    std::string console = unseenErrors_ ? "Console  " + std::to_string(unseenErrors_) + (unseenErrors_ == 1 ? " error" : " errors") : "Console";
    f32 rightW = chipWidth("Assets") + chipWidth(console.c_str()) + ImGui::CalcTextSize(stats.c_str()).x + 18;
    f32 rightX = ImGui::GetWindowWidth() - rightW - 10;

    // Middle: the latest log line for a few seconds, otherwise what you can do now.
    std::string hint;
    ImU32 ink = col::kDim;
    if (app_.time - statusTime_ < 4.0) {
      static const ImU32 inks[] = {col::kText, col::kWarn, col::kError};
      hint = statusLine_;
      ink = inks[(int)statusLevel_];
    } else if (playing_) {
      hint = paused_ ? "Paused     F6 resume     F5 stop" : "Playing     F5 stop     F6 pause     changes made now are undone when you stop";
    } else if (buildMode_) {
      hint = "Click a surface: add a block     Shift+click: remove one     B or Esc: leave Build";
    } else if (selected_ != kNoEntity) {
      hint = "W move     E rotate     R scale     F frame     F2 rename     " + modKey("D") + " duplicate     Del delete";
    } else {
      hint = "Click: select     Right-drag: orbit     Middle-drag: pan     Wheel: zoom     " + modKey("K") + ": find anything";
    }
    ImGui::SameLine(0, 20);
    f32 room = rightX - ImGui::GetCursorPosX() - 16;
    if (room > 40) ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(ink), "%s", fitText(hint, room).c_str());

    ImGui::SameLine(rightX);
    if (chip("Assets", drawerTab_ == 0, ("Project files (" + modKey("J") + ")").c_str())) toggleDrawer(drawerTab_, lastDrawerTab_, 0);
    ImGui::SameLine();
    if (chip(console.c_str(), drawerTab_ == 1, "Log messages", unseenErrors_ ? col::kError : 0)) toggleDrawer(drawerTab_, lastDrawerTab_, 1);
    ImGui::SameLine(0, 12);
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(col::kFaint), "%s", stats.c_str());
  }
  ImGui::End();
  ImGui::PopStyleVar(3);
  ImGui::PopStyleColor();
}

} // namespace ace
