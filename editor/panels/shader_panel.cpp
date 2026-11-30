// Bottom drawer: Shaders tab. One engine shader shown two ways:
//   HLSL  - the source, with line numbers and syntax colors;
//   Graph - what the shader is made of: the entry point (vsMain / fsMain) on
//           the left, the functions it calls to the right (one column per
//           call depth), and the resources they read (constant buffers,
//           textures, buffers) in the last column. Click a node to see its code.
// The graph is built from the HLSL text by shader_graph.cpp, so the two views
// always show the same shader.
#include "../widgets.h"
#include <set>

namespace ace {

using namespace editor_ui; // widgets.h: cards, chips, col (colors), Icon

namespace {

constexpr f32 kNodeW = 250.0f, kNodeH = 54.0f, kColumnGap = 90.0f, kRowGap = 18.0f;

ImU32 kindInk(ShaderNode::Kind k) {
  return k == ShaderNode::Kind::Entry ? col::kAccent : k == ShaderNode::Kind::Resource ? col::kPlay : col::kAxis[2];
}
const char* kindLabel(ShaderNode::Kind k) {
  return k == ShaderNode::Kind::Entry ? "ENTRY" : k == ShaderNode::Kind::Resource ? "RESOURCE" : "FUNCTION";
}

// The longest prefix of `s` (plus "...") that fits in `width` at `fontSize`.
std::string fitWidth(ImFont* font, f32 fontSize, const std::string& s, f32 width) {
  if (font->CalcTextSizeA(fontSize, FLT_MAX, 0, s.c_str()).x <= width) return s;
  std::string t = s;
  while (!t.empty() && font->CalcTextSizeA(fontSize, FLT_MAX, 0, (t + "...").c_str()).x > width) t.pop_back();
  return t + "...";
}

// One line of HLSL as colored runs.
void drawHlslLine(const std::string& line) {
  static const std::set<std::string> keywords = {"if",     "else",   "for",   "while",    "do",       "return", "break", "continue",
                                                 "struct", "static", "const", "in",       "out",      "inout",  "discard", "true",
                                                 "false",  "cbuffer", "register", "nointerpolation"};
  static const std::set<std::string> types = {"void",     "bool",   "int",    "int2",     "int3",     "int4",      "uint",          "uint2",
                                              "uint3",    "uint4",  "float",  "float2",   "float3",   "float4",    "float3x3",      "float4x4",
                                              "Texture2D", "SamplerState", "StructuredBuffer", "ConstantBuffer"};
  auto run = [](const std::string& text, ImU32 ink) {
    if (text.empty()) return;
    ImGui::SameLine(0, 0);
    ImGui::PushStyleColor(ImGuiCol_Text, ink);
    ImGui::TextUnformatted(text.c_str());
    ImGui::PopStyleColor();
  };
  size_t first = line.find_first_not_of(" \t");
  if (first != std::string::npos && line[first] == '#') return run(line, col::kPlay); // preprocessor
  for (size_t i = 0; i < line.size();) {
    char c = line[i];
    if (c == '/' && i + 1 < line.size() && line[i + 1] == '/') return run(line.substr(i), col::kFaint); // comment to the end
    size_t j = i + 1;
    ImU32 ink = col::kText;
    if (std::isalpha((unsigned char)c) || c == '_') {
      while (j < line.size() && (std::isalnum((unsigned char)line[j]) || line[j] == '_')) j++;
      std::string word = line.substr(i, j - i);
      if (keywords.count(word)) ink = col::kAccent;
      else if (types.count(word)) ink = col::kAxis[2];
      else if (word.rfind("SV_", 0) == 0) ink = col::kAxis[1];
    } else if (std::isdigit((unsigned char)c)) {
      while (j < line.size() && (std::isalnum((unsigned char)line[j]) || line[j] == '.')) j++;
      ink = col::kWarn;
    } else if (c == '[' && i + 1 < line.size() && line[i + 1] == '[') { // [[vk::binding(...)]]
      size_t end = line.find("]]", i);
      j = end == std::string::npos ? line.size() : end + 2;
      ink = col::kDim;
    } else {
      while (j < line.size() && !std::isalnum((unsigned char)line[j]) && line[j] != '_' && line[j] != '/' && line[j] != '[') j++;
    }
    run(line.substr(i, j - i), ink);
    i = j;
  }
}

} // namespace

void Editor::openShaderFile(int index) {
  ShaderPanel& p = shaders_;
  p.file = index;
  p.parsed = parseShader(p.files, p.files[index].name);
  p.shownFile = p.files[index].name;
  p.entry = p.parsed.find("fsMain");
  if (p.entry < 0) p.entry = p.parsed.find("vsMain");
  p.pan = ImVec2(20, 20);
  p.zoom = 1.0f;
}

void Editor::drawShaders() {
  ShaderPanel& p = shaders_;
  if (p.files.empty()) {
    p.files = loadShaderFolder(std::string(ACE_SOURCE_DIR) + "/engine/shaders");
    for (size_t i = 0; i < p.files.size(); i++)
      if (p.files[i].name == "mesh.hlsl") openShaderFile((int)i);
    if (p.file < 0 && !p.files.empty()) openShaderFile(0);
  }
  if (p.files.empty()) {
    ImGui::TextDisabled("No shader sources found in %s/engine/shaders.", ACE_SOURCE_DIR);
    return;
  }

  // Toolbar: file, view, and (graph) the entry point to start from.
  ImGui::SetNextItemWidth(220);
  if (ImGui::BeginCombo("##shader", p.files[p.file].name.c_str())) {
    for (size_t i = 0; i < p.files.size(); i++)
      if (ImGui::Selectable(p.files[i].name.c_str(), (int)i == p.file)) openShaderFile((int)i);
    ImGui::EndCombo();
  }
  ImGui::SameLine(0, 12);
  if (chip("HLSL", !p.graph, "The shader's source")) p.graph = false;
  ImGui::SameLine(0, 4);
  if (chip("GRAPH", p.graph, "Entry point, the functions it calls and the resources they read")) p.graph = true;
  if (p.graph) {
    ImGui::SameLine(0, 12);
    for (const char* name : {"vsMain", "fsMain"}) {
      int node = p.parsed.find(name);
      if (node < 0) continue;
      if (chip(name, p.entry == node, "Start the graph here")) p.entry = node;
      ImGui::SameLine(0, 4);
    }
    if (chip("ALL", p.entry < 0, "Every function and resource in the file and its includes")) p.entry = -1;
    ImGui::SameLine(0, 12);
    ImGui::TextDisabled("drag to pan, wheel to zoom, click a node for its code");
  } else if (p.shownFile != p.files[p.file].name) {
    ImGui::SameLine(0, 12);
    if (chip(("Back to " + p.files[p.file].name).c_str(), false)) p.shownFile = p.files[p.file].name;
  }
  if (p.graph) drawShaderGraph();
  else drawShaderSource();
}

void Editor::drawShaderSource() {
  ShaderPanel& p = shaders_;
  const ShaderFile* file = nullptr;
  for (const ShaderFile& f : p.files)
    if (f.name == p.shownFile) file = &f;
  if (!file) return;
  std::vector<std::string> lines;
  for (size_t a = 0, b; a <= file->text.size(); a = b + 1) {
    b = file->text.find('\n', a);
    if (b == std::string::npos) b = file->text.size();
    lines.push_back(file->text.substr(a, b - a));
  }
  ImGui::BeginChild("hlsl", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
  ImGui::PushFont(ui::fonts.mono);
  f32 lineH = ImGui::GetTextLineHeightWithSpacing();
  if (p.scrollToLine > 0) {
    ImGui::SetScrollY(std::max(0.0f, (p.scrollToLine - 1) * lineH - ImGui::GetWindowHeight() * 0.3f));
    p.highlightLine = p.scrollToLine;
    p.scrollToLine = 0;
  }
  ImGuiListClipper clipper; // only the visible lines are drawn
  clipper.Begin((int)lines.size(), lineH);
  while (clipper.Step()) {
    for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; i++) {
      if (i + 1 == p.highlightLine) {
        ImVec2 a = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddRectFilled(a, ImVec2(a.x + 4000, a.y + lineH), col::kAccentSoft);
      }
      ImGui::PushStyleColor(ImGuiCol_Text, col::kFaint);
      ImGui::Text("%4d  ", i + 1);
      ImGui::PopStyleColor();
      drawHlslLine(lines[i]);
    }
  }
  ImGui::PopFont();
  ImGui::EndChild();
}

void Editor::drawShaderGraph() {
  ShaderPanel& p = shaders_;
  const ShaderGraph& g = p.parsed;
  ImVec2 origin = ImGui::GetCursorScreenPos(), avail = ImGui::GetContentRegionAvail();
  if (avail.x < 50 || avail.y < 50) return;
  ImGui::InvisibleButton("##graph", avail, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
  bool hovered = ImGui::IsItemHovered();
  ImGuiIO& io = ImGui::GetIO();
  if (ImGui::IsItemActive() && (ImGui::IsMouseDragging(ImGuiMouseButton_Left) || ImGui::IsMouseDragging(ImGuiMouseButton_Right) ||
                                ImGui::IsMouseDragging(ImGuiMouseButton_Middle))) {
    p.pan.x += io.MouseDelta.x;
    p.pan.y += io.MouseDelta.y;
  }
  if (hovered && io.MouseWheel != 0.0f) { // zoom about the mouse
    f32 z = glm::clamp(p.zoom * powf(1.1f, io.MouseWheel), 0.3f, 2.5f);
    ImVec2 m(io.MousePos.x - origin.x, io.MousePos.y - origin.y);
    p.pan.x = m.x - (m.x - p.pan.x) * z / p.zoom;
    p.pan.y = m.y - (m.y - p.pan.y) * z / p.zoom;
    p.zoom = z;
  }

  // Layout: functions in columns by call depth, resources in the last column.
  std::vector<std::pair<int, int>> shown = g.reachable(p.entry);
  int functionColumns = 0;
  for (auto [node, depth] : shown)
    if (g.nodes[node].kind != ShaderNode::Kind::Resource) functionColumns = std::max(functionColumns, depth + 1);
  std::vector<int> rows(functionColumns + 1, 0);
  std::vector<ImVec2> at(g.nodes.size(), ImVec2(-1e9f, -1e9f));
  for (auto [node, depth] : shown) {
    int column = g.nodes[node].kind == ShaderNode::Kind::Resource ? functionColumns : (p.entry < 0 ? 0 : depth);
    if (p.entry < 0) column = g.nodes[node].kind == ShaderNode::Kind::Resource ? 1 : 0;
    at[node] = ImVec2(column * (kNodeW + kColumnGap), rows[column]++ * (kNodeH + kRowGap));
  }
  auto screen = [&](ImVec2 v) { return ImVec2(origin.x + p.pan.x + v.x * p.zoom, origin.y + p.pan.y + v.y * p.zoom); };

  ImDrawList* dl = ImGui::GetWindowDrawList();
  dl->PushClipRect(origin, ImVec2(origin.x + avail.x, origin.y + avail.y), true);
  // Wires: from the right edge of the user to the left edge of what it uses.
  for (const ShaderEdge& e : g.edges) {
    if (at[e.from].x < -1e8f || at[e.to].x < -1e8f) continue;
    ImVec2 a = screen(ImVec2(at[e.from].x + kNodeW, at[e.from].y + kNodeH * 0.5f));
    ImVec2 b = screen(ImVec2(at[e.to].x, at[e.to].y + kNodeH * 0.5f));
    f32 bend = std::max(40.0f, fabsf(b.x - a.x) * 0.5f);
    dl->AddBezierCubic(a, ImVec2(a.x + bend, a.y), ImVec2(b.x - bend, b.y), b, (kindInk(g.nodes[e.to].kind) & 0x00FFFFFF) | 0x90000000, 1.5f * p.zoom);
  }
  // Nodes: a colored title band (kind and name), then the signature and where it lives.
  ImFont* mono = ui::fonts.mono;
  f32 fs = mono->FontSize * io.FontGlobalScale * p.zoom;
  int clicked = -1;
  for (auto [node, depth] : shown) {
    const ShaderNode& n = g.nodes[node];
    ImVec2 a = screen(at[node]), b = screen(ImVec2(at[node].x + kNodeW, at[node].y + kNodeH));
    bool over = hovered && io.MousePos.x >= a.x && io.MousePos.x <= b.x && io.MousePos.y >= a.y && io.MousePos.y <= b.y;
    f32 band = 20.0f * p.zoom, pad = 6.0f * p.zoom, inner = (kNodeW - 12.0f) * p.zoom;
    dl->AddRectFilled(a, b, over ? col::kHover : col::kRaised, 3.0f * p.zoom);
    dl->AddRectFilled(a, ImVec2(b.x, a.y + band), kindInk(n.kind), 3.0f * p.zoom, ImDrawFlags_RoundCornersTop);
    std::string title = std::string(kindLabel(n.kind)) + "  " + n.name;
    dl->AddText(mono, fs, ImVec2(a.x + pad, a.y + (band - fs) * 0.5f), col::kBackdrop, fitWidth(mono, fs, title, inner).c_str());
    dl->AddText(mono, fs * 0.85f, ImVec2(a.x + pad, a.y + band + 4 * p.zoom), col::kText, fitWidth(mono, fs * 0.85f, n.detail, inner).c_str());
    std::string where = n.file + ":" + std::to_string(n.line);
    dl->AddText(mono, fs * 0.8f, ImVec2(a.x + pad, a.y + band + 4 * p.zoom + fs), col::kFaint, where.c_str());
    if (over) {
      dl->AddRect(a, b, col::kAccent, 3.0f * p.zoom, 0, 1.5f);
      ImGui::SetTooltip("%s\n%s:%d\nclick: show the code", n.detail.c_str(), n.file.c_str(), n.line);
      bool click = ImGui::IsMouseReleased(ImGuiMouseButton_Left) && io.MouseDragMaxDistanceSqr[ImGuiMouseButton_Left] < 16.0f; // not a pan
      if (click) clicked = node;
    }
  }
  dl->PopClipRect();
  if (clicked >= 0) {
    p.graph = false;
    p.shownFile = g.nodes[clicked].file;
    p.scrollToLine = g.nodes[clicked].line;
  }
}

} // namespace ace
