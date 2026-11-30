// Viewport: picking and raycasts, build mode, asset drops, tool rail, gizmo.
#include "widgets.h"
#include <ImGuizmo.h>

namespace ace {

using json = nlohmann::json;
using namespace editor_ui; // widgets.h: cards, chips, col (colors), Icon

// ---------------------------------------------------------------- viewport

void Editor::viewRay(vec2 uv, vec3& origin, vec3& end) {
  CameraView cv = camera_.view();
  mat4 invViewProj = glm::inverse(cv.camera.projection((f32)viewportW_ / (f32)viewportH_) * glm::inverse(cv.world));
  vec2 ndc{uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f};
  vec4 nearP = invViewProj * vec4(ndc, 0.0f, 1.0f), farP = invViewProj * vec4(ndc, 1.0f, 1.0f);
  origin = vec3(nearP) / nearP.w;
  end = vec3(farP) / farP.w;
}

bool Editor::raycast(vec2 uv, Entity& entity, vec3& point, vec3& normal, bool forPicking) {
  vec3 origin, end;
  viewRay(uv, origin, end);
  entity = kNoEntity;
  f32 bestT = 2.0f; // t is in 0..1 along origin->end
  // Tests against mesh bounds, not triangles.
  // shortcut: exact for boxes and planes (what levels are built from); loose for
  // spheres and imported models. Trace triangles if picking them feels sloppy.
  auto test = [&](Entity e, const mat4& world, Aabb box) {
    if (forPicking && isLocked(e)) return;
    mat4 inv = glm::inverse(world);
    vec3 o = vec3(inv * vec4(origin, 1.0f)), d = vec3(inv * vec4(end, 1.0f)) - o;
    vec3 pad = glm::max(vec3(0.02f) - (box.max - box.min), vec3(0.0f)) * 0.5f; // give flat meshes some thickness
    f32 t0 = 0.0f, t1 = 1.0f;
    int entryAxis = 1;
    for (int a = 0; a < 3; a++) {
      f32 lo = (box.min[a] - pad[a] - o[a]) / d[a], hi = (box.max[a] + pad[a] - o[a]) / d[a];
      if (lo > hi) std::swap(lo, hi);
      if (lo > t0) {
        t0 = lo;
        entryAxis = a;
      }
      t1 = std::min(t1, hi);
    }
    if (t0 > t1 || t0 >= bestT) return;
    bestT = t0;
    entity = e;
    vec3 local(0.0f);
    local[entryAxis] = d[entryAxis] > 0.0f ? -1.0f : 1.0f; // the face the ray entered through
    normal = glm::normalize(glm::transpose(mat3(inv)) * local);
    point = origin + (end - origin) * t0;
  };
  for (auto [e, t, m] : scene_.reg.view<Transform, MeshRenderer>().each()) test(e, t.world, assets_.mesh(m.mesh)->bounds);
  for (auto [e, t, s] : scene_.reg.view<Transform, SpriteRenderer>().each())
    test(e, t.world, Aabb{vec3(-s.size * 0.5f, 0.0f), vec3(s.size * 0.5f, 0.0f)});
  return entity != kNoEntity;
}

Entity Editor::pick(vec2 uv) {
  Entity e;
  vec3 point, normal;
  raycast(uv, e, point, normal, true);
  return e;
}

// Centre of the block a click at `uv` would create: against the clicked face,
// aligned to a grid whose cell is the brush size.
bool Editor::blockPlacement(vec2 uv, vec3& center) {
  Entity hit;
  vec3 point, normal;
  if (!raycast(uv, hit, point, normal)) return false;
  vec3 size = glm::max(brushSize_, vec3(0.0625f));
  vec3 a = glm::abs(normal);
  int axis = a.x > a.y ? (a.x > a.z ? 0 : 2) : (a.y > a.z ? 1 : 2);
  for (int i = 0; i < 3; i++) {
    if (i == axis) {
      f32 face = point[i] + (normal[i] > 0.0f ? 0.0f : -size[i]); // low side of the new block
      center[i] = roundf(face / size[i]) * size[i] + size[i] * 0.5f;
    } else {
      center[i] = floorf(point[i] / size[i] + 1e-4f) * size[i] + size[i] * 0.5f;
    }
  }
  return true;
}

void Editor::buildModeClick(vec2 uv, bool erase, ImVec2, ImVec2) {
  if (erase) {
    Entity hit;
    vec3 point, normal;
    // Only blocks made by this tool can be erased with it, so a stray click
    // cannot delete the ground or hand-placed entities.
    if (raycast(uv, hit, point, normal) && scene_.reg.get<Name>(hit).value == "Block") {
      scene_.destroy(hit);
      commit();
    }
    return;
  }
  vec3 center;
  if (!blockPlacement(uv, center)) return;
  Entity root = scene_.find("Blocks");
  if (root == kNoEntity) root = scene_.create("Blocks");
  Entity e = scene_.create("Block", root);
  Transform& t = scene_.reg.get<Transform>(e);
  t.position = center - vec3(scene_.reg.get<Transform>(root).world[3]);
  t.scale = glm::max(brushSize_, vec3(0.0625f));
  MeshRenderer& m = scene_.reg.emplace<MeshRenderer>(e);
  m.texture = brushTexture_;
  m.worldTexels = true;
  scene_.reg.emplace<Collider>(e);
  commit();
}

void Editor::dropAsset(const std::string& f, Entity hit, vec3 point) {
  AssetKind kind = assetKind(f);
  if (kind == AssetKind::Scene) {
    openScene(f);
    return;
  }
  if (playing_) return;
  vec3 at = point;
  if (snap_ && snapMove_ > 0.0f) {
    at.x = roundf(at.x / snapMove_) * snapMove_;
    at.z = roundf(at.z / snapMove_) * snapMove_;
  }
  if (kind == AssetKind::Prefab) {
    placePrefab(f, &at);
  } else if (kind == AssetKind::Mesh) {
    createEntity(stem(f).c_str(), f.c_str(), &at);
    commit();
  } else if (kind == AssetKind::Image) { // a texture for what is under the cursor, or a new sprite
    if (MeshRenderer* m = hit == kNoEntity ? nullptr : scene_.reg.try_get<MeshRenderer>(hit)) m->texture = f;
    else if (SpriteRenderer* s = hit == kNoEntity ? nullptr : scene_.reg.try_get<SpriteRenderer>(hit)) s->texture = f;
    else {
      at.y += 0.5f; // sprites are centred on their position
      hit = createEntity(stem(f).c_str(), nullptr, &at);
      scene_.reg.emplace<SpriteRenderer>(hit).texture = f;
    }
    selected_ = hit;
    commit();
  } else if (kind == AssetKind::Script && hit != kNoEntity) {
    scene_.reg.emplace_or_replace<Script>(hit).path = f;
    selected_ = hit;
    commit();
  }
}

void Editor::drawToolRail() {
  ImGuiViewport* vp = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(ImVec2(leftEdge_ + kGap, vp->WorkPos.y + kGap));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(4, 4));
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 2));
  ImGui::Begin("##tools", nullptr, kFloatFlags);
  ImGui::PopStyleVar(2);
  cardBackground();
  ImGui::BeginDisabled(playing_);
  struct Tool {
    Icon icon;
    int op;
    const char* tip;
  };
  static const Tool tools[] = {{Icon::Select, -1, "Select (Q)"}, {Icon::Move, 0, "Move (W)"}, {Icon::Rotate, 1, "Rotate (E)"}, {Icon::Scale, 2, "Scale (R)"}};
  for (const Tool& t : tools)
    if (ui::iconButton(t.tip, t.icon, !buildMode_ && gizmoOp_ == t.op, t.tip, 32)) {
      gizmoOp_ = t.op;
      buildMode_ = false;
    }
  ImGui::Dummy(ImVec2(32, 4));
  if (ui::iconButton("##build", Icon::Build, buildMode_, "Build (B): click a surface to add a block, Shift+click to remove one", 32)) buildMode_ = !buildMode_;
  std::string snapTip = "Snap moves to " + std::to_string(snapMove_).substr(0, 6) + " units, rotations to 15 degrees, scale to 0.25. Right-click to change the step.";
  if (ui::iconButton("##snap", Icon::Snap, snap_, snapTip.c_str(), 32)) snap_ = !snap_;
  if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) ImGui::OpenPopup("snap");
  if (ImGui::BeginPopup("snap")) {
    ImGui::TextUnformatted("Move step (world units)");
    ImGui::SetNextItemWidth(140);
    ImGui::DragFloat("##snapstep", &snapMove_, 0.0125f, 0.0125f, 10.0f, "%.4g");
    ImGui::EndPopup();
  }
  ImGui::Dummy(ImVec2(32, 4));
  ImGui::BeginDisabled(selected_ == kNoEntity);
  if (ui::iconButton("##frame", Icon::Frame, false, "Frame the selection (F)", 32)) frameSelection();
  ImGui::EndDisabled();
  ImGui::EndDisabled();
  ImVec2 railPos = ImGui::GetWindowPos(), railSize = ImGui::GetWindowSize();
  ImGui::End();

  if (!buildMode_ || playing_) return;
  // Build options float beside the rail while Build is on.
  ImGui::SetNextWindowPos(ImVec2(railPos.x + railSize.x + 6, railPos.y));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10, 8));
  ImGui::Begin("##build", nullptr, kFloatFlags);
  ImGui::PopStyleVar();
  cardBackground();
  cardTitle("BUILD", nullptr);
  ImGui::SetNextItemWidth(190);
  if (ImGui::BeginCombo("Texture", brushTexture_.empty() ? "(none)" : fileName(brushTexture_).c_str())) {
    if (ImGui::Selectable("(none)", brushTexture_.empty())) brushTexture_.clear();
    for (const std::string& f : assetFiles_)
      if (assetKind(f) == AssetKind::Image && ImGui::Selectable(f.c_str(), f == brushTexture_)) brushTexture_ = f;
    ImGui::EndCombo();
  }
  ImGui::SetNextItemWidth(190);
  ImGui::DragFloat3("Size", &brushSize_.x, 0.0625f, 0.0625f, 64.0f, "%.4g");
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Block size, also the placement grid (0.25 = 4 texels at 16 texels per unit)");
  ImGui::End();
}

