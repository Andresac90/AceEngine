// Scene card: the hierarchy tree, grouping, search, rename, lock.
#include "../widgets.h"
#include <set>

namespace ace {

using namespace editor_ui; // widgets.h: cards, chips, col (colors), Icon

// ---------------------------------------------------------------- scene list

void Editor::drawSceneCard() {
  ImGuiViewport* vp = ImGui::GetMainViewport();
  f32 h = sceneOpen_ ? vp->WorkSize.y - 2 * kGap : kTitleH + 16;
  ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + kGap, vp->WorkPos.y + kGap));
  ImGui::SetNextWindowSize(ImVec2(270, h), ImGuiCond_FirstUseEver);
  ImGui::SetNextWindowSizeConstraints(ImVec2(200, h), ImVec2(560, h));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10, 8));
  ImGui::Begin("Scene##card", nullptr, kCardFlags);
  ImGui::PopStyleVar();
  cardBackground();
  leftEdge_ = ImGui::GetWindowPos().x + ImGui::GetWindowSize().x;

  std::string count = std::to_string(scene_.reg.view<Name>().size());
  cardTitle("SCENE", count.c_str());
  ImGui::SameLine(ImGui::GetWindowWidth() - 10 - 2 * kTitleH);
  ImGui::BeginDisabled(playing_);
  if (ui::iconButton("##create", Icon::Plus, false, "Create an entity", kTitleH, 1.0f)) ImGui::OpenPopup("create");
  ImGui::EndDisabled();
  if (ImGui::BeginPopup("create")) {
    drawCreateItems();
    ImGui::EndPopup();
  }
  ImGui::SameLine(0, 0);
  if (ui::iconButton("##fold", sceneOpen_ ? Icon::ChevronDown : Icon::ChevronRight, false, sceneOpen_ ? "Collapse" : "Expand", kTitleH, 1.0f))
    sceneOpen_ = !sceneOpen_;
  if (!sceneOpen_) {
    ImGui::End();
    return;
  }

  ImGui::SetNextItemWidth(-1);
  ImGui::InputTextWithHint("##find", "Find in scene", &hierarchyFilter_);
  testRect("hierarchy:search");
  ImGui::BeginChild("rows");
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4, 3));
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8, 1));
  if (hierarchyFilter_.empty()) {
    drawHierarchyChildren(scene_.children(kNoEntity));
    // Empty space: click to deselect, drop to un-parent.
    ImVec2 rest = ImGui::GetContentRegionAvail();
    ImGui::InvisibleButton("##blank", ImVec2(std::max(rest.x, 1.0f), std::max(rest.y, 40.0f)));
    testRect("hierarchy:blank");
    if (ImGui::IsItemClicked()) selected_ = kNoEntity;
    if (ImGui::BeginDragDropTarget()) {
      if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ACE_ENTITY")) {
        scene_.setParent(*(const Entity*)p->Data, kNoEntity);
        commit();
      }
      ImGui::EndDragDropTarget();
    }
  } else {
    drawHierarchySearch();
  }
  ImGui::PopStyleVar(2);
  ImGui::EndChild();
  ImGui::End();
}

void Editor::drawRowLabel(ui::Icon which, const std::string& name, const char* badge, bool faint) {
  ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
  ImDrawList* dl = ImGui::GetWindowDrawList();
  f32 x = a.x + ImGui::GetTreeNodeToLabelSpacing(), cy = (a.y + b.y) * 0.5f, fs = ImGui::GetFontSize();
  ui::icon(dl, ImVec2(x + 3, cy), which, faint ? col::kFaint : col::kDim);
  f32 badgeW = badge ? ImGui::CalcTextSize(badge).x + 6 : 0.0f;
  f32 right = b.x - (b.y - a.y) - 2 - badgeW; // room for the lock button
  dl->PushClipRect(a, ImVec2(right, b.y), true);
  dl->AddText(ImVec2(x + 13, cy - fs * 0.5f), faint ? col::kFaint : col::kText, name.c_str());
  dl->PopClipRect();
  if (badge) dl->AddText(ImVec2(right + 2, cy - fs * 0.5f), col::kFaint, badge);
}

