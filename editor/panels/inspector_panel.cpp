// Right card: Inspector tab (component sections, field rows, asset pickers).
#include "../widgets.h"

namespace ace {

using namespace editor_ui; // widgets.h: cards, chips, col (colors), Icon

// ---------------------------------------------------------------- inspector

bool Editor::sectionHeader(const char* title, ui::Icon which, bool* remove) {
  ImGuiStorage* storage = ImGui::GetStateStorage();
  ImGuiID id = ImGui::GetID(title);
  bool open = storage->GetBool(id, true);
  ImVec2 a = ImGui::GetCursorScreenPos();
  f32 w = ImGui::GetContentRegionAvail().x, h = 26.0f;
  if (ImGui::InvisibleButton(title, ImVec2(remove ? w - h : w, h))) storage->SetBool(id, open = !open);
  bool hovered = ImGui::IsItemHovered();
  ImDrawList* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(a, ImVec2(a.x + w, a.y + h), hovered ? col::kHover : col::kRaised);
  ui::icon(dl, ImVec2(a.x + 10, a.y + h * 0.5f), open ? Icon::ChevronDown : Icon::ChevronRight, col::kFaint);
  ui::icon(dl, ImVec2(a.x + 26, a.y + h * 0.5f), which, col::kAccent);
  std::string upper = ui::humanize(title);
  for (char& c : upper) c = (char)toupper((unsigned char)c);
  f32 ps = fontSize(ui::fonts.pixel);
  dl->AddText(ui::fonts.pixel, ps, ImVec2(a.x + 40, a.y + (h - ps) * 0.5f + 1), col::kText, upper.c_str());
  if (remove) {
    ImGui::SameLine(0, 0);
    if (ui::iconButton("##remove", Icon::Close, false, "Remove this component", h, 1.0f)) *remove = true;
  }
  if (open) ImGui::Dummy(ImVec2(0, 2));
  return open;
}

bool Editor::editFields(void* object, const std::vector<Field>& fields, const void* defaults, const char* tip) {
  bool finished = false;
  const f32 labelW = floorf(std::max(92.0f, ImGui::GetContentRegionAvail().x * 0.36f));
  const f32 resetW = ImGui::GetFrameHeight();
  for (const Field& f : fields) {
    u8* p = (u8*)object + f.offset;
    const u8* d = defaults ? (const u8*)defaults + f.offset : nullptr;
    ImGui::PushID(f.name);
    f32 x0 = ImGui::GetCursorPosX();
    ImGui::AlignTextToFramePadding();
    ImGui::PushStyleColor(ImGuiCol_Text, col::kDim);
    ImGui::TextUnformatted(ui::humanize(f.name).c_str());
    ImGui::PopStyleColor();
    if (tip && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("%s", tip);
    ImGui::SameLine(x0 + labelW);
    f32 width = ImGui::GetContentRegionAvail().x - resetW - 4;
    bool changed = false, instant = false, done = false;
    auto finishedEditing = [&] { done |= ImGui::IsItemDeactivatedAfterEdit(); };
    switch (f.type) {
      case FieldType::Bool: changed = instant = ImGui::Checkbox("##v", (bool*)p); break;
      case FieldType::Int:
        ImGui::SetNextItemWidth(width);
        changed = ImGui::DragInt("##v", (int*)p, 1.0f, 0, 100000);
        finishedEditing();
        break;
      case FieldType::Float:
        ImGui::SetNextItemWidth(width);
        changed = ImGui::DragFloat("##v", (f32*)p, 0.02f, 0.0f, 0.0f, "%.4g");
        finishedEditing();
        break;
      case FieldType::Vec2: changed = dragAxes((f32*)p, 2, 0.05f, width, done); break;
      case FieldType::Vec3: changed = dragAxes((f32*)p, 3, 0.05f, width, done); break;
      case FieldType::Color3:
        ImGui::SetNextItemWidth(width);
        changed = ImGui::ColorEdit3("##v", (f32*)p, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
        finishedEditing();
        break;
      case FieldType::Color4:
        ImGui::SetNextItemWidth(width);
        changed = ImGui::ColorEdit4("##v", (f32*)p);
        finishedEditing();
        break;
      case FieldType::Quat: {
        // shortcut: Euler angles are re-derived from the quaternion every frame,
        // so values can jump near +-90 degrees pitch; store Euler alongside if it annoys.
        quat& q = *(quat*)p;
        vec3 euler = glm::degrees(glm::eulerAngles(q));
        if ((changed = dragAxes(&euler.x, 3, 0.5f, width, done))) q = glm::normalize(quat(glm::radians(euler)));
        break;
      }
      case FieldType::String:
      case FieldType::Asset: {
        if (f.type == FieldType::Asset) {
          if (assetPicker(f, *(std::string*)p)) changed = instant = true;
          ImGui::SameLine(0.0f, 2.0f);
          width -= ImGui::GetFrameHeight() + 2;
        }
        ImGui::SetNextItemWidth(width);
        changed |= ImGui::InputText("##v", (std::string*)p);
        testRect(std::string("field:") + f.name);
        finishedEditing();
        if (f.type == FieldType::Asset && ImGui::BeginDragDropTarget()) {
          if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("ACE_ASSET")) {
            *(std::string*)p = (const char*)payload->Data;
            changed = instant = true;
          }
          ImGui::EndDragDropTarget();
        }
        break;
      }
    }
    // Reset: only shown when the value differs from the default (like Godot's revert arrow).
    ImGui::SameLine(0, 4);
    if (d && !fieldEquals(f, p, d)) {
      if (ui::iconButton("##reset", Icon::Reset, false, "Reset to the default", resetW, 1.0f)) {
        fieldCopy(f, p, d);
        changed = instant = true;
      }
    } else {
      ImGui::Dummy(ImVec2(resetW, resetW));
    }
    if (changed) dirty_ = true;
    if (instant || done) finished = true;
    ImGui::PopID();
  }
  return finished;
}

// A small "v" button that lists the project files suited to this field (decided
// by the field's name), so paths rarely need typing.
bool Editor::assetPicker(const Field& field, std::string& value) {
  std::vector<const char*> extensions, builtins;
  if (strcmp(field.name, "mesh") == 0) {
    extensions = {".gltf", ".glb"};
    builtins = {"builtin:cube", "builtin:sphere", "builtin:plane", "builtin:quad"};
  } else if (strcmp(field.name, "path") == 0) {
    extensions = {".lua"};
  } else {
    extensions = {".png", ".jpg", ".jpeg"};
  }
  bool picked = false;
  if (ImGui::ArrowButton("##pick", ImGuiDir_Down)) ImGui::OpenPopup("pick_asset");
  if (ImGui::BeginPopup("pick_asset")) {
    if (ImGui::Selectable("(none)", value.empty())) {
      value.clear();
      picked = true;
    }
    for (const char* b : builtins)
      if (ImGui::Selectable(b, value == b)) {
        value = b;
        picked = true;
      }
    for (const std::string& file : assetFiles_) {
      bool match = false;
      for (const char* ext : extensions) match |= endsWith(file, ext);
      if (match && ImGui::Selectable(file.c_str(), value == file)) {
        value = file;
        picked = true;
      }
    }
    ImGui::EndPopup();
  }
  return picked;
}

void Editor::drawRightCard() {
  ImGuiViewport* vp = ImGui::GetMainViewport();
  f32 h = inspectorOpen_ ? vp->WorkSize.y - 2 * kGap : kTitleH + 16;
  ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x - kGap, vp->WorkPos.y + kGap), ImGuiCond_Always, ImVec2(1, 0));
  ImGui::SetNextWindowSize(ImVec2(360, h), ImGuiCond_FirstUseEver);
  ImGui::SetNextWindowSizeConstraints(ImVec2(280, h), ImVec2(680, h));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10, 8));
  ImGui::Begin("Inspector##card", nullptr, kCardFlags);
  ImGui::PopStyleVar();
  cardBackground();
  rightEdge_ = ImGui::GetWindowPos().x;

  static const char* const tabs[] = {"INSPECTOR", "RENDER", "PALETTE"};
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 6));
  for (int i = 0; i < 3; i++) {
    if (i) ImGui::SameLine();
    if (tabButton(tabs[i], inspectorOpen_ && rightTab_ == i)) {
      rightTab_ = i;
      inspectorOpen_ = true;
    }
  }
  ImGui::PopStyleVar();
  ImGui::SameLine(ImGui::GetWindowWidth() - 10 - kTitleH);
  if (ui::iconButton("##fold", inspectorOpen_ ? Icon::ChevronDown : Icon::ChevronRight, false, inspectorOpen_ ? "Collapse" : "Expand", kTitleH, 1.0f))
    inspectorOpen_ = !inspectorOpen_;
  if (inspectorOpen_) {
    ImGui::BeginChild("content");
    if (rightTab_ == 0) drawInspector();
    else if (rightTab_ == 1) drawSettings();
    else drawPalette();
    ImGui::EndChild();
  }
  ImGui::End();
}

