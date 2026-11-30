// Editor core: construction, the frame (buildUi/render/shortcuts), documents
// (undo, open/save, play mode) and selection. Panels live in panels/*.cpp.
#include "widgets.h"
#include "projects.h"
#include <ImGuizmo.h>
#include <imgui_impl_sdl3.h>

namespace ace {

using json = nlohmann::json;
using namespace editor_ui; // widgets.h: cards, chips, col (colors), Icon

constexpr size_t kMaxUndoSteps = 100;
constexpr size_t kMaxConsoleLines = 500;

CameraView EditorCamera::view() const {
  quat rot = glm::angleAxis(glm::radians(yaw), vec3(0, 1, 0)) * glm::angleAxis(glm::radians(pitch), vec3(1, 0, 0));
  CameraView v;
  v.world = glm::translate(mat4(1.0f), target + rot * vec3(0, 0, distance)) * glm::mat4_cast(rot);
  v.camera.orthographic = orthographic;
  v.camera.orthoSize = orthoSize;
  v.camera.farPlane = 500.0f;
  return v;
}

Editor::Editor(App& app, Project project, bool automated)
    : app_(app), project_(std::move(project)), renderer_(*app.device), assets_(*app.device, project_.dir) {
  setLogSink([this](LogLevel level, const std::string& line) {
    console_.emplace_back(level, line);
    if (console_.size() > kMaxConsoleLines) console_.erase(console_.begin());
    statusLine_ = line;
    statusLevel_ = level;
    statusTime_ = app_.time;
    if (level == LogLevel::Error) unseenErrors_++;
  });

  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
  // Panel sizes live in the user's settings folder: an app opened from Finder
  // starts in "/", which is not writable. Automated runs use the default layout.
  automated_ = automated;
  iniPath_ = editorSettingsDir() + "imgui.ini";
  io.IniFilename = automated ? nullptr : iniPath_.c_str();
  io.ConfigWindowsMoveFromTitleBarOnly = true;
  ui::setup(SDL_GetWindowPixelDensity(app_.window));
  ImGuizmo::Style& gizmo = ImGuizmo::GetStyle(); // axis colors match the inspector's X/Y/Z strips
  for (int i = 0; i < 3; i++) gizmo.Colors[ImGuizmo::DIRECTION_X + i] = ImGui::ColorConvertU32ToFloat4(ui::color::kAxis[i]);
  gizmo.Colors[ImGuizmo::SELECTION] = ImGui::ColorConvertU32ToFloat4(ui::color::kAccent);
  ImGui_ImplSDL3_InitForOther(app_.window);
  uiFormat = app_.device->backbufferFormat();
  ui_ = std::make_unique<ImGuiRhi>(*app_.device, renderer_.loadShader("imgui", rhi::ShaderStage::Vertex),
                                   renderer_.loadShader("imgui", rhi::ShaderStage::Fragment), uiFormat);
  openScene(project_.startScene);
  ACE_INFO("Editor ready: %s (%s)", project_.name.c_str(), rhi::backendName(app_.device->backend()));
}

Editor::~Editor() {
  if (exportThread_.joinable()) exportThread_.join(); // let a running export finish rather than leave a half-built app
  flushExportLog();
  setLogSink({});
  app_.device->waitIdle();
  scripts_.reset();
  ui_.reset();
  ImGui_ImplSDL3_Shutdown();
  ImGui::DestroyContext();
}

void Editor::onEvent(const SDL_Event& e) { ImGui_ImplSDL3_ProcessEvent(&e); }

// ---------------------------------------------------------------- documents

void Editor::commit() {
  undoStack_.resize(undoStack_.empty() ? 0 : undoIndex_ + 1); // drop any redo tail
  undoStack_.push_back(scene_.toJson().dump());
  if (undoStack_.size() > kMaxUndoSteps) undoStack_.erase(undoStack_.begin());
  undoIndex_ = undoStack_.size() - 1;
  dirty_ = true;
}

void Editor::restore(const std::string& snapshot) {
  std::vector<Entity> before = orderedEntities(scene_);
  auto it = std::find(before.begin(), before.end(), selected_);
  size_t index = it == before.end() ? SIZE_MAX : (size_t)(it - before.begin());
  scene_.fromJson(json::parse(snapshot, nullptr, false));
  std::vector<Entity> after = orderedEntities(scene_);
  selected_ = index < after.size() ? after[index] : kNoEntity;
}

void Editor::undo() {
  if (playing_ || undoIndex_ == 0) return;
  restore(undoStack_[--undoIndex_]);
  dirty_ = true;
}

void Editor::redo() {
  if (playing_ || undoIndex_ + 1 >= undoStack_.size()) return;
  restore(undoStack_[++undoIndex_]);
  dirty_ = true;
}

void Editor::newScene() {
  setPlaying(false);
  int n = 1;
  do {
    scenePath_ = "scenes/untitled_" + std::to_string(n++) + ".scene.json";
  } while (std::filesystem::exists(project_.path(scenePath_)));
  scene_.clear();
  scene_.settings = RenderSettings{};
  Entity cam = scene_.create("Camera");
  scene_.reg.emplace<Camera>(cam);
  scene_.reg.get<Transform>(cam).position = {10, 10, 10};
  scene_.reg.get<Transform>(cam).rotation = quat(glm::radians(vec3(-35.264f, 45.0f, 0.0f)));
  Entity sun = scene_.create("Sun");
  scene_.reg.emplace<Light>(sun);
  scene_.reg.get<Transform>(sun).rotation = quat(glm::radians(vec3(-50.0f, 30.0f, 0.0f)));
  selected_ = kNoEntity;
  locked_.clear();
  undoStack_.clear();
  commit();
}

void Editor::openScene(const std::string& relativePath) {
  setPlaying(false);
  if (!scene_.load(project_.path(relativePath))) {
    if (scenePath_.empty()) newScene(); // nothing loaded yet: start with an empty scene
    return;
  }
  scenePath_ = relativePath;
  selected_ = kNoEntity;
  locked_.clear();
  undoStack_.clear();
  commit();
  dirty_ = false;
}

void Editor::saveScene() {
  if (playing_) {
    ACE_WARN("stop the game before saving (play-mode changes are temporary)");
    return;
  }
  std::error_code ec;
  std::filesystem::create_directories(std::filesystem::path(project_.path(scenePath_)).parent_path(), ec);
  if (scene_.save(project_.path(scenePath_))) {
    dirty_ = false;
    ACE_INFO("saved %s", scenePath_.c_str());
  } else {
    ACE_ERROR("could not write %s", scenePath_.c_str());
  }
  assetsRefreshed_ = -10.0;
}

void Editor::setPlaying(bool playing) {
  if (playing == playing_) return;
  playing_ = playing;
  paused_ = false;
  if (playing) {
    playSnapshot_ = scene_.toJson().dump();
    scripts_ = std::make_unique<ScriptSystem>(scene_, assets_, app_.input);
  } else {
    scripts_.reset();
    restore(playSnapshot_);
  }
}

Entity Editor::createEntity(const char* name, const char* mesh, const vec3* at) {
  Entity e = scene_.create(name);
  Transform& t = scene_.reg.get<Transform>(e);
  if (at) {
    t.position = *at;
  } else { // the point the camera orbits, on the ground, on the move grid
    t.position = vec3(camera_.target.x, 0.0f, camera_.target.z);
    if (snap_ && snapMove_ > 0.0f) t.position = glm::round(t.position / snapMove_) * snapMove_;
  }
  if (mesh) {
    scene_.reg.emplace<MeshRenderer>(e).mesh = mesh;
    t.position.y -= assets_.mesh(mesh)->bounds.min.y; // rest on the surface, not in it
  }
  selected_ = e;
  return e;
}

Entity Editor::createItem(int kind, const vec3* at) {
  switch (kind) {
    case 0: return createEntity("Entity", nullptr, at);
    case 1: { // level-building brick: world-mapped texture + collider
      Entity e = createEntity("Block", "builtin:cube", at);
      scene_.reg.get<MeshRenderer>(e).worldTexels = true;
      scene_.reg.emplace<Collider>(e);
      return e;
    }
    case 2: return createEntity("Cube", "builtin:cube", at);
    case 3: return createEntity("Sphere", "builtin:sphere", at);
    case 4: return createEntity("Plane", "builtin:plane", at);
    case 5: {
      Entity e = createEntity("Sprite", nullptr, at);
      scene_.reg.get<Transform>(e).position.y += 0.5f; // sprites are centred on their position
      scene_.reg.emplace<SpriteRenderer>(e);
      return e;
    }
    case 6: {
      Entity e = createEntity("Camera", nullptr, at);
      scene_.reg.emplace<Camera>(e);
      return e;
    }
    case 7: {
      Entity e = createEntity("Light", nullptr, at);
      scene_.reg.emplace<Light>(e);
      return e;
    }
    default: {
      Entity e = createEntity("Lamp", nullptr, at);
      scene_.reg.emplace<Light>(e).point = true;
      scene_.reg.get<Transform>(e).position.y += 2.0f;
      return e;
    }
  }
}


bool Editor::confirmLeave() {
  if (automated_ || (!dirty_ && !paletteDirty_)) return true;
  if (playing_) setPlaying(false); // play-mode changes are temporary anyway
  if (!dirty_ && !paletteDirty_) return true;
  std::string what = dirty_ && paletteDirty_ ? scenePath_ + " and the palette" : (dirty_ ? scenePath_ : std::string("the palette"));
  std::string text = "Save changes to " + what + "?";
  const SDL_MessageBoxButtonData buttons[] = {
      {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Cancel"},
      {0, 1, "Don't Save"},
      {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 2, "Save"},
  };
  SDL_MessageBoxData box{SDL_MESSAGEBOX_WARNING, app_.window, "Unsaved changes", text.c_str(), 3, buttons, nullptr};
  int choice = 0;
  if (!SDL_ShowMessageBox(&box, &choice)) return true; // no dialog available: do not trap the user
  if (choice == 0) return false;
  if (choice == 2) {
    if (dirty_) saveScene();
    if (paletteDirty_) savePalette();
    return !dirty_ && !paletteDirty_; // a failed save keeps the editor open
  }
  return true;
}

bool Editor::isSelected(Entity e) const {
  return e != kNoEntity && (e == selected_ || std::find(extraSelection_.begin(), extraSelection_.end(), e) != extraSelection_.end());
}

void Editor::toggleSelected(Entity e) {
  if (e == selected_) { // drop the primary; the most recent extra takes over
    selected_ = extraSelection_.empty() ? kNoEntity : extraSelection_.back();
    if (!extraSelection_.empty()) extraSelection_.pop_back();
  } else if (isSelected(e)) {
    std::erase(extraSelection_, e);
  } else {
    if (selected_ != kNoEntity) extraSelection_.push_back(selected_);
    selected_ = e;
  }
  lastPrimary_ = selected_; // keep the extras
}

std::vector<Entity> Editor::selectionRoots() {
  std::vector<Entity> all;
  if (selected_ != kNoEntity) all.push_back(selected_);
  all.insert(all.end(), extraSelection_.begin(), extraSelection_.end());
  std::vector<Entity> roots;
  for (Entity e : all) {
    bool inside = false;
    for (Entity p = scene_.reg.get<Transform>(e).parent; scene_.reg.valid(p) && !inside; p = scene_.reg.get<Transform>(p).parent)
      inside = isSelected(p);
    if (!inside) roots.push_back(e);
  }
  return roots;
}

void Editor::selectAll(const std::vector<Entity>& entities) {
  selected_ = entities.empty() ? kNoEntity : entities[0];
  extraSelection_.assign(entities.size() > 1 ? entities.begin() + 1 : entities.end(), entities.end());
  lastPrimary_ = selected_;
}

void Editor::deleteSelection() {
  std::vector<Entity> roots = selectionRoots();
  if (roots.empty()) return;
  for (Entity e : roots) scene_.destroy(e);
  selectAll({});
  commit();
}

void Editor::duplicateSelection() {
  std::vector<Entity> copies;
  for (Entity e : selectionRoots()) copies.push_back(scene_.duplicate(e));
  if (copies.empty()) return;
  selectAll(copies);
  commit();
}

void Editor::copySelection() {
  std::vector<Entity> roots = selectionRoots();
  if (roots.empty()) return;
  nlohmann::json j = scene_.copyEntities(roots);
  j["ace_clipboard"] = 1; // marks clipboard text as ours
  SDL_SetClipboardText(j.dump().c_str());
  ACE_INFO("copied %zu entit%s", roots.size(), roots.size() == 1 ? "y" : "ies");
}

void Editor::paste() {
  if (playing_) return;
  char* text = SDL_GetClipboardText();
  nlohmann::json j = nlohmann::json::parse(text ? text : "", nullptr, false);
  SDL_free(text);
  if (j.is_discarded() || !j.is_object() || !j.contains("ace_clipboard")) return; // not something we copied
  std::vector<Entity> roots = scene_.pasteEntities(j);
  if (roots.empty()) return;
  selectAll(roots);
  commit();
}

Entity Editor::placePrefab(const std::string& relativePath, const vec3* point) {
  Entity root = scene_.instantiatePrefab(project_.path(relativePath));
  if (root == kNoEntity) return kNoEntity;
  // At `point` (its height added to the prefab's own), else at the point the
  // editor camera orbits around, snapped to the move grid.
  vec3 at = point ? *point : camera_.target;
  if (!point && snap_ && snapMove_ > 0.0f) at = glm::round(at / snapMove_) * snapMove_;
  vec3& p = scene_.reg.get<Transform>(root).position;
  p = vec3(at.x, p.y + (point ? at.y : 0.0f), at.z);
  selected_ = root;
  commit();
  return root;
}


void Editor::refreshAssets() {
  assetFiles_.clear();
  std::error_code ec;
  std::filesystem::path root(project_.dir);
  for (auto it = std::filesystem::recursive_directory_iterator(root, ec); !ec && it != std::filesystem::recursive_directory_iterator();
       it.increment(ec)) {
    std::string name = it->path().filename().string();
    if (!name.empty() && name[0] == '.') {
      if (it->is_directory(ec)) it.disable_recursion_pending();
      continue;
    }
    if (it->is_regular_file(ec)) assetFiles_.push_back(std::filesystem::relative(it->path(), root, ec).generic_string());
  }
  std::sort(assetFiles_.begin(), assetFiles_.end());
}

std::string Editor::modKey(const char* key) const {
  return std::string(ImGui::GetIO().ConfigMacOSXBehaviors ? "Cmd+" : "Ctrl+") + key;
}

ui::Icon Editor::entityIcon(Entity e) {
  if (scene_.reg.all_of<Camera>(e)) return Icon::Camera;
  if (const Light* l = scene_.reg.try_get<Light>(e)) return l->point ? Icon::Bulb : Icon::Sun;
  if (scene_.reg.all_of<SpriteRenderer>(e)) return Icon::Sprite;
  if (scene_.reg.all_of<MeshRenderer>(e)) return Icon::Mesh;
  if (scene_.reg.all_of<Script>(e)) return Icon::Script;
  if (scene_.reg.all_of<Collider>(e)) return Icon::Collider;
  return Icon::Empty;
}

Aabb Editor::worldBounds(Entity e) {
  Aabb box = scene_.colliderBounds(e);
  if (box.min.x <= box.max.x) return box;
  Aabb local;
  if (const MeshRenderer* m = scene_.reg.try_get<MeshRenderer>(e)) local = assets_.mesh(m->mesh)->bounds;
  else if (const SpriteRenderer* s = scene_.reg.try_get<SpriteRenderer>(e)) local = Aabb{vec3(-s->size * 0.5f, 0.0f), vec3(s->size * 0.5f, 0.0f)};
  else return box;
  const mat4& w = scene_.reg.get<Transform>(e).world;
  for (int c = 0; c < 8; c++)
    box.grow(vec3(w * vec4(c & 1 ? local.max.x : local.min.x, c & 2 ? local.max.y : local.min.y, c & 4 ? local.max.z : local.min.z, 1.0f)));
  return box;
}

bool Editor::isLocked(Entity e) const {
  for (Entity p = e; scene_.reg.valid(p); p = scene_.reg.get<Transform>(p).parent)
    if (std::find(locked_.begin(), locked_.end(), p) != locked_.end()) return true;
  return false;
}

void Editor::frameSelection() {
  if (selected_ != kNoEntity) camera_.target = vec3(scene_.reg.get<Transform>(selected_).world[3]);
}

void Editor::reloadAssets() {
  app_.device->waitIdle();
  assets_.reload();
  renderer_.clearTextureCaches();
  ui_->forgetAllTextures(); // thumbnails: reloaded textures can reuse old ids
  paletteRows_.clear();     // re-read from the file
  palettePath_.clear();
}

void Editor::openCommands() { commandsOpen_ = true; }

void Editor::buildUi() {
  // Resize the viewport texture before the UI references it this frame.
  if (wantedW_ && wantedH_ && (wantedW_ != viewportW_ || wantedH_ != viewportH_)) {
    app_.device->waitIdle();
    if (viewportTexture_) {
      ui_->forgetTexture(viewportTexture_);
      app_.device->destroy(viewportTexture_);
    }
    viewportW_ = wantedW_;
    viewportH_ = wantedH_;
    viewportTexture_ = app_.device->createTexture({viewportW_, viewportH_, rhi::Format::RGBA8_SRGB,
                                                   rhi::TextureUsage_RenderTarget | rhi::TextureUsage_Sampled, "editor viewport"});
  }
  flushExportLog();
  if (app_.time - assetsRefreshed_ > 2.0) {
    refreshAssets();
    assetsRefreshed_ = app_.time;
  }

  ImGui_ImplSDL3_NewFrame();
  if (autotest) autotestStep(); // after the backend, so injected input wins over the real mouse
  ImGui::NewFrame();
  ImGuizmo::BeginFrame();

  if (!scene_.reg.valid(selected_)) selected_ = kNoEntity;
  if (selected_ != lastPrimary_) { // a plain click, pick, undo...: the selection is just the new primary
    extraSelection_.clear();
    lastPrimary_ = selected_;
  }
  std::erase_if(extraSelection_, [&](Entity e) { return !scene_.reg.valid(e) || e == selected_; });
  std::erase_if(locked_, [&](Entity e) { return !scene_.reg.valid(e); });
  if (!focusWindow.empty()) { // --focus: show that panel
    if (focusWindow == "Render Settings" || focusWindow == "Render") rightTab_ = 1;
    else if (focusWindow == "Palette") rightTab_ = 2;
    else if (focusWindow == "Assets") drawerTab_ = 0;
    else if (focusWindow == "Console") drawerTab_ = 1;
    else if (focusWindow == "Shaders" || focusWindow == "ShaderGraph") {
      drawerTab_ = 2;
      shaders_.graph = focusWindow == "ShaderGraph";
    }
    else if (focusWindow == "Commands") openCommands();
    focusWindow.clear();
  }
  handleShortcuts();
  drawTopBar();
  drawStatusBar();
  drawViewport(); // fills the work area, behind everything else
  ImGuiViewport* vp = ImGui::GetMainViewport();
  leftEdge_ = vp->WorkPos.x;
  rightEdge_ = vp->WorkPos.x + vp->WorkSize.x;
  if (!panelsHidden_) {
    drawSceneCard();
    drawRightCard();
    drawToolRail();
    drawViewOverlay();
    drawDrawer();
  }
  drawCommandPalette();
  drawSaveAs();

  if (deleteRequest_) {
    deleteRequest_ = false;
    deleteSelection();
  }
  if (duplicateRequest_) {
    duplicateRequest_ = false;
    duplicateSelection();
  }

  if (playing_ && !paused_) {
    scripts_->update(app_.dt);
    if (!scripts_->pendingScene.empty()) { // level change during play: temporary, like every play-mode change
      std::string next = std::exchange(scripts_->pendingScene, std::string());
      if (scene_.load(project_.path(next))) {
        scripts_->restart();
        selected_ = kNoEntity;
      }
    }
  }
  if (!scene_.reg.valid(selected_)) selected_ = kNoEntity; // a script may have destroyed it
  scene_.updateTransforms();

  static std::string lastTitle;
  std::string title = project_.name + " - " + scenePath_ + (dirty_ ? " *" : "") + " - AceEngine";
  if (title != lastTitle) SDL_SetWindowTitle(app_.window, (lastTitle = title).c_str());
}

void Editor::render(rhi::CommandList& cmd, rhi::TextureHandle target) {
  ImGui::Render();
  renderer_.beginFrame(app_.time);
  if (viewportTexture_) {
    CameraView view = camera_.view();
    if (playing_) Renderer::findCamera(scene_, view); // falls back to the editor camera
    std::span<const TextDraw> texts;
    if (playing_) texts = scripts_->texts;
    renderer_.render(cmd, scene_, assets_, view, viewportTexture_, rhi::Format::RGBA8_SRGB, viewportW_, viewportH_, texts);
    if (playing_) scripts_->gameSize = renderer_.gameSize();
  }
  rhi::RenderPassDesc pass;
  pass.name = "editor ui";
  pass.color[0].texture = target;
  pass.color[0].clear[0] = pass.color[0].clear[1] = pass.color[0].clear[2] = 0.02f;
  cmd.beginRenderPass(pass);
  ui_->render(cmd, ImGui::GetDrawData());
  cmd.endRenderPass();
}

void Editor::handleShortcuts() {
  ImGuiIO& io = ImGui::GetIO();
  if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_K) || ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_P)) openCommands();
  if (io.WantTextInput) return;
  if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_S)) saveScene();
  if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_Z)) redo();
  else if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_Z)) undo();
  if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_J)) toggleDrawer(drawerTab_, lastDrawerTab_, drawerTab_ >= 0 ? drawerTab_ : lastDrawerTab_);
  if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_Backslash)) panelsHidden_ = !panelsHidden_;
  if (ImGui::IsKeyPressed(ImGuiKey_F5)) setPlaying(!playing_);
  if (ImGui::IsKeyPressed(ImGuiKey_F6) && playing_) paused_ = !paused_;
  if (playing_) return; // the keys below belong to the game while it runs
  if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_V)) paste();
  if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_A)) selectAll(orderedEntities(scene_));
  if (selected_ != kNoEntity) {
    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_D)) duplicateRequest_ = true;
    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_C)) copySelection();
    if (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_Backspace)) deleteRequest_ = true;
    if (ImGui::IsKeyPressed(ImGuiKey_F)) frameSelection();
    if (ImGui::IsKeyPressed(ImGuiKey_F2)) {
      renaming_ = selected_;
      renameText_ = scene_.reg.get<Name>(selected_).value;
    }
  }
  if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
    if (buildMode_) buildMode_ = false;
    else selectAll({});
  }
  if (!ImGui::IsMouseDown(ImGuiMouseButton_Right) && !io.KeyCtrl) {
    int op = ImGui::IsKeyPressed(ImGuiKey_Q) ? -1 : ImGui::IsKeyPressed(ImGuiKey_W) ? 0 : ImGui::IsKeyPressed(ImGuiKey_E) ? 1 : ImGui::IsKeyPressed(ImGuiKey_R) ? 2 : -2;
    if (op != -2) {
      gizmoOp_ = op;
      buildMode_ = false;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_B)) buildMode_ = !buildMode_;
  }
}

} // namespace ace