void Editor::drawViewOverlay() {
  ImGuiViewport* vp = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(ImVec2(rightEdge_ - kGap, vp->WorkPos.y + kGap), ImGuiCond_Always, ImVec2(1, 0));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(4, 4));
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(2, 0));
  ImGui::Begin("##view", nullptr, kFloatFlags);
  cardBackground();
  if (chip("Persp", !camera_.orthographic, "Perspective view, as the game camera usually sees it")) camera_.orthographic = false;
  ImGui::SameLine();
  if (chip("Ortho", camera_.orthographic, "Orthographic view: no perspective, good for lining things up")) camera_.orthographic = true;
  ImGui::SameLine(0, 10);
  if (chip("Path traced", scene_.settings.pathTraced, "Path-trace the scene (saved with it): soft shadows and bounce light")) {
    scene_.settings.pathTraced = !scene_.settings.pathTraced;
    if (!playing_) commit();
  }
  ImGui::SameLine(0, 10);
  ImGui::AlignTextToFramePadding();
  ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(col::kFaint), "%.0f fps  ", ImGui::GetIO().Framerate);
  ImGui::End();
  ImGui::PopStyleVar(2);
}

// The viewport image's rectangle and camera this frame, and the two ways the
// overlays draw into it.
struct Editor::ViewportFrame {
  ImVec2 pos, size;    // image rectangle, ImGui screen coordinates
  mat4 viewProj;       // the editor camera
  ImDrawList* dl;
  bool hovered;        // the mouse is over the image
  vec2 mouseUv;        // mouse position across the image, 0..1
  // Projects a world point to the screen; false if behind the camera or off the image.
  bool toScreen(vec3 p, ImVec2& out) const {
    vec4 clip = viewProj * vec4(p, 1.0f);
    if (clip.w <= 0.001f) return false;
    out = ImVec2(pos.x + (clip.x / clip.w * 0.5f + 0.5f) * size.x, pos.y + (0.5f - clip.y / clip.w * 0.5f) * size.y);
    return out.x >= pos.x && out.y >= pos.y && out.x <= pos.x + size.x && out.y <= pos.y + size.y;
  }
  void wireBox(const Aabb& box, ImU32 color) const {
    ImVec2 corner[8];
    for (int c = 0; c < 8; c++) {
      vec4 clip = viewProj * vec4(c & 1 ? box.max.x : box.min.x, c & 2 ? box.max.y : box.min.y, c & 4 ? box.max.z : box.min.z, 1.0f);
      if (clip.w <= 0.001f) return; // partly behind the camera: skip rather than draw garbage
      corner[c] = ImVec2(pos.x + (clip.x / clip.w * 0.5f + 0.5f) * size.x, pos.y + (0.5f - clip.y / clip.w * 0.5f) * size.y);
    }
    dl->PushClipRect(pos, ImVec2(pos.x + size.x, pos.y + size.y), true);
    for (int a = 0; a < 8; a++)
      for (int bit = 1; bit < 8; bit <<= 1)
        if (!(a & bit)) dl->AddLine(corner[a], corner[a | bit], color, 1.5f);
    dl->PopClipRect();
  }
};

