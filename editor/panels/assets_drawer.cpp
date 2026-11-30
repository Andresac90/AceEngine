// Bottom drawer: Assets browser and Console.
#include "../widgets.h"
#include <set>

namespace ace {

using namespace editor_ui; // widgets.h: cards, chips, col (colors), Icon

// ---------------------------------------------------------------- drawer

void Editor::drawDrawer() {
  if (drawerTab_ < 0) return;
  ImGuiViewport* vp = ImGui::GetMainViewport();
  f32 x0 = leftEdge_ + kGap, w = std::max(240.0f, rightEdge_ - kGap - x0);
  ImGui::SetNextWindowPos(ImVec2(x0, vp->WorkPos.y + vp->WorkSize.y - kGap), ImGuiCond_Always, ImVec2(0, 1));
  ImGui::SetNextWindowSize(ImVec2(w, 300), ImGuiCond_FirstUseEver);
  ImGui::SetNextWindowSizeConstraints(ImVec2(w, 150), ImVec2(w, std::max(150.0f, vp->WorkSize.y * 0.75f)));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10, 8));
  ImGui::Begin("Drawer##card", nullptr, kCardFlags);
  ImGui::PopStyleVar();
  cardBackground();
  if (drawerTab_ == 1) unseenErrors_ = 0;
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 6));
  if (tabButton("ASSETS", drawerTab_ == 0)) drawerTab_ = lastDrawerTab_ = 0;
  ImGui::SameLine();
  if (tabButton("CONSOLE", drawerTab_ == 1)) drawerTab_ = lastDrawerTab_ = 1;
  ImGui::SameLine();
  if (tabButton("SHADERS", drawerTab_ == 2)) drawerTab_ = lastDrawerTab_ = 2;
  ImGui::PopStyleVar();
  ImGui::SameLine(ImGui::GetWindowWidth() - 10 - kTitleH);
  if (ui::iconButton("##close", Icon::Close, false, ("Close (" + modKey("J") + ")").c_str(), kTitleH, 1.0f)) drawerTab_ = -1;
  if (drawerTab_ == 0) drawAssets();
  else if (drawerTab_ == 1) drawConsole();
  else if (drawerTab_ == 2) drawShaders();
  ImGui::End();
}

void Editor::openAsset(const std::string& f) {
  AssetKind kind = assetKind(f);
  if (kind == AssetKind::Scene) openScene(f);
  else if (kind == AssetKind::Prefab && !playing_) {
    placePrefab(f);
  } else if (kind == AssetKind::Script) openInCodeEditor(project_.path(f));
}