void Editor::drawInspector() {
  if (selected_ == kNoEntity) {
    ImGui::Dummy(ImVec2(0, 30));
    ImGui::PushStyleColor(ImGuiCol_Text, col::kDim);
    ImGui::TextWrapped("Nothing selected.");
    ImGui::PopStyleColor();
    ImGui::PushStyleColor(ImGuiCol_Text, col::kFaint);
    ImGui::TextWrapped("Click something in the viewport or the Scene list, or press %s to find anything by name.", modKey("K").c_str());
    ImGui::PopStyleColor();
    return;
  }
  bool finished = false;
  // Title: type icon and the name, edited in place.
  ImVec2 p = ImGui::GetCursorScreenPos();
  ui::icon(ImGui::GetWindowDrawList(), ImVec2(p.x + 10, p.y + ImGui::GetFrameHeight() * 0.5f), entityIcon(selected_), col::kAccent, 2.0f);
  ImGui::SetCursorScreenPos(ImVec2(p.x + 26, p.y));
  ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0));
  ImGui::SetNextItemWidth(-1);
  ImGui::InputText("##name", &scene_.reg.get<Name>(selected_).value);
  testRect("field:Name");
  finished |= ImGui::IsItemDeactivatedAfterEdit();
  ImGui::PopStyleColor();
  // Where it sits, and how many more are selected.
  std::string where;
  Entity parent = scene_.reg.get<Transform>(selected_).parent;
  if (scene_.reg.valid(parent)) where = "Child of " + scene_.reg.get<Name>(parent).value;
  if (!extraSelection_.empty())
    where += (where.empty() ? "" : ". ") + std::to_string(extraSelection_.size()) + " more selected: the gizmo, delete, duplicate and copy apply to all";
  if (!where.empty()) {
    ImGui::PushStyleColor(ImGuiCol_Text, col::kFaint);
    ImGui::TextWrapped("%s", where.c_str());
    ImGui::PopStyleColor();
  }
  ImGui::Dummy(ImVec2(0, 4));

  static const std::map<std::string, Icon> icons = {{"Transform", Icon::Move},      {"MeshRenderer", Icon::Mesh}, {"SpriteRenderer", Icon::Sprite},
                                                    {"Camera", Icon::Camera},       {"Light", Icon::Sun},         {"Collider", Icon::Collider},
                                                    {"Script", Icon::Script}};
  auto iconOf = [&](const char* name) {
    auto it = icons.find(name);
    return it == icons.end() ? Icon::Empty : it->second;
  };
  for (const ComponentType& type : componentTypes()) {
    void* component = type.get(scene_.reg, selected_);
    if (!component) continue;
    ImGui::PushID(type.name);
    bool remove = false;
    bool removable = strcmp(type.name, "Transform") != 0;
    bool open = sectionHeader(type.name, iconOf(type.name), removable ? &remove : nullptr);
    if (ImGui::BeginPopupContextItem("component")) {
      if (ImGui::MenuItem("Reset to defaults")) {
        const void* d = componentDefaults(type);
        for (const Field& f : type.fields) fieldCopy(f, (u8*)component + f.offset, (const u8*)d + f.offset);
        finished = true;
      }
      if (removable && ImGui::MenuItem("Remove")) remove = true;
      ImGui::EndPopup();
    }
    if (open && !remove) {
      ImGui::Indent(4);
      finished |= editFields(component, type.fields, componentDefaults(type));
      if (strcmp(type.name, "Script") == 0) finished |= drawScriptButtons(*(Script*)component);
      ImGui::Unindent(4);
    }
    ImGui::Dummy(ImVec2(0, 4));
    ImGui::PopID();
    if (remove) {
      type.remove(scene_.reg, selected_);
      finished = true;
    }
  }

  // Add component: a searchable list (type, then Enter).
  if (ImGui::Button("+  Add component", ImVec2(-1, 28))) {
    componentQuery_.clear();
    ImGui::OpenPopup("add_component");
  }
  ImGui::SetNextWindowSize(ImVec2(ImGui::GetItemRectSize().x, 0));
  if (ImGui::BeginPopup("add_component")) {
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(-1);
    bool enter = ImGui::InputTextWithHint("##q", "Search components", &componentQuery_, ImGuiInputTextFlags_EnterReturnsTrue);
    for (const ComponentType& type : componentTypes()) {
      if (type.get(scene_.reg, selected_) || ui::fuzzyScore(componentQuery_, type.name) < 0) continue;
      std::string label = "      " + ui::humanize(type.name);
      ImVec2 p2 = ImGui::GetCursorScreenPos();
      bool pick = ImGui::Selectable(label.c_str()) || std::exchange(enter, false);
      ui::icon(ImGui::GetWindowDrawList(), ImVec2(p2.x + 8, p2.y + ImGui::GetTextLineHeight() * 0.5f), iconOf(type.name), col::kDim);
      if (pick) {
        type.add(scene_.reg, selected_);
        finished = true;
        ImGui::CloseCurrentPopup();
      }
    }
    ImGui::EndPopup();
  }
  if (finished && !playing_) commit();
}

} // namespace ace