// The scene image behind every panel, and everything done with the mouse on it.
void Editor::drawViewport() {
  ImGuiViewport* vp = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(vp->WorkPos);
  ImGui::SetNextWindowSize(vp->WorkSize);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
  ImGui::PushStyleColor(ImGuiCol_WindowBg, col::kBackdrop);
  ImGui::Begin("##viewport", nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus |
                   ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoScrollWithMouse);
  ImGui::PopStyleColor();
  ImGui::PopStyleVar();
  ImVec2 size = ImGui::GetContentRegionAvail();
  ImVec2 scale = ImGui::GetIO().DisplayFramebufferScale;
  wantedW_ = (u32)std::max(size.x * scale.x, 16.0f);
  wantedH_ = (u32)std::max(size.y * scale.y, 16.0f);
  ImVec2 pos = ImGui::GetCursorScreenPos();
  viewPos_ = pos;
  viewSize_ = size;
  if (viewportTexture_ && size.x > 1 && size.y > 1) {
    ImGui::Image(ImGuiRhi::textureId(viewportTexture_), size);
    ImGuiIO& io = ImGui::GetIO();
    CameraView cv = camera_.view();
    ViewportFrame f{pos, size, cv.camera.projection(size.x / size.y) * glm::inverse(cv.world), ImGui::GetWindowDrawList(), ImGui::IsItemHovered(),
                    vec2((io.MousePos.x - pos.x) / size.x, (io.MousePos.y - pos.y) / size.y)};
    viewportDrop(f);
    if (!playing_) {
      viewportCameraControls(f);
      if (buildMode_) viewportBuildMode(f);
      bool gizmoActive = selected_ != kNoEntity && !buildMode_ && viewportSelection(f, cv);
      Entity iconHit = viewportIcons(f);
      if (!buildMode_ && f.hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !gizmoActive &&
          !(selected_ != kNoEntity && gizmoOp_ >= 0 && ImGuizmo::IsOver())) {
        Entity hit = iconHit != kNoEntity ? iconHit : pick(f.mouseUv); // icons sit on top of the scene
        if (io.KeyShift && hit != kNoEntity) toggleSelected(hit);      // Shift+click adds to / removes from the selection
        else selected_ = hit;
      }
    }
    // Play mode: a colored frame (and a label in the top bar), so it is never mistaken for editing.
    if (playing_) f.dl->AddRect(pos, ImVec2(pos.x + size.x, pos.y + size.y), paused_ ? col::kWarn : col::kPlay, 0.0f, 0, 3.0f);
  }
  ImGui::End();
}

