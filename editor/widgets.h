// Editor-internal: the small widgets, layout constants and file helpers that
// several panels share (cards, tabs, chips, asset kinds, field copy/compare).
// Not part of the engine; only editor/*.cpp and editor/panels/*.cpp include it.
#pragma once
#include "editor.h"
#include "ui_text.h"

#include <algorithm>
#include <cfloat>
#include <cstring>
#include <filesystem>
#include <imgui_internal.h>
#include <imgui_stdlib.h>

namespace ace::editor_ui {

namespace col = ui::color;
using ui::Icon;

inline std::vector<Entity> orderedEntities(Scene& scene) {
  std::vector<Entity> out;
  for (Entity e : scene.reg.view<Name>()) out.push_back(e);
  std::sort(out.begin(), out.end());
  return out;
}

inline bool endsWith(const std::string& s, const char* suffix) {
  size_t n = strlen(suffix);
  return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

inline constexpr f32 kGap = 10.0f;     // between the floating cards and the window edges
inline constexpr f32 kTitleH = 24.0f;  // a card's title row
inline constexpr size_t kGroupMin = 3; // identical leaf siblings folded into one Scene row from this many
inline const ImGuiWindowFlags kCardFlags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoMove |
                                    ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBackground;
inline const ImGuiWindowFlags kFloatFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
                                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBackground |
                                     ImGuiWindowFlags_NoNav;
inline const char* const kCreateLabels[] = {"Empty", "Block", "Cube", "Sphere", "Plane", "Sprite", "Camera", "Light", "Point light"};

inline f32 fontSize(ImFont* f) { return f->FontSize * ImGui::GetIO().FontGlobalScale; }

inline void cardBackground() {
  ImVec2 p = ImGui::GetWindowPos(), s = ImGui::GetWindowSize();
  ui::card(ImGui::GetWindowDrawList(), p, ImVec2(p.x + s.x, p.y + s.y));
}

// A pixel-font title (and an optional dim note) filling a title row.
inline void cardTitle(const char* title, const char* note) {
  ImVec2 p = ImGui::GetCursorScreenPos();
  ImDrawList* dl = ImGui::GetWindowDrawList();
  f32 ps = fontSize(ui::fonts.pixel);
  dl->AddText(ui::fonts.pixel, ps, ImVec2(p.x + 2, p.y + (kTitleH - ps) * 0.5f + 1), col::kText, title);
  f32 w = ui::fonts.pixel->CalcTextSizeA(ps, FLT_MAX, 0, title).x + 2;
  if (note) dl->AddText(ImVec2(p.x + w + 10, p.y + (kTitleH - ImGui::GetFontSize()) * 0.5f), col::kFaint, note);
  ImGui::Dummy(ImVec2(w, kTitleH));
}

// A tab drawn as pixel-font text, underlined in the accent color when active.
inline bool tabButton(const char* label, bool on, ImU32 ink = 0) {
  ImFont* font = ui::fonts.pixel;
  f32 fs = fontSize(font);
  ImVec2 ts = font->CalcTextSizeA(fs, FLT_MAX, 0, label);
  ImVec2 p = ImGui::GetCursorScreenPos();
  bool pressed = ImGui::InvisibleButton(label, ImVec2(ts.x + 16, kTitleH));
  bool hovered = ImGui::IsItemHovered();
  ImDrawList* dl = ImGui::GetWindowDrawList();
  dl->AddText(font, fs, ImVec2(p.x + 8, p.y + (kTitleH - fs) * 0.5f + 1), ink ? ink : on ? col::kAccent : hovered ? col::kText : col::kDim, label);
  if (on) dl->AddRectFilled(ImVec2(p.x + 8, p.y + kTitleH - 2), ImVec2(p.x + 8 + ts.x, p.y + kTitleH), col::kAccent);
  return pressed;
}

// A text toggle: accent text on a soft accent background when on.
inline bool chip(const char* label, bool on, const char* tip = nullptr, ImU32 ink = 0) {
  ImVec2 ts = ImGui::CalcTextSize(label, nullptr, true);
  f32 h = ImGui::GetFrameHeight();
  ImVec2 p = ImGui::GetCursorScreenPos();
  bool pressed = ImGui::InvisibleButton(label, ImVec2(ts.x + 16, h));
  bool hovered = ImGui::IsItemHovered();
  ImDrawList* dl = ImGui::GetWindowDrawList();
  if (on || hovered) dl->AddRectFilled(p, ImVec2(p.x + ts.x + 16, p.y + h), on ? col::kAccentSoft : col::kHover);
  ImU32 text = ink ? ink : on ? col::kAccent : hovered ? col::kText : col::kDim;
  dl->AddText(ImVec2(p.x + 8, p.y + (h - ImGui::GetFontSize()) * 0.5f), text, label, ImGui::FindRenderedTextEnd(label));
  if (tip && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("%s", tip);
  return pressed;
}
inline f32 chipWidth(const char* label) { return ImGui::CalcTextSize(label, nullptr, true).x + 16; }

inline std::string fitText(const std::string& s, f32 width) {
  if (ImGui::CalcTextSize(s.c_str()).x <= width) return s;
  std::string t = s;
  while (!t.empty() && ImGui::CalcTextSize((t + "...").c_str()).x > width) t.pop_back();
  return t + "...";
}

inline void toggleDrawer(int& tab, int& last, int which) {
  tab = tab == which ? -1 : which;
  if (tab >= 0) last = tab;
}

enum class AssetKind { Image, Mesh, Scene, Prefab, Script, Audio, Other };
inline AssetKind assetKind(const std::string& f) {
  if (endsWith(f, ".png") || endsWith(f, ".jpg") || endsWith(f, ".jpeg")) return AssetKind::Image;
  if (endsWith(f, ".gltf") || endsWith(f, ".glb")) return AssetKind::Mesh;
  if (endsWith(f, ".scene.json")) return AssetKind::Scene;
  if (endsWith(f, ".prefab.json")) return AssetKind::Prefab;
  if (endsWith(f, ".lua")) return AssetKind::Script;
  if (endsWith(f, ".wav") || endsWith(f, ".ogg")) return AssetKind::Audio;
  return AssetKind::Other;
}
inline Icon assetIcon(AssetKind k) {
  static const Icon icons[] = {Icon::Image, Icon::Mesh, Icon::Scene, Icon::Prefab, Icon::Script, Icon::File, Icon::File};
  return icons[(int)k];
}
inline ImU32 assetInk(AssetKind k) {
  static const ImU32 inks[] = {col::kAxis[2], col::kAxis[0], col::kPlay, col::kAccent, col::kWarn, col::kDim, col::kFaint};
  return inks[(int)k];
}
inline std::string fileName(const std::string& path) { return path.substr(path.find_last_of('/') + 1); }
inline std::string stem(const std::string& path) {
  std::string name = fileName(path);
  return name.substr(0, name.find('.'));
}
inline std::string assetTag(const std::string& f) { // "PNG", "SCENE", ...
  AssetKind k = assetKind(f);
  if (k == AssetKind::Scene) return "SCENE";
  if (k == AssetKind::Prefab) return "PREFAB";
  std::string name = fileName(f), ext = name.find('.') == std::string::npos ? "" : name.substr(name.find_last_of('.') + 1);
  for (char& c : ext) c = (char)toupper((unsigned char)c);
  return ext;
}

inline size_t fieldBytes(FieldType t) {
  switch (t) {
    case FieldType::Bool: return sizeof(bool);
    case FieldType::Int: return sizeof(int);
    case FieldType::Float: return sizeof(f32);
    case FieldType::Vec2: return sizeof(vec2);
    case FieldType::Vec3:
    case FieldType::Color3: return sizeof(vec3);
    case FieldType::Color4: return sizeof(vec4);
    case FieldType::Quat: return sizeof(quat);
    default: return 0;
  }
}
inline bool fieldEquals(const Field& f, const u8* a, const u8* b) {
  if (f.type == FieldType::String || f.type == FieldType::Asset) return *(const std::string*)a == *(const std::string*)b;
  return memcmp(a, b, fieldBytes(f.type)) == 0;
}
inline void fieldCopy(const Field& f, u8* dst, const u8* src) {
  if (f.type == FieldType::String || f.type == FieldType::Asset) *(std::string*)dst = *(const std::string*)src;
  else memcpy(dst, src, fieldBytes(f.type));
}

// A default-constructed component of `type`, for the reset buttons.
inline const void* componentDefaults(const ComponentType& type) {
  static entt::registry registry;
  static std::map<std::string, Entity> made;
  auto [it, fresh] = made.try_emplace(type.name, kNoEntity);
  if (fresh) {
    it->second = registry.create();
    type.add(registry, it->second);
  }
  return type.get(registry, it->second);
}

// N drag fields side by side, each with an X/Y/Z color strip.
inline bool dragAxes(f32* v, int n, f32 speed, f32 width, bool& done) {
  bool changed = false;
  const f32 gap = 3.0f, w = (width - gap * (n - 1)) / n;
  for (int i = 0; i < n; i++) {
    ImGui::PushID(i);
    if (i) ImGui::SameLine(0, gap);
    ImVec2 a = ImGui::GetCursorScreenPos();
    ImGui::SetNextItemWidth(w);
    changed |= ImGui::DragFloat("##axis", &v[i], speed, 0.0f, 0.0f, "%.4g");
    done |= ImGui::IsItemDeactivatedAfterEdit();
    ImGui::GetWindowDrawList()->AddRectFilled(a, ImVec2(a.x + 2, a.y + ImGui::GetFrameHeight()), col::kAxis[i]);
    ImGui::PopID();
  }
  return changed;
}


} // namespace ace::editor_ui