void Editor::drawAssets() {
  // Folders on the left.
  std::set<std::string> folders;
  for (const std::string& f : assetFiles_)
    for (size_t slash = f.find('/'); slash != std::string::npos; slash = f.find('/', slash + 1)) folders.insert(f.substr(0, slash));
  ImGui::BeginChild("folders", ImVec2(170, 0));
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8, 1));
  auto folderRow = [&](const std::string& path, const char* label, int depth) {
    ImGui::PushID(path.c_str());
    ImVec2 p = ImGui::GetCursorScreenPos();
    if (ImGui::Selectable("##folder", assetFolder_ == path && assetFilter_.empty(), 0, ImVec2(0, ImGui::GetFrameHeight()))) {
      assetFolder_ = path;
      assetFilter_.clear();
    }
    f32 x = p.x + 6 + depth * 12.0f, cy = p.y + ImGui::GetFrameHeight() * 0.5f;
    ui::icon(ImGui::GetWindowDrawList(), ImVec2(x + 4, cy), Icon::Folder, col::kAccent);
    ImGui::GetWindowDrawList()->AddText(ImVec2(x + 14, cy - ImGui::GetFontSize() * 0.5f), col::kText, label);
    ImGui::PopID();
  };
  folderRow("", project_.name.c_str(), 0);
  for (const std::string& dir : folders) {
    int depth = 1 + (int)std::count(dir.begin(), dir.end(), '/');
    folderRow(dir, fileName(dir).c_str(), depth);
  }
  ImGui::PopStyleVar();
  ImGui::EndChild();
  ImGui::SameLine();

  ImGui::BeginChild("files");
  // Toolbar: breadcrumb, search, view mode.
  {
    std::string crumb = project_.name;
    for (size_t start = 0; start < assetFolder_.size();) {
      size_t slash = std::min(assetFolder_.find('/', start), assetFolder_.size());
      crumb += "  /  " + assetFolder_.substr(start, slash - start);
      start = slash + 1;
    }
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(col::kDim), "%s", assetFilter_.empty() ? crumb.c_str() : "Search results");
    f32 searchW = 200.0f, toolsW = searchW + 2 * ImGui::GetFrameHeight() + (assetGrid_ ? 110.0f : 0.0f) + 12;
    ImGui::SameLine(std::max(ImGui::GetCursorPosX() + 10, ImGui::GetWindowWidth() - toolsW));
    if (assetGrid_) {
      ImGui::SetNextItemWidth(100);
      ImGui::SliderFloat("##size", &assetTile_, 56.0f, 160.0f, "");
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("Thumbnail size");
      ImGui::SameLine(0, 8);
    }
    ImGui::SetNextItemWidth(searchW);
    ImGui::InputTextWithHint("##filter", "Search all files", &assetFilter_);
    ImGui::SameLine(0, 4);
    f32 fh = ImGui::GetFrameHeight();
    if (ui::iconButton("##grid", Icon::Grid, assetGrid_, "Thumbnails", fh, 1.0f)) assetGrid_ = true;
    ImGui::SameLine(0, 0);
    if (ui::iconButton("##list", Icon::List, !assetGrid_, "List", fh, 1.0f)) assetGrid_ = false;
  }

  // What to show: a search over every file, or this folder's subfolders and files.
  struct Item {
    std::string path;
    bool folder;
  };
  std::vector<Item> items;
  if (!assetFilter_.empty()) {
    std::vector<std::pair<int, const std::string*>> hits;
    for (const std::string& f : assetFiles_)
      if (int s = ui::fuzzyScore(assetFilter_, f); s >= 0) hits.push_back({s, &f});
    std::stable_sort(hits.begin(), hits.end(), [](auto& a, auto& b) { return a.first > b.first; });
    for (auto& [s, f] : hits) items.push_back({*f, false});
  } else {
    std::string prefix = assetFolder_.empty() ? "" : assetFolder_ + "/";
    for (const std::string& dir : folders)
      if (dir.rfind(prefix, 0) == 0 && dir.find('/', prefix.size()) == std::string::npos && dir.size() > prefix.size()) items.push_back({dir, true});
    for (const std::string& f : assetFiles_)
      if (f.rfind(prefix, 0) == 0 && f.find('/', prefix.size()) == std::string::npos) items.push_back({f, false});
  }

  ImGui::BeginChild("items");
  ImGui::PushStyleColor(ImGuiCol_Text, col::kFaint);
  ImGui::TextUnformatted("Drag onto the viewport to place, onto an entity to apply, or onto a field. Double-click opens scenes, scripts and prefabs.");
  ImGui::PopStyleColor();
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const f32 spacing = 8.0f, labelH = ImGui::GetTextLineHeight() + 6;
  int columns = std::max(1, (int)((ImGui::GetContentRegionAvail().x + spacing) / (assetTile_ + spacing)));
  for (size_t i = 0; i < items.size(); i++) {
    const std::string& path = items[i].path;
    bool folder = items[i].folder;
    AssetKind kind = folder ? AssetKind::Other : assetKind(path);
    ImGui::PushID(path.c_str());
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImVec2 size = assetGrid_ ? ImVec2(assetTile_, assetTile_ + labelH) : ImVec2(ImGui::GetContentRegionAvail().x, ImGui::GetFrameHeight());
    if (assetGrid_ && i % columns) {
      ImGui::SameLine(0, spacing);
      p = ImGui::GetCursorScreenPos();
    }
    ImGui::InvisibleButton("##item", size);
    testRect((folder ? "folder:" : "asset:") + path);
    bool hovered = ImGui::IsItemHovered(), selected = assetSelected_ == path;
    if (ImGui::IsItemClicked()) assetSelected_ = path;
    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
      if (folder) {
        assetFolder_ = path;
        assetFilter_.clear();
      } else {
        openAsset(path);
      }
    }
    if (!folder && ImGui::BeginDragDropSource()) {
      ImGui::SetDragDropPayload("ACE_ASSET", path.c_str(), path.size() + 1);
      ImGui::TextUnformatted(path.c_str());
      ImGui::EndDragDropSource();
    }
    if (hovered && !folder) ImGui::SetItemTooltip("%s", path.c_str());
    ImVec2 q(p.x + size.x, p.y + size.y);
    if (selected || hovered) dl->AddRectFilled(p, q, selected ? col::kAccentSoft : col::kHover);
    std::string name = folder ? fileName(path) : (kind == AssetKind::Scene || kind == AssetKind::Prefab ? stem(path) : fileName(path));
    if (assetGrid_) {
      // Thumbnail: the image itself (nearest-filtered), otherwise a big type icon.
      ImVec2 a(p.x + 6, p.y + 6), b(q.x - 6, p.y + assetTile_ - 6);
      dl->AddRectFilled(a, b, col::kRaised);
      if (kind == AssetKind::Image) {
        const Texture* t = assets_.texture(path);
        f32 bw = b.x - a.x - 8, bh = b.y - a.y - 8, s = std::min(bw / std::max(1u, t->width), bh / std::max(1u, t->height));
        if (s >= 1.0f) s = floorf(s); // whole-pixel scaling keeps pixel art even
        ImVec2 c((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f), half(t->width * s * 0.5f, t->height * s * 0.5f);
        dl->AddImage(ImGuiRhi::textureId(t->handle), ImVec2(floorf(c.x - half.x), floorf(c.y - half.y)), ImVec2(floorf(c.x - half.x) + half.x * 2, floorf(c.y - half.y) + half.y * 2));
      } else {
        ui::icon(dl, ImVec2((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f), folder ? Icon::Folder : assetIcon(kind), folder ? col::kAccent : assetInk(kind),
                 std::max(2.0f, floorf(assetTile_ / 26.0f)));
      }
      if (!folder) { // type tag, top-left
        std::string tag = assetTag(path);
        f32 ps = fontSize(ui::fonts.pixel);
        ImVec2 ts = ui::fonts.pixel->CalcTextSizeA(ps, FLT_MAX, 0, tag.c_str());
        dl->AddRectFilled(a, ImVec2(a.x + ts.x + 6, a.y + ps + 2), col::kBackdrop);
        dl->AddText(ui::fonts.pixel, ps, ImVec2(a.x + 3, a.y + 2), assetInk(kind), tag.c_str());
      }
      std::string label = fitText(name, size.x - 6);
      f32 lw = ImGui::CalcTextSize(label.c_str()).x;
      dl->AddText(ImVec2(p.x + (size.x - lw) * 0.5f, p.y + assetTile_ - 2), selected ? col::kAccent : col::kText, label.c_str());
    } else {
      f32 cy = p.y + size.y * 0.5f;
      ui::icon(dl, ImVec2(p.x + 10, cy), folder ? Icon::Folder : assetIcon(kind), folder ? col::kAccent : assetInk(kind));
      dl->AddText(ImVec2(p.x + 22, cy - ImGui::GetFontSize() * 0.5f), selected ? col::kAccent : col::kText, (assetFilter_.empty() ? name : path).c_str());
    }
    ImGui::PopID();
  }
  if (items.empty()) ImGui::TextDisabled(assetFilter_.empty() ? "This folder is empty." : "No file matches.");
  ImGui::EndChild();
  ImGui::EndChild();
}