// Assets dropped from the drawer: place meshes and prefabs where they land,
// put textures and scripts on the entity under the cursor.
void Editor::viewportDrop(const ViewportFrame& f) {
  const vec2& mouseUv = f.mouseUv;
  ImDrawList* dl = f.dl;
  auto toScreen = [&](vec3 p, ImVec2& out) { return f.toScreen(p, out); };
  auto wireBox = [&](const Aabb& box, ImU32 color) { f.wireBox(box, color); };
  if (ImGui::BeginDragDropTarget()) {
    const ImGuiPayload* payload =
        ImGui::AcceptDragDropPayload("ACE_ASSET", ImGuiDragDropFlags_AcceptBeforeDelivery | ImGuiDragDropFlags_AcceptNoDrawDefaultRect);
    if (payload) {
      std::string file = (const char*)payload->Data;
      Entity hit;
      vec3 point, normal;
      if (!raycast(mouseUv, hit, point, normal)) { // nothing under the cursor: the ground plane
        vec3 o, e;
        viewRay(mouseUv, o, e);
        f32 t = fabsf(e.y - o.y) > 1e-6f ? o.y / (o.y - e.y) : -1.0f;
        point = t > 0.0f && t < 1.0f ? o + (e - o) * t : camera_.target;
      }
      AssetKind kind = assetKind(file);
      if ((kind == AssetKind::Image || kind == AssetKind::Script) && hit != kNoEntity) wireBox(worldBounds(hit), col::kAccent);
      else if (kind == AssetKind::Mesh || kind == AssetKind::Prefab || kind == AssetKind::Image) {
        ImVec2 c;
        if (toScreen(point, c)) {
          dl->AddCircle(c, 7.0f, col::kAccent, 0, 2.0f);
          dl->AddLine(ImVec2(c.x - 11, c.y), ImVec2(c.x + 11, c.y), col::kAccent);
          dl->AddLine(ImVec2(c.x, c.y - 11), ImVec2(c.x, c.y + 11), col::kAccent);
        }
      }
      if (payload->IsDelivery()) dropAsset(file, hit, point);
    }
    ImGui::EndDragDropTarget();
  }
}

