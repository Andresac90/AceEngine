// --autotest: drives the editor like a user and checks it reacted.
#include "widgets.h"

namespace ace {

using json = nlohmann::json;
using namespace editor_ui; // widgets.h: cards, chips, col (colors), Icon

// ---------------------------------------------------------------- autotest

// Drives the editor like a user would (--autotest). Each step runs a few frames
// after the previous one so ImGui has processed the input. Run it on a copy of
// the demo project: it saves the scene.
void Editor::testRect(const std::string& id) {
  if (autotest) testRects_[id] = {ImGui::GetItemRectMin(), ImGui::GetItemRectMax()};
}

void Editor::autotestStep() {
  static const int kFramesPerStep = 4;
  static vec3 before;
  static f32 yawBefore, zoomBefore;
  static size_t undoBefore;
  static ImVec2 grab, dragDir, mouse(-1, -1);
  ImGuiIO& io = ImGui::GetIO();
  // Re-assert the scripted pointer every frame: when the window has focus the
  // SDL backend reports the real mouse position each frame.
  if (mouse.x >= 0) io.AddMousePosEvent(mouse.x, mouse.y);
  auto moveTo = [&](f32 x, f32 y) {
    mouse = ImVec2(x, y);
    io.AddMousePosEvent(x, y);
  };
  int frame = autotestFrame_++;
  if (autotestResult_ != 0 || frame % kFramesPerStep != 0) return;
  int step = frame / kFramesPerStep - 3; // let the layout settle first
  if (step < 0) return;

  auto expect = [&](bool ok, const char* what) {
    if (ok || autotestResult_ != 0) return;
    ACE_ERROR("autotest FAILED at step %d: %s", step, what);
    autotestResult_ = -1;
  };
  auto center = [&] { return ImVec2(viewPos_.x + viewSize_.x * 0.5f, viewPos_.y + viewSize_.y * 0.5f); };
  auto toScreen = [&](vec3 world) {
    CameraView cv = camera_.view();
    vec4 clip = cv.camera.projection(viewSize_.x / viewSize_.y) * glm::inverse(cv.world) * vec4(world, 1.0f);
    return ImVec2(viewPos_.x + (clip.x / clip.w * 0.5f + 0.5f) * viewSize_.x, viewPos_.y + (0.5f - clip.y / clip.w * 0.5f) * viewSize_.y);
  };
  auto key = [&](ImGuiKey k, bool ctrl = false, bool shift = false) { // press + release; ImGui spreads them over frames
    // On macOS ImGui maps the physical Cmd key to "Ctrl" as events are added, so
    // send what a real keyboard would: Cmd there, Ctrl elsewhere.
    ImGuiKey mod = io.ConfigMacOSXBehaviors ? ImGuiMod_Super : ImGuiMod_Ctrl;
    if (ctrl) io.AddKeyEvent(mod, true);
    if (shift) io.AddKeyEvent(ImGuiMod_Shift, true);
    io.AddKeyEvent(k, true);
    io.AddKeyEvent(k, false);
    if (shift) io.AddKeyEvent(ImGuiMod_Shift, false);
    if (ctrl) io.AddKeyEvent(mod, false);
  };
  auto positionOf = [&](const char* name) {
    Entity e = scene_.find(name);
    return e == kNoEntity ? vec3(1e9f) : scene_.reg.get<Transform>(e).position;
  };
  Entity player = scene_.find("Player");
  auto rectCenter = [&](const char* id) { // a widget recorded by testRect
    auto it = testRects_.find(id);
    expect(it != testRects_.end(), id);
    return it == testRects_.end() ? ImVec2(0, 0) : ImVec2((it->second.min.x + it->second.max.x) * 0.5f, (it->second.min.y + it->second.max.y) * 0.5f);
  };

  switch (step) {
    // --- camera: orbit with a right-drag, zoom with the wheel
    case 0:
      expect(player != kNoEntity && scene_.find("Orb") != kNoEntity && viewSize_.x > 100, "needs the demo scene and a visible viewport");
      yawBefore = camera_.yaw;
      zoomBefore = camera_.orthoSize;
      moveTo(center().x, center().y);
      break;
    case 1: io.AddMouseButtonEvent(ImGuiMouseButton_Right, true); break;
    case 2: moveTo(center().x + 60, center().y); break;
    case 3: moveTo(center().x + 120, center().y); break;
    case 4: io.AddMouseButtonEvent(ImGuiMouseButton_Right, false); break;
    case 5:
      expect(fabsf(camera_.yaw - yawBefore) > 5.0f, "right-drag should orbit the camera");
      camera_.yaw = yawBefore;
      io.AddMouseWheelEvent(0.0f, 2.0f);
      break;
    case 6: expect(camera_.orthoSize < zoomBefore, "mouse wheel should zoom in"); break;
    // --- selection: click an entity in the viewport
    case 7: {
      selected_ = kNoEntity;
      ImVec2 p = toScreen(vec3(scene_.reg.get<Transform>(player).world[3]));
      moveTo(p.x, p.y);
      break;
    }
    case 8:
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
      break;
    case 9: expect(selected_ == player, "clicking the Player in the viewport should select it"); break;
    // --- gizmo: drag the X axis handle, expect one undo step, then undo/redo
    case 10: {
      before = positionOf("Player");
      undoBefore = undoStack_.size();
      vec3 origin = vec3(scene_.reg.get<Transform>(player).world[3]);
      ImVec2 a = toScreen(origin), b = toScreen(origin + vec3(1, 0, 0));
      f32 len = sqrtf((b.x - a.x) * (b.x - a.x) + (b.y - a.y) * (b.y - a.y));
      dragDir = ImVec2((b.x - a.x) / len, (b.y - a.y) / len);
      grab = ImVec2(a.x + dragDir.x * 45.0f, a.y + dragDir.y * 45.0f); // on the axis, clear of the centre handle
      moveTo(grab.x, grab.y);
      break;
    }
    case 11: io.AddMouseButtonEvent(ImGuiMouseButton_Left, true); break;
    case 12: moveTo(grab.x + dragDir.x * 30.0f, grab.y + dragDir.y * 30.0f); break;
    case 13: moveTo(grab.x + dragDir.x * 60.0f, grab.y + dragDir.y * 60.0f); break;
    case 14: io.AddMouseButtonEvent(ImGuiMouseButton_Left, false); break;
    case 15: {
      vec3 now = positionOf("Player");
      expect(now.x > before.x + 0.2f, "dragging the gizmo X handle should move the entity along +X");
      expect(fabsf(now.y - before.y) < 1e-3f && fabsf(now.z - before.z) < 1e-3f, "an X-axis drag must not change Y or Z");
      expect(undoStack_.size() == undoBefore + 1, "one gizmo drag should record exactly one undo step");
      expect(dirty_, "an edit should mark the scene as modified");
      moveTo(viewPos_.x + 5, viewPos_.y + 5);
      key(ImGuiKey_Z, true);
      break;
    }
    case 16:
      expect(glm::distance(positionOf("Player"), before) < 1e-4f, "Ctrl+Z should undo the move");
      key(ImGuiKey_Z, true, true);
      break;
    case 17:
      expect(positionOf("Player").x > before.x + 0.2f, "Ctrl+Shift+Z should redo the move");
      expect(selected_ != kNoEntity && selected_ == scene_.find("Player"), "selection should survive undo/redo");
      key(ImGuiKey_D, true);
      break;
    // --- duplicate, delete, undo the delete
    case 18:
      expect(scene_.find("Player copy") != kNoEntity && selected_ == scene_.find("Player copy"), "Ctrl+D should duplicate and select the copy");
      key(ImGuiKey_Delete);
      break;
    case 19:
      expect(scene_.find("Player copy") == kNoEntity, "Delete should remove the selected entity");
      key(ImGuiKey_Z, true);
      break;
    case 20:
      expect(scene_.find("Player copy") != kNoEntity, "Ctrl+Z should bring the deleted entity back");
      key(ImGuiKey_S, true);
      break;
    // --- save, then play/stop must restore the edited scene exactly
    case 21: {
      expect(!dirty_, "Ctrl+S should save and clear the modified flag");
      Scene onDisk;
      expect(onDisk.load(project_.path(scenePath_)) && onDisk.find("Player copy") != kNoEntity, "the saved file should contain the edits");
      before = positionOf("Orb");
      key(ImGuiKey_F5);
      break;
    }
    case 22: break; // let the scripts run a few frames
    case 23:
      expect(playing_, "F5 should start play mode");
      expect(glm::distance(positionOf("Orb"), before) > 1e-4f, "the Orb's script should move it while playing");
      key(ImGuiKey_F5);
      break;
    case 24:
      expect(!playing_, "F5 should stop play mode");
      expect(glm::distance(positionOf("Orb"), before) < 1e-5f, "stopping should restore the scene");
      // --- build mode: click open ground to place a block, shift-click to remove it
      buildMode_ = true;
      brushSize_ = vec3(1.0f);
      before = vec3(-4.0f, 0.0f, 4.0f); // inside the cell whose centre is (-3.5, 0.5, 4.5)
      {
        ImVec2 p = toScreen(before + vec3(0.5f, 0.0f, 0.5f));
        moveTo(p.x, p.y);
      }
      break;
    case 25:
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
      break;
    case 26: {
      Entity block = scene_.find("Block");
      expect(block != kNoEntity, "clicking the ground in build mode should create a Block");
      if (block != kNoEntity) {
        expect(glm::distance(vec3(scene_.reg.get<Transform>(block).world[3]), vec3(-3.5f, 0.5f, 4.5f)) < 1e-3f,
               "the block should sit on the ground, centred in its grid cell");
        expect(scene_.reg.all_of<Collider>(block) && scene_.reg.get<MeshRenderer>(block).worldTexels, "blocks are solid and world-mapped");
        ImVec2 p = toScreen(vec3(-3.5f, 1.0f, 4.5f)); // top face of the new block
        moveTo(p.x, p.y);
      }
      io.AddKeyEvent(ImGuiMod_Shift, true);
      break;
    }
    case 27:
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
      break;
    case 28:
      io.AddKeyEvent(ImGuiMod_Shift, false);
      expect(scene_.find("Block") == kNoEntity, "shift-click should remove the block");
      expect(scene_.find("Ground") != kNoEntity, "erasing must never remove non-block entities");
      buildMode_ = false;
      // --- prefabs: save the Tower (with its roof child) and place a copy
      {
        std::error_code ec;
        std::filesystem::create_directories(project_.path("prefabs"), ec);
        expect(scene_.savePrefab(scene_.find("Tower"), project_.path("prefabs/Tower.prefab.json")), "saving a prefab should work");
        size_t before = scene_.reg.view<Name>().size();
        Entity copy = placePrefab("prefabs/Tower.prefab.json");
        expect(copy != kNoEntity && selected_ == copy && scene_.children(copy).size() == 1, "placing a prefab copies the whole subtree and selects it");
        expect(scene_.reg.view<Name>().size() == before + 2, "a two-entity prefab adds two entities");
        undo();
        expect(scene_.reg.view<Name>().size() == before, "placing a prefab is one undo step");
      }
      // --- multi-select: Player is primary, Shift+click the Rock in the viewport
      selected_ = scene_.find("Player");
      lastPrimary_ = selected_;
      extraSelection_.clear();
      {
        ImVec2 p = toScreen(vec3(scene_.reg.get<Transform>(scene_.find("Rock")).world[3]));
        moveTo(p.x, p.y);
      }
      io.AddKeyEvent(ImGuiMod_Shift, true);
      break;
    case 29:
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
      break;
    case 30: {
      io.AddKeyEvent(ImGuiMod_Shift, false);
      expect(isSelected(scene_.find("Player")) && isSelected(scene_.find("Rock")) && extraSelection_.size() == 1,
             "Shift+click should add the Rock to the selection");
      char* saved = SDL_GetClipboardText(); // the test must not clobber the user's clipboard
      savedClipboard_ = saved ? saved : "";
      SDL_free(saved);
      entityCountBefore_ = scene_.reg.view<Name>().size();
      moveTo(viewPos_.x + 5, viewPos_.y + 5);
      key(ImGuiKey_C, true);
      break;
    }
    case 31: key(ImGuiKey_V, true); break;
    case 32: {
      size_t players = 0;
      for (auto [e, n] : scene_.reg.view<Name>().each()) players += n.value == "Player";
      expect(scene_.reg.view<Name>().size() == entityCountBefore_ + 2 && players == 2, "Ctrl+C, Ctrl+V should paste both entities");
      expect(extraSelection_.size() == 1 && scene_.reg.get<Name>(selected_).value != "", "the pasted entities become the selection");
      SDL_SetClipboardText(savedClipboard_.c_str());
      key(ImGuiKey_Delete);
      break;
    }
    case 33: {
      expect(scene_.reg.view<Name>().size() == entityCountBefore_, "Delete removes every selected entity");
      // Drag the gizmo with Player + Rock selected: both move by the same amount.
      selectAll({scene_.find("Player"), scene_.find("Rock")});
      before = positionOf("Player");
      groupBefore_ = positionOf("Rock");
      vec3 origin = vec3(scene_.reg.get<Transform>(scene_.find("Player")).world[3]);
      ImVec2 a = toScreen(origin), b = toScreen(origin + vec3(1, 0, 0));
      f32 len = sqrtf((b.x - a.x) * (b.x - a.x) + (b.y - a.y) * (b.y - a.y));
      dragDir = ImVec2((b.x - a.x) / len, (b.y - a.y) / len);
      grab = ImVec2(a.x + dragDir.x * 45.0f, a.y + dragDir.y * 45.0f);
      moveTo(grab.x, grab.y);
      break;
    }
    case 34: io.AddMouseButtonEvent(ImGuiMouseButton_Left, true); break;
    case 35: moveTo(grab.x + dragDir.x * 30.0f, grab.y + dragDir.y * 30.0f); break;
    case 36: moveTo(grab.x + dragDir.x * 60.0f, grab.y + dragDir.y * 60.0f); break;
    case 37: io.AddMouseButtonEvent(ImGuiMouseButton_Left, false); break;
    case 38: {
      vec3 movedA = positionOf("Player") - before, movedB = positionOf("Rock") - groupBefore_;
      expect(movedA.x > 0.2f && glm::distance(movedA, movedB) < 1e-3f, "a gizmo drag moves every selected entity by the same amount");
      // --- palette: create one, edit a color (GPU texture updates live), save to disk
      {
        expect(scene_.settings.palette.empty(), "the test scene starts without a palette");
        createPalette();
        expect(!scene_.settings.palette.empty() && paletteRows_.size() == 4 && paletteRows_[0].size() == 5, "Create palette makes 4 ramps of 5");
        paletteRows_[2][1] = vec4(1.0f, 0.0f, 0.0f, 1.0f);
        paletteRows_[3].push_back(vec4(0.0f, 0.0f, 1.0f, 1.0f)); // makes the image 6 wide: new GPU texture
        applyPalette();
        const Texture* t = assets_.texture(scene_.settings.palette);
        expect(t->width == 6 && t->pixels[(2 * 6 + 1) * 4] == 255 && t->pixels[(2 * 6 + 1) * 4 + 1] == 0, "edits reach the texture");
        expect(t->pixels[(0 * 6 + 5) * 4 + 3] == 0, "shorter ramps are padded with transparent texels");
        expect(savePalette(), "Save writes the palette");
        std::string path = scene_.settings.palette;
        assets_.reload();
        renderer_.clearTextureCaches();
        loadPalette();
        expect(paletteRows_.size() == 4 && paletteRows_[3].size() == 6 && paletteRows_[2][1].r > 0.99f, "the saved file reads back with the edits");
        std::filesystem::remove(project_.path(path));
      }
      break;
    }
    case 39: { // --- light icons: lights have no mesh, but their icon selects them
      // Click on the Sun's icon (placed at its position on screen).
      Entity sun = scene_.find("Sun");
      selected_ = kNoEntity;
      ImVec2 p = toScreen(vec3(scene_.reg.get<Transform>(sun).world[3]));
      moveTo(p.x, p.y);
      break;
    }
    case 40:
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
      break;
    case 41:
      expect(selected_ == scene_.find("Sun"), "clicking a light's icon in the viewport selects it");
      // --- New script: creates scripts/<name>.lua from the template (never overwrites)
      {
        std::string path = newScriptPath("Orb");
        expect(path == "scripts/orb.lua", "script names come from the entity name");
        expect(writeScriptTemplate(path, "Orb"), "the template is written");
        std::string text;
        expect(readTextFile(project_.path(path), text) && text.find("function Script:update(dt)") != std::string::npos, "the template has update()");
        expect(writeScriptTemplate(path, "Other") && readTextFile(project_.path(path), text) && text.rfind("-- Orb:", 0) == 0,
               "an existing script is never overwritten");
        expect(newScriptPath("Orb") == "scripts/orb_2.lua", "a taken name gets a number");
        std::filesystem::remove(project_.path(path));
      }
      // --- path tracing: switching it off and on again must restart the image
      // (regression: it kept averaging onto whatever the other mode drew).
      selected_ = kNoEntity;
      scene_.settings.pathTraced = true;
      break;
    case 42: // four path-traced frames have been drawn since the switch
      app_.device->waitIdle();
      expect(app_.device->readTexture(viewportTexture_, pathTraceFirst_), "can read the viewport back");
      scene_.settings.pathTraced = false;
      break;
    case 43: scene_.settings.pathTraced = true; break;
    case 44: {
      std::vector<u8> again;
      app_.device->waitIdle();
      expect(app_.device->readTexture(viewportTexture_, again), "can read the viewport back");
      size_t differing = 0;
      for (size_t k = 0; k < again.size() && k < pathTraceFirst_.size(); k++) differing += again[k] != pathTraceFirst_[k];
      expect(again.size() == pathTraceFirst_.size() && differing == 0,
             "re-enabling path tracing gives the same image as the first time (the accumulation restarted)");
      scene_.settings.pathTraced = false;
      // --- pan: middle-drag moves the orbit target, not the angles
      panTargetBefore_ = camera_.target;
      yawBefore = camera_.yaw;
      moveTo(center().x, center().y);
      break;
    }
    case 45: io.AddMouseButtonEvent(ImGuiMouseButton_Middle, true); break;
    case 46: moveTo(center().x + 80, center().y + 40); break;
    case 47: moveTo(center().x + 160, center().y + 80); break;
    case 48: io.AddMouseButtonEvent(ImGuiMouseButton_Middle, false); break;
    case 49:
      expect(glm::distance(camera_.target, panTargetBefore_) > 0.1f, "middle-drag should pan the camera");
      expect(camera_.yaw == yawBefore, "panning must not orbit");
      camera_.target = panTargetBefore_;
      drawerTab_ = 0; // the asset drawer, showing assets/, for the drag at step 59
      assetFolder_ = "assets";
      // --- hierarchy drag and drop: Rock onto Tower makes it a child...
      moveTo(rectCenter("node:Rock").x, rectCenter("node:Rock").y);
      break;
    case 50: io.AddMouseButtonEvent(ImGuiMouseButton_Left, true); break;
    case 51: moveTo(mouse.x, mouse.y + 20); break; // past the drag threshold
    case 52: moveTo(rectCenter("node:Tower").x, rectCenter("node:Tower").y); break;
    case 53: io.AddMouseButtonEvent(ImGuiMouseButton_Left, false); break;
    case 54: {
      std::vector<Entity> kids = scene_.children(scene_.find("Tower"));
      expect(std::find(kids.begin(), kids.end(), scene_.find("Rock")) != kids.end(), "dropping Rock on Tower in the Hierarchy re-parents it");
      // ...and dropping it on the empty area below makes it a root again.
      moveTo(rectCenter("node:Rock").x, rectCenter("node:Rock").y);
      break;
    }
    case 55: io.AddMouseButtonEvent(ImGuiMouseButton_Left, true); break;
    case 56: moveTo(mouse.x, mouse.y + 20); break;
    case 57: moveTo(rectCenter("hierarchy:blank").x, rectCenter("hierarchy:blank").y); break;
    case 58: io.AddMouseButtonEvent(ImGuiMouseButton_Left, false); break;
    case 59: {
      std::vector<Entity> roots = scene_.children(kNoEntity);
      expect(std::find(roots.begin(), roots.end(), scene_.find("Rock")) != roots.end(), "dropping on empty Hierarchy space un-parents");
      // --- drag an asset onto the selected entity's texture field
      selectAll({scene_.find("Rock")});
      moveTo(rectCenter("asset:assets/dirt.png").x, rectCenter("asset:assets/dirt.png").y);
      break;
    }
    case 60: io.AddMouseButtonEvent(ImGuiMouseButton_Left, true); break;
    case 61: moveTo(mouse.x + 20, mouse.y); break;
    case 62: moveTo(rectCenter("field:texture").x, rectCenter("field:texture").y); break;
    case 63: io.AddMouseButtonEvent(ImGuiMouseButton_Left, false); break;
    case 64:
      expect(scene_.reg.get<MeshRenderer>(scene_.find("Rock")).texture == "assets/dirt.png", "dropping an asset on a texture field assigns it");
      // --- type a new name into the Name field
      moveTo(rectCenter("field:Name").x, rectCenter("field:Name").y);
      break;
    case 65:
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
      break;
    case 66: key(ImGuiKey_A, true); break; // select the old name
    case 67:
      for (char c : std::string("Boulder")) io.AddInputCharacter((unsigned)c);
      break;
    case 68: key(ImGuiKey_Enter); break;
    case 69:
      expect(scene_.find("Boulder") != kNoEntity && scene_.find("Rock") == kNoEntity, "typing in the Name field renames the entity");
      // --- menus: Entity > Cube
      moveTo(rectCenter("menu:Create").x, rectCenter("menu:Create").y);
      break;
    case 70:
    case 72:
    case 75:
    case 77:
    case 80:
    case 83:
    case 85:
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
      break;
    case 71: moveTo(rectCenter("item:Cube").x, rectCenter("item:Cube").y); break;
    case 73:
      expect(scene_.find("Cube") != kNoEntity, "Entity > Cube creates a cube");
      // --- File > Save Scene As..., typing a new path
      moveTo(rectCenter("menu:File").x, rectCenter("menu:File").y);
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
      break;
    case 74: moveTo(rectCenter("item:Save Scene As...").x, rectCenter("item:Save Scene As...").y); break;
    case 76: moveTo(rectCenter("saveas:path").x, rectCenter("saveas:path").y); break;
    case 78: key(ImGuiKey_A, true); break;
    case 79:
      for (char c : std::string("scenes/autotest_copy")) io.AddInputCharacter((unsigned)c);
      moveTo(rectCenter("saveas:save").x, rectCenter("saveas:save").y);
      break;
    case 81: {
      Scene saved;
      expect(scenePath_ == "scenes/autotest_copy.scene.json" && saved.load(project_.path(scenePath_)) && saved.find("Boulder") != kNoEntity,
             "Save Scene As writes the typed path (with .scene.json added) and switches to it");
      // --- File > New Scene
      moveTo(rectCenter("menu:File").x, rectCenter("menu:File").y);
      break;
    }
    case 82: break;
    case 84: moveTo(rectCenter("item:New Scene").x, rectCenter("item:New Scene").y); break;
    case 86: {
      expect(scenePath_.rfind("scenes/untitled_", 0) == 0 && scene_.reg.view<Name>().size() == 2 && scene_.find("Camera") != kNoEntity &&
                 scene_.find("Sun") != kNoEntity,
             "File > New Scene starts an unsaved scene with a camera and a sun");
      // --- command palette: Cmd/Ctrl+K, type, Enter runs the best match
      key(ImGuiKey_K, true);
      break;
    }
    case 87:
      for (char c : std::string("create cube")) io.AddInputCharacter((unsigned)c);
      break;
    case 88: key(ImGuiKey_Enter); break;
    case 89: {
      Entity cube = scene_.find("Cube");
      expect(cube != kNoEntity && selected_ == cube, "the command palette runs 'Create Cube'");
      expect(cube != kNoEntity && fabsf(scene_.reg.get<Transform>(cube).position.y - 0.5f) < 1e-4f, "new meshes rest on the ground");
      // --- drag a texture from the asset drawer onto the cube in the viewport
      moveTo(rectCenter("asset:assets/dirt.png").x, rectCenter("asset:assets/dirt.png").y);
      break;
    }
    case 90: io.AddMouseButtonEvent(ImGuiMouseButton_Left, true); break;
    case 91: moveTo(mouse.x, mouse.y - 20); break;
    case 92: {
      ImVec2 p = toScreen(vec3(scene_.reg.get<Transform>(scene_.find("Cube")).world[3]));
      moveTo(p.x, p.y);
      break;
    }
    case 93: io.AddMouseButtonEvent(ImGuiMouseButton_Left, false); break;
    case 94: {
      Entity cube = scene_.find("Cube");
      expect(cube != kNoEntity && scene_.reg.get<MeshRenderer>(cube).texture == "assets/dirt.png", "dropping a texture on an entity in the viewport applies it");
      // --- a locked entity is not picked by viewport clicks
      locked_ = {cube};
      selected_ = kNoEntity;
      break; // the mouse is still over the cube
    }
    case 95:
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
      break;
    case 96:
      expect(selected_ == kNoEntity, "clicking a locked entity in the viewport selects nothing");
      locked_.clear();
      // --- identical siblings fold into one Scene row; clicking it selects them all
      for (int i = 0; i < 3; i++) createEntity("Tree", "builtin:cube");
      commit();
      selectAll({});
      break;
    case 97: moveTo(rectCenter("group:Tree").x, rectCenter("group:Tree").y); break;
    case 98:
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
      break;
    case 99: {
      size_t trees = 0;
      for (auto [e, n] : scene_.reg.view<Name>().each()) trees += n.value == "Tree" && isSelected(e);
      expect(trees == 3, "clicking a folded group selects every entity in it");
      // --- Scene search: type, then click the match
      moveTo(rectCenter("hierarchy:search").x, rectCenter("hierarchy:search").y);
      break;
    }
    case 100:
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
      break;
    case 101:
      for (char c : std::string("sun")) io.AddInputCharacter((unsigned)c);
      break;
    case 102: moveTo(rectCenter("found:Sun").x, rectCenter("found:Sun").y); break;
    case 103:
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
      break;
    case 104:
      expect(selected_ == scene_.find("Sun"), "clicking a search result selects it");
      hierarchyFilter_.clear();
      moveTo(center().x, center().y);
      key(ImGuiKey_Backslash, true);
      break;
    case 105:
      expect(panelsHidden_, "Cmd/Ctrl+\\ hides the panels");
      key(ImGuiKey_Backslash, true);
      break;
    case 106:
      expect(!panelsHidden_, "and shows them again");
      if (autotestResult_ == 0) {
        ACE_INFO("autotest passed");
        autotestResult_ = 1;
      }
      break;
    default: break;
  }
}

} // namespace ace