void Editor::drawConsole() {
  size_t counts[3] = {0, 0, 0};
  for (auto& [level, line] : console_) counts[(int)level]++;
  if (ImGui::Button("Clear")) console_.clear();
  static const char* const names[] = {"Info", "Warnings", "Errors"};
  static const ImU32 inks[] = {col::kText, col::kWarn, col::kError};
  for (int i = 0; i < 3; i++) {
    ImGui::SameLine(0, 4);
    std::string label = std::string(names[i]) + "  " + std::to_string(counts[i]);
    if (chip(label.c_str(), consoleShow_[i], "Show or hide these lines", consoleShow_[i] && i && counts[i] ? inks[i] : 0)) consoleShow_[i] = !consoleShow_[i];
  }
  ImGui::SameLine(0, 12);
  ImGui::SetNextItemWidth(std::min(260.0f, ImGui::GetContentRegionAvail().x));
  ImGui::InputTextWithHint("##filter", "Filter lines", &consoleFilter_);
  ImGui::BeginChild("lines", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
  ImGui::PushFont(ui::fonts.mono);
  for (auto& [level, line] : console_) {
    if (!consoleShow_[(int)level]) continue;
    if (!consoleFilter_.empty() && ui::fuzzyScore(consoleFilter_, line) < 0) continue;
    ImGui::PushStyleColor(ImGuiCol_Text, inks[(int)level]);
    ImGui::TextUnformatted(line.c_str());
    ImGui::PopStyleColor();
  }
  ImGui::PopFont();
  if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 4.0f) ImGui::SetScrollHereY(1.0f);
  ImGui::EndChild();
}

} // namespace ace