// Right-drag orbits, middle-drag (or Shift+right-drag) pans, the wheel zooms.
void Editor::viewportCameraControls(const ViewportFrame& f) {
  ImGuiIO& io = ImGui::GetIO();
  bool hovered = f.hovered;
  ImVec2 size = f.size;
  if (hovered && io.MouseWheel != 0.0f) {
    f32 zoom = powf(0.9f, io.MouseWheel);
    camera_.orthoSize = glm::clamp(camera_.orthoSize * zoom, 0.25f, 200.0f);
    camera_.distance = glm::clamp(camera_.distance * zoom, 0.5f, 400.0f);
  }
  bool panning = ImGui::IsMouseDragging(ImGuiMouseButton_Middle) || (ImGui::IsMouseDragging(ImGuiMouseButton_Right) && io.KeyShift);
  if (hovered && panning) {
    mat4 world = camera_.view().world;
    f32 unitsPerPixel = (camera_.orthographic ? 2.0f * camera_.orthoSize : camera_.distance) / size.y;
    camera_.target -= (vec3(world[0]) * io.MouseDelta.x - vec3(world[1]) * io.MouseDelta.y) * unitsPerPixel;
  } else if (hovered && ImGui::IsMouseDragging(ImGuiMouseButton_Right)) {
    camera_.yaw -= io.MouseDelta.x * 0.3f;
    camera_.pitch = glm::clamp(camera_.pitch - io.MouseDelta.y * 0.3f, -89.0f, 89.0f);
  }
}