void Editor::drawHierarchyChildren(const std::vector<Entity>& kids) {
  // Leaves sharing a name (a forest of "Tree"s) fold into one row.
  std::map<std::string, std::vector<Entity>> leaves;
  std::vector<bool> leaf(kids.size());
  for (size_t i = 0; i < kids.size(); i++)
    if ((leaf[i] = scene_.children(kids[i]).empty())) leaves[scene_.reg.get<Name>(kids[i]).value].push_back(kids[i]);
  std::set<std::string> grouped;
  for (size_t i = 0; i < kids.size(); i++) {
    const std::string& name = scene_.reg.get<Name>(kids[i]).value;
    if (leaf[i] && leaves[name].size() >= kGroupMin) {
      if (grouped.insert(name).second) drawHierarchyGroup(name, leaves[name]);
      continue;
    }
    drawHierarchyNode(kids[i]);
  }
}

void Editor::drawHierarchyGroup(const std::string& name, const std::vector<Entity>& members) {
  bool all = std::all_of(members.begin(), members.end(), [&](Entity e) { return isSelected(e); });
  ImGui::PushID(("group:" + name).c_str());
  ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_FramePadding;
  bool open = ImGui::TreeNodeEx("##group", flags | (all ? ImGuiTreeNodeFlags_Selected : 0));
  testRect("group:" + name);
  if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) {
    ImGuiIO& io = ImGui::GetIO();
    if (io.KeyCtrl || io.KeyShift) {
      for (Entity e : members)
        if (!isSelected(e)) toggleSelected(e);
    } else {
      selectAll(members);
    }
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
    ImGui::SetTooltip("%zu entities named %s: click selects all of them, the arrow lists them", members.size(), name.c_str());
  std::string badge = "x" + std::to_string(members.size());
  drawRowLabel(entityIcon(members[0]), name, badge.c_str(), false);
  if (open) {
    for (Entity e : members) drawHierarchyNode(e);
    ImGui::TreePop();
  }
  ImGui::PopID();
}

