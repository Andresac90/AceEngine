// Right card: Palette tab (ramp editor, live GPU preview, save to PNG).
#include "../widgets.h"

namespace ace {

using namespace editor_ui; // widgets.h: cards, chips, col (colors), Icon

// ------------------------------------------------------------- palette

// The palette image as rows of colors (each row is a ramp, darkest first).
// Edits apply to the GPU texture at once; Save writes the PNG.
void Editor::loadPalette() {
  palettePath_ = scene_.settings.palette;
  paletteRows_.clear();
  paletteDirty_ = false;
  if (palettePath_.empty()) return;
  const Texture* t = assets_.texture(palettePath_);
  for (u32 y = 0; y < t->height; y++) {
    std::vector<vec4> row;
    for (u32 x = 0; x < t->width; x++) {
      const u8* p = &t->pixels[((size_t)y * t->width + x) * 4];
      if (p[3] < 128) break; // a transparent texel ends the ramp
      row.push_back(vec4(p[0], p[1], p[2], 255) / 255.0f);
    }
    paletteRows_.push_back(row);
  }
}

void Editor::applyPalette() {
  u32 width = 1;
  for (const auto& row : paletteRows_) width = std::max(width, (u32)row.size());
  u32 height = std::max<u32>(1, (u32)paletteRows_.size());
  std::vector<u8> pixels((size_t)width * height * 4, 0);
  for (u32 y = 0; y < paletteRows_.size(); y++)
    for (u32 x = 0; x < paletteRows_[y].size(); x++)
      for (int c = 0; c < 4; c++) pixels[((size_t)y * width + x) * 4 + c] = (u8)(glm::clamp(paletteRows_[y][x][c], 0.0f, 1.0f) * 255.0f + 0.5f);
  if (assets_.setTexturePixels(palettePath_, width, height, pixels.data())) {
    renderer_.clearTextureCaches();
    app_.device->waitIdle();
    ui_->forgetAllTextures(); // the old texture's id can come back for another one
  }
  paletteDirty_ = true;
}

bool Editor::savePalette() {
  const Texture* t = assets_.texture(palettePath_);
  if (!savePng(project_.path(palettePath_), t->width, t->height, t->pixels.data())) {
    ACE_ERROR("could not write %s", palettePath_.c_str());
    return false;
  }
  paletteDirty_ = false;
  ACE_INFO("saved %s", palettePath_.c_str());
  return true;
}

void Editor::createPalette() {
  // A new file (never overwrite an existing image), with four starter ramps.
  std::string path = "assets/palette.png";
  for (int n = 2; std::filesystem::exists(project_.path(path)); n++) path = "assets/palette_" + std::to_string(n) + ".png";
  std::error_code ec;
  std::filesystem::create_directories(std::filesystem::path(project_.path(path)).parent_path(), ec);
  static const u8 ramps[4][5][3] = {
      {{31, 59, 58}, {44, 90, 63}, {63, 125, 67}, {98, 160, 74}, {156, 195, 90}},     // green
      {{58, 42, 51}, {90, 61, 58}, {125, 90, 68}, {166, 125, 85}, {207, 167, 111}},   // earth
      {{43, 42, 61}, {71, 74, 94}, {107, 112, 131}, {149, 154, 166}, {196, 200, 200}}, // stone
      {{61, 90, 156}, {91, 132, 196}, {134, 176, 223}, {184, 214, 238}, {230, 242, 247}}, // sky
  };
  std::vector<u8> pixels;
  for (auto& ramp : ramps)
    for (auto& c : ramp) pixels.insert(pixels.end(), {c[0], c[1], c[2], 255});
  if (!savePng(project_.path(path), 5, 4, pixels.data())) {
    ACE_ERROR("could not write %s", path.c_str());
    return;
  }
  scene_.settings.palette = path;
  commit();
  loadPalette();
  assetsRefreshed_ = -10.0;
}

void Editor::drawPalette() {
  if (scene_.settings.palette != palettePath_) loadPalette();
  if (palettePath_.empty()) {
    ImGui::Dummy(ImVec2(0, 10));
    ImGui::TextWrapped("This scene has no palette. With one, every color on screen snaps to it, and "
                       "ramp shading steps along its rows.");
    if (ImGui::Button("Create palette")) createPalette();
    return;
  }
  ImGui::TextUnformatted(palettePath_.c_str());
  if (paletteDirty_) {
    ImGui::SameLine();
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(col::kAccent), "unsaved");
  }
  ImGui::PushStyleColor(ImGuiCol_Text, col::kFaint);
  ImGui::TextWrapped("Each row is a ramp, darkest on the left. Click a swatch to edit it.");
  ImGui::PopStyleColor();
  bool changed = false;
  int removeRow = -1;
  const f32 swatch = 26.0f;
  for (int r = 0; r < (int)paletteRows_.size(); r++) {
    ImGui::PushID(r);
    auto& row = paletteRows_[r];
    for (int c = 0; c < (int)row.size(); c++) {
      ImGui::PushID(c);
      if (c > 0) ImGui::SameLine(0.0f, 2.0f);
      changed |= ImGui::ColorEdit3("##c", &row[c].x, ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel | ImGuiColorEditFlags_NoBorder);
      ImGui::PopID();
    }
    ImGui::SameLine(0, 8);
    if (ui::iconButton("##add", Icon::Plus, false, "Add a color to this ramp", swatch * 0.8f, 1.0f)) {
      row.push_back(row.empty() ? vec4(0.5f, 0.5f, 0.5f, 1.0f) : row.back());
      changed = true;
    }
    ImGui::SameLine(0, 0);
    if (ui::iconButton("##remove", Icon::Close, false, "Remove the last color", swatch * 0.8f, 1.0f) && !row.empty()) {
      row.pop_back();
      changed = true;
      if (row.empty()) removeRow = r;
    }
    ImGui::PopID();
  }
  if (removeRow >= 0) paletteRows_.erase(paletteRows_.begin() + removeRow);
  ImGui::Dummy(ImVec2(0, 4));
  if (ImGui::Button("Add ramp")) {
    paletteRows_.push_back({vec4(0.2f, 0.2f, 0.25f, 1), vec4(0.45f, 0.45f, 0.5f, 1), vec4(0.75f, 0.75f, 0.78f, 1)});
    changed = true;
  }
  ImGui::SameLine();
  ImGui::BeginDisabled(!paletteDirty_ && !changed);
  if (ImGui::Button("Save")) savePalette();
  ImGui::SameLine();
  if (ImGui::Button("Revert")) {
    reloadAssets(); // re-reads every file, including the palette
    loadPalette();
  }
  ImGui::EndDisabled();
  if (changed) applyPalette();
}

} // namespace ace