// Build mode: a preview box where a click adds a block (Shift+click removes).
void Editor::viewportBuildMode(const ViewportFrame& f) {
  ImGuiIO& io = ImGui::GetIO();
  bool hovered = f.hovered;
  const vec2& mouseUv = f.mouseUv;
  ImVec2 pos = f.pos, size = f.size;
  auto wireBox = [&](const Aabb& box, ImU32 color) { f.wireBox(box, color); };
  vec3 center;
  vec3 half = glm::max(brushSize_, vec3(0.0625f)) * 0.5f;
  if (hovered && !io.KeyShift && blockPlacement(mouseUv, center)) wireBox(Aabb{center - half, center + half}, IM_COL32(255, 230, 90, 255));
  if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) buildModeClick(mouseUv, io.KeyShift, pos, size);

}

// Outlines of the selection and the transform gizmo. Returns true while the
// gizmo is being dragged (then a click must not change the selection).
bool Editor::viewportSelection(const ViewportFrame& f, const CameraView& cv) {
  ImVec2 pos = f.pos, size = f.size;
  auto wireBox = [&](const Aabb& box, ImU32 color) { f.wireBox(box, color); };
  bool gizmoActive = false;
  for (Entity e : extraSelection_) { // outline the rest of a multi-selection
    Aabb b = worldBounds(e);
    if (b.min.x <= b.max.x) wireBox(b, IM_COL32(255, 200, 80, 200));
  }
  // Collider outline of the selection, so blocking volumes can be lined up by eye.
  Aabb box = scene_.colliderBounds(selected_);
  if (box.min.x <= box.max.x) wireBox(box, IM_COL32(90, 255, 140, 220));
  else if (gizmoOp_ < 0 && (box = worldBounds(selected_)).min.x <= box.max.x) wireBox(box, col::kAccent); // select tool: no gizmo
  if (gizmoOp_ >= 0) {
    mat4 view = glm::inverse(cv.world);
    mat4 proj = cv.camera.projection(size.x / size.y);
    ImGuizmo::SetOrthographic(camera_.orthographic);
    ImGuizmo::SetDrawlist();
    ImGuizmo::SetRect(pos.x, pos.y, size.x, size.y);
    Transform& t = scene_.reg.get<Transform>(selected_);
    mat4 world = t.world;
    static const ImGuizmo::OPERATION ops[] = {ImGuizmo::TRANSLATE, ImGuizmo::ROTATE, ImGuizmo::SCALE};
    f32 step = gizmoOp_ == 0 ? std::max(snapMove_, 0.0001f) : gizmoOp_ == 1 ? 15.0f : 0.25f;
    f32 snapValues[3] = {step, step, step};
    if (ImGuizmo::Manipulate(&view[0][0], &proj[0][0], ops[gizmoOp_], gizmoOp_ == 2 ? ImGuizmo::LOCAL : ImGuizmo::WORLD, &world[0][0],
                             nullptr, snap_ ? snapValues : nullptr)) {
      // The same world-space change, applied to every selected root.
      mat4 delta = world * glm::inverse(t.world);
      for (Entity e : selectionRoots()) {
        Transform& et = scene_.reg.get<Transform>(e);
        mat4 parentWorld = scene_.reg.valid(et.parent) ? scene_.reg.get<Transform>(et.parent).world : mat4(1.0f);
        mat4 target = e == selected_ ? world : delta * et.world;
        vec3 skew;
        vec4 persp;
        glm::decompose(glm::inverse(parentWorld) * target, et.scale, et.rotation, et.position, skew, persp);
      }
      scene_.updateTransforms();
      dirty_ = true;
    }
    gizmoActive = ImGuizmo::IsUsing();
  }
  if (gizmoWasUsing_ && !gizmoActive) commit(); // one undo step per drag
  gizmoWasUsing_ = gizmoActive;
  return gizmoActive;
}