void Editor::drawHierarchyNode(Entity e) {
  std::vector<Entity> kids = scene_.children(e);
  std::string name = scene_.reg.get<Name>(e).value; // a copy: renaming changes it
  ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_DefaultOpen |
                             ImGuiTreeNodeFlags_FramePadding | ImGuiTreeNodeFlags_AllowOverlap;
  if (kids.empty()) flags |= ImGuiTreeNodeFlags_Leaf;
  if (isSelected(e)) flags |= ImGuiTreeNodeFlags_Selected;
  ImGui::PushID((int)(u32)e);
  bool open = ImGui::TreeNodeEx("##node", flags);
  testRect("node:" + name);
  ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
  bool toggled = ImGui::IsItemToggledOpen();
  if (ImGui::IsItemClicked() && !toggled) {
    ImGuiIO& io = ImGui::GetIO();
    if (io.KeyCtrl || io.KeyShift) toggleSelected(e); // Cmd-click on macOS arrives as Ctrl
    else selected_ = e;
  }
  if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && !toggled && !playing_) {
    renaming_ = e;
    renameText_ = name;
  }
  if (ImGui::BeginDragDropSource()) {
    ImGui::SetDragDropPayload("ACE_ENTITY", &e, sizeof(e));
    ImGui::TextUnformatted(name.c_str());
    ImGui::EndDragDropSource();
  }
  if (ImGui::BeginDragDropTarget()) {
    if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ACE_ENTITY")) {
      scene_.setParent(*(const Entity*)p->Data, e);
      commit();
    }
    ImGui::EndDragDropTarget();
  }
  bool locked = std::find(locked_.begin(), locked_.end(), e) != locked_.end();
  auto toggleLock = [&] {
    if (locked) std::erase(locked_, e);
    else locked_.push_back(e);
  };
  if (ImGui::BeginPopupContextItem()) {
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8, 6));
    if (!isSelected(e)) selected_ = e; // right-click inside a multi-selection keeps it
    if (ImGui::MenuItem("Rename", "F2")) {
      renaming_ = e;
      renameText_ = name;
    }
    if (ImGui::MenuItem("Add Child")) {
      Entity child = scene_.create("Entity", e);
      selected_ = child;
      commit();
    }
    if (ImGui::MenuItem("Copy")) copySelection();
    if (ImGui::MenuItem("Duplicate")) duplicateRequest_ = true;
    if (ImGui::MenuItem("Save as Prefab")) {
      // prefabs/<name>.prefab.json, with the name reduced to safe file characters.
      std::string file;
      for (char c : name) file += isalnum((unsigned char)c) || c == '-' || c == '_' ? c : '_';
      if (file.empty()) file = "prefab";
      std::error_code ec;
      std::filesystem::create_directories(project_.path("prefabs"), ec);
      std::string relative = "prefabs/" + file + ".prefab.json";
      if (scene_.savePrefab(e, project_.path(relative))) ACE_INFO("saved %s (double-click it in Assets to place a copy)", relative.c_str());
      else ACE_ERROR("could not write %s", relative.c_str());
      assetsRefreshed_ = -10.0;
    }
    if (ImGui::MenuItem(locked ? "Unlock" : "Lock")) toggleLock();
    ImGui::Separator();
    if (ImGui::MenuItem("Delete")) deleteRequest_ = true;
    ImGui::PopStyleVar();
    ImGui::EndPopup();
  }

  f32 labelX = a.x + ImGui::GetTreeNodeToLabelSpacing() + 10;
  if (renaming_ == e) {
    static Entity focused = kNoEntity; // focus the field once per rename
    ImGui::SameLine();
    ImGui::SetCursorScreenPos(ImVec2(labelX, a.y));
    ImGui::SetNextItemWidth(b.x - labelX - 2);
    if (focused != e) {
      ImGui::SetKeyboardFocusHere();
      focused = e;
    }
    bool enter = ImGui::InputText("##rename", &renameText_, ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
    if (enter || (ImGui::IsItemDeactivated() && !ImGui::IsKeyPressed(ImGuiKey_Escape))) {
      if (!renameText_.empty() && renameText_ != name) {
        scene_.reg.get<Name>(e).value = renameText_;
        commit();
      }
      renaming_ = kNoEntity;
      focused = kNoEntity;
    } else if (ImGui::IsItemDeactivated()) {
      renaming_ = kNoEntity;
      focused = kNoEntity;
    }
  } else {
    std::string count = std::to_string(kids.size());
    drawRowLabel(entityIcon(e), name, kids.empty() ? nullptr : count.c_str(), isLocked(e));
    // The lock shows on hover, and stays while locked.
    f32 h = b.y - a.y;
    if (locked || (ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(a, b))) {
      ImGui::SameLine();
      ImGui::SetCursorScreenPos(ImVec2(b.x - h, a.y));
      if (ui::iconButton("##lock", Icon::Lock, locked, locked ? "Unlock" : "Lock: viewport clicks pass through it", h, 1.0f)) toggleLock();
    }
  }
  if (open) {
    drawHierarchyChildren(kids);
    ImGui::TreePop();
  }
  ImGui::PopID();
}

void Editor::drawHierarchySearch() {
  std::vector<std::pair<int, Entity>> hits;
  for (auto [e, n] : scene_.reg.view<Name>().each())
    if (int score = ui::fuzzyScore(hierarchyFilter_, n.value); score >= 0) hits.push_back({score, e});
  std::stable_sort(hits.begin(), hits.end(), [](auto& x, auto& y) { return x.first > y.first; });
  if (hits.empty()) ImGui::TextDisabled("Nothing is named like that.");
  for (size_t i = 0; i < hits.size() && i < 300; i++) {
    Entity e = hits[i].second;
    const std::string& name = scene_.reg.get<Name>(e).value;
    ImGui::PushID((int)(u32)e);
    if (ImGui::Selectable("##hit", isSelected(e), ImGuiSelectableFlags_AllowDoubleClick, ImVec2(0, ImGui::GetFrameHeight()))) {
      ImGuiIO& io = ImGui::GetIO();
      if (io.KeyCtrl || io.KeyShift) toggleSelected(e);
      else selected_ = e;
      if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) frameSelection();
    }
    testRect("found:" + name);
    Entity parent = scene_.reg.get<Transform>(e).parent;
    drawRowLabel(entityIcon(e), name, scene_.reg.valid(parent) ? scene_.reg.get<Name>(parent).value.c_str() : nullptr, isLocked(e));
    ImGui::PopID();
  }
}

} // namespace ace
