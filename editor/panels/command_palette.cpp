// Command palette (Cmd/Ctrl+K): fuzzy search over entities, assets and actions.
#include "../widgets.h"

namespace ace {

using namespace editor_ui; // widgets.h: cards, chips, col (colors), Icon

// ---------------------------------------------------------------- command palette

namespace {
struct Command {
  std::string label, note; // note: shortcut or kind, shown on the right
  Icon icon;
  std::function<void()> run;
  int score = 0;
};
} // namespace

void Editor::drawCommandPalette() {
  if (std::exchange(commandsOpen_, false)) {
    commandQuery_.clear();
    commandIndex_ = 0;
    ImGui::OpenPopup("##commands");
  }
  ImGuiViewport* vp = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + 48), ImGuiCond_Always, ImVec2(0.5f, 0));
  ImGui::SetNextWindowSize(ImVec2(std::min(600.0f, vp->WorkSize.x - 40), 0));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10, 10));
  ImGui::PushStyleColor(ImGuiCol_PopupBg, col::kCard);
  bool open = ImGui::BeginPopup("##commands");
  ImGui::PopStyleColor();
  ImGui::PopStyleVar();
  if (!open) return;

  // Everything the palette can do. Entities and files join once something is typed.
  std::vector<Command> all;
  auto add = [&](std::string label, std::string note, Icon which, std::function<void()> run) { all.push_back({std::move(label), std::move(note), which, std::move(run)}); };
  add(playing_ ? "Stop" : "Play", "F5", playing_ ? Icon::Stop : Icon::Play, [this] { setPlaying(!playing_); });
  add("Save scene", modKey("S"), Icon::Scene, [this] { saveScene(); });
  add("Save scene as...", "", Icon::Scene, [this] { openSaveAs_ = true; });
  add("New scene", "", Icon::Scene, [this] { newScene(); });
  add("Undo", modKey("Z"), Icon::Reset, [this] { undo(); });
  add("Redo", modKey("Shift+Z"), Icon::Reset, [this] { redo(); });
  if (!playing_) {
    for (int i = 0; i < (int)std::size(kCreateLabels); i++)
      add(std::string("Create ") + kCreateLabels[i], "Create", Icon::Plus, [this, i] {
        createItem(i);
        commit();
      });
    if (selected_ != kNoEntity) {
      add("Duplicate selection", modKey("D"), Icon::Prefab, [this] { duplicateRequest_ = true; });
      add("Delete selection", "Del", Icon::Close, [this] { deleteRequest_ = true; });
      add("Frame selection", "F", Icon::Frame, [this] { frameSelection(); });
      add("Rename selection", "F2", Icon::File, [this] {
        renaming_ = selected_;
        renameText_ = scene_.reg.get<Name>(selected_).value;
      });
    }
    add("Select all", modKey("A"), Icon::Select, [this] { selectAll(orderedEntities(scene_)); });
  }
  add("Tool: select", "Q", Icon::Select, [this] { gizmoOp_ = -1, buildMode_ = false; });
  add("Tool: move", "W", Icon::Move, [this] { gizmoOp_ = 0, buildMode_ = false; });
  add("Tool: rotate", "E", Icon::Rotate, [this] { gizmoOp_ = 1, buildMode_ = false; });
  add("Tool: scale", "R", Icon::Scale, [this] { gizmoOp_ = 2, buildMode_ = false; });
  add("Toggle build mode", "B", Icon::Build, [this] { buildMode_ = !buildMode_; });
  add("Toggle snapping", "", Icon::Snap, [this] { snap_ = !snap_; });
  add("Toggle orthographic view", "", Icon::Camera, [this] { camera_.orthographic = !camera_.orthographic; });
  auto setting = [&](const char* label, bool RenderSettings::*field) {
    add(label, "Render", Icon::Sun, [this, field] {
      scene_.settings.*field = !(scene_.settings.*field);
      if (!playing_) commit();
    });
  };
  setting("Toggle path tracing", &RenderSettings::pathTraced);
  setting("Toggle world pixels", &RenderSettings::worldPixels);
  setting("Toggle screen pixels (pixel art)", &RenderSettings::pixelArt);
  setting("Toggle shadows", &RenderSettings::shadows);
  setting("Toggle outlines", &RenderSettings::outlines);
  add("Show inspector", "", Icon::Select, [this] { inspectorOpen_ = true, rightTab_ = 0; });
  add("Show render settings", "", Icon::Sun, [this] { inspectorOpen_ = true, rightTab_ = 1; });
  add("Show palette", "", Icon::Image, [this] { inspectorOpen_ = true, rightTab_ = 2; });
  add("Show assets", modKey("J"), Icon::Folder, [this] { drawerTab_ = lastDrawerTab_ = 0; });
  add("Show console", "", Icon::Console, [this] { drawerTab_ = lastDrawerTab_ = 1; });
  add("Show shaders (HLSL / graph)", "", Icon::File, [this] { drawerTab_ = lastDrawerTab_ = 2; });
  add("Hide or show panels", modKey("\\"), Icon::Grid, [this] { panelsHidden_ = !panelsHidden_; });
  add("Reload assets", "", Icon::File, [this] { reloadAssets(); });
  if (!commandQuery_.empty()) {
    for (auto [e, n] : scene_.reg.view<Name>().each())
      add(n.value, "Entity", entityIcon(e), [this, e = e] {
        selectAll({e});
        frameSelection();
      });
    for (const std::string& f : assetFiles_) {
      AssetKind kind = assetKind(f);
      const char* verb = kind == AssetKind::Scene ? "Open scene" : kind == AssetKind::Prefab ? "Place prefab" : kind == AssetKind::Script ? "Edit script" : "Show file";
      add(f, verb, assetIcon(kind), [this, f, kind] {
        if (kind == AssetKind::Scene || kind == AssetKind::Prefab || kind == AssetKind::Script) {
          openAsset(f);
        } else {
          drawerTab_ = lastDrawerTab_ = 0;
          assetFilter_.clear();
          assetFolder_ = f.find('/') == std::string::npos ? "" : f.substr(0, f.find_last_of('/'));
          assetSelected_ = f;
        }
      });
    }
  }

  if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
  ImGui::SetNextItemWidth(-1);
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10, 8));
  bool enter = ImGui::InputTextWithHint("##query", "Type an action, an entity or a file name", &commandQuery_, ImGuiInputTextFlags_EnterReturnsTrue);
  ImGui::PopStyleVar();
  testRect("commands:query");
  if (ImGui::IsItemEdited()) commandIndex_ = 0;

  std::vector<Command*> matches;
  for (Command& c : all)
    if ((c.score = ui::fuzzyScore(commandQuery_, c.label)) >= 0) matches.push_back(&c);
  std::stable_sort(matches.begin(), matches.end(), [](Command* a, Command* b) { return a->score > b->score; });
  int count = (int)matches.size();
  if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) commandIndex_ = std::min(commandIndex_ + 1, count - 1);
  if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) commandIndex_ = std::max(commandIndex_ - 1, 0);
  commandIndex_ = std::clamp(commandIndex_, 0, std::max(0, count - 1));

  Command* run = nullptr;
  if (enter && count > 0) run = matches[commandIndex_];
  const f32 rowH = ImGui::GetFrameHeight() + 2;
  ImGui::BeginChild("##list", ImVec2(0, std::min(count, 10) * (rowH + ImGui::GetStyle().ItemSpacing.y) + 2));
  for (int i = 0; i < count; i++) {
    ImGui::PushID(i);
    ImVec2 p = ImGui::GetCursorScreenPos();
    if (ImGui::Selectable("##row", i == commandIndex_, 0, ImVec2(0, rowH))) run = matches[i];
    if (i == commandIndex_ && (ImGui::IsKeyPressed(ImGuiKey_DownArrow) || ImGui::IsKeyPressed(ImGuiKey_UpArrow))) ImGui::SetScrollHereY();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    f32 cy = p.y + rowH * 0.5f, fs = ImGui::GetFontSize();
    ui::icon(dl, ImVec2(p.x + 10, cy), matches[i]->icon, i == commandIndex_ ? col::kAccent : col::kDim);
    dl->AddText(ImVec2(p.x + 24, cy - fs * 0.5f), col::kText, matches[i]->label.c_str());
    f32 nw = ImGui::CalcTextSize(matches[i]->note.c_str()).x;
    dl->AddText(ImVec2(p.x + ImGui::GetContentRegionAvail().x - nw - 6, cy - fs * 0.5f), col::kFaint, matches[i]->note.c_str());
    ImGui::PopID();
  }
  ImGui::EndChild();
  if (count == 0) ImGui::TextDisabled("Nothing matches. Try fewer letters.");
  if (run) {
    ImGui::CloseCurrentPopup();
    run->run();
  } else if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
    ImGui::CloseCurrentPopup();
  }
  ImGui::EndPopup();
}

} // namespace ace