// Icons for lights and cameras, which have nothing to click on otherwise, and
// the reach of a selected lamp. Returns the entity whose icon is under the mouse.
Entity Editor::viewportIcons(const ViewportFrame& f) {
  ImGuiIO& io = ImGui::GetIO();
  ImDrawList* dl = f.dl;
  ImVec2 pos = f.pos, size = f.size;
  const mat4& viewProj = f.viewProj;
  auto toScreen = [&](vec3 p, ImVec2& out) { return f.toScreen(p, out); };
  Entity iconHit = kNoEntity;
  dl->PushClipRect(pos, ImVec2(pos.x + size.x, pos.y + size.y), true);
  const f32 radius = 9.0f;
  for (auto [e, t] : scene_.reg.view<Transform>().each()) {
    const Light* light = scene_.reg.try_get<Light>(e);
    bool camera = scene_.reg.all_of<Camera>(e);
    if (!light && !camera) continue;
    bool icon = !scene_.reg.any_of<MeshRenderer, SpriteRenderer>(e); // meshes are clickable already
    ImVec2 c;
    bool onScreen = toScreen(vec3(t.world[3]), c);
    ImU32 ink = isSelected(e) ? IM_COL32(90, 255, 140, 255) : IM_COL32(255, 255, 255, 220);
    if (icon && onScreen) dl->AddCircleFilled(c, radius, IM_COL32(20, 22, 30, 200));
    if (!icon || !onScreen) {
    } else if (camera) {
      dl->AddRect(ImVec2(c.x - 5, c.y - 3), ImVec2(c.x + 3, c.y + 4), ink, 0.0f, 0, 1.5f);
      dl->AddTriangleFilled(ImVec2(c.x + 3, c.y), ImVec2(c.x + 7, c.y - 3), ImVec2(c.x + 7, c.y + 4), ink);
    } else if (light->point) {
      dl->AddCircleFilled(c, 4.0f, ink);
    } else { // sun: a disc with rays, plus a line showing where it shines
      dl->AddCircle(c, 4.0f, ink, 0, 1.5f);
      for (int k = 0; k < 8; k++) {
        f32 a = k * glm::quarter_pi<f32>();
        dl->AddLine(ImVec2(c.x + cosf(a) * 6, c.y + sinf(a) * 6), ImVec2(c.x + cosf(a) * 8, c.y + sinf(a) * 8), ink, 1.5f);
      }
      ImVec2 tip;
      if (toScreen(vec3(t.world[3]) - glm::normalize(vec3(t.world[2])) * 2.0f, tip)) dl->AddLine(c, tip, ink, 1.0f);
    }
    if (light && light->point && isSelected(e)) { // show the reach of a selected lamp
      vec3 p = vec3(t.world[3]);
      for (int axis = 0; axis < 3; axis++) {
        ImVec2 prev;
        bool havePrev = false;
        for (int k = 0; k <= 48; k++) {
          f32 a = glm::two_pi<f32>() * k / 48.0f;
          vec3 o(0.0f);
          o[(axis + 1) % 3] = cosf(a) * light->range;
          o[(axis + 2) % 3] = sinf(a) * light->range;
          ImVec2 q;
          vec4 clip = viewProj * vec4(p + o, 1.0f);
          bool ok = clip.w > 0.001f;
          if (ok) q = ImVec2(pos.x + (clip.x / clip.w * 0.5f + 0.5f) * size.x, pos.y + (0.5f - clip.y / clip.w * 0.5f) * size.y);
          if (ok && havePrev) dl->AddLine(prev, q, IM_COL32(255, 210, 120, 160), 1.0f);
          prev = q;
          havePrev = ok;
        }
      }
    }
    ImVec2 m = io.MousePos;
    if (icon && onScreen && !isLocked(e) && (m.x - c.x) * (m.x - c.x) + (m.y - c.y) * (m.y - c.y) <= radius * radius) iconHit = e;
  }
  dl->PopClipRect();
  return iconHit;
}

} // namespace ace
