#include "shader_graph.h"
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>

namespace ace {

namespace {

bool identStart(char c) { return std::isalpha((unsigned char)c) || c == '_'; }
bool identChar(char c) { return std::isalnum((unsigned char)c) || c == '_'; }

// The text with comments, preprocessor lines and C++-only blocks (#ifdef
// __cplusplus ... #endif, in shader_types.h) blanked out: same length, same
// line breaks, so positions still map to the original line numbers.
std::string codeOnly(const std::string& s) {
  std::string out = s;
  bool lineStart = true, cplusplus = false;
  for (size_t i = 0; i < out.size(); i++) {
    char c = out[i];
    if (lineStart && c == '#') {
      size_t end = out.find('\n', i);
      std::string directive = out.substr(i, (end == std::string::npos ? out.size() : end) - i);
      if (directive.rfind("#ifdef __cplusplus", 0) == 0) cplusplus = true;
      else if (cplusplus && (directive.rfind("#endif", 0) == 0 || directive.rfind("#else", 0) == 0)) cplusplus = false;
    }
    if (cplusplus && c != '\n') {
      out[i] = ' ';
      continue;
    }
    if (c == '/' && i + 1 < out.size() && out[i + 1] == '/') {
      while (i < out.size() && out[i] != '\n') out[i++] = ' ';
      lineStart = true;
      continue;
    }
    if (c == '/' && i + 1 < out.size() && out[i + 1] == '*') {
      size_t end = out.find("*/", i + 2);
      end = end == std::string::npos ? out.size() : end + 2;
      for (; i < end; i++)
        if (out[i] != '\n') out[i] = ' ';
      i--;
      continue;
    }
    if (lineStart && c == '#') {
      while (i < out.size() && out[i] != '\n') out[i++] = ' ';
      lineStart = true;
      continue;
    }
    if (c == '\n') lineStart = true;
    else if (!std::isspace((unsigned char)c)) lineStart = false;
  }
  return out;
}

int lineAt(const std::string& s, size_t pos) { return 1 + (int)std::count(s.begin(), s.begin() + (long)std::min(pos, s.size()), '\n'); }

std::string squeeze(std::string s) { // one line, single spaces
  std::string out;
  for (char c : s) {
    if (std::isspace((unsigned char)c)) {
      if (!out.empty() && out.back() != ' ') out += ' ';
    } else out += c;
  }
  while (!out.empty() && out.back() == ' ') out.pop_back();
  return out;
}

// The last identifier in `s` before position `end`.
std::string lastIdent(const std::string& s, size_t end) {
  size_t e = end;
  while (e > 0 && !identChar(s[e - 1])) e--;
  size_t b = e;
  while (b > 0 && identChar(s[b - 1])) b--;
  return s.substr(b, e - b);
}

std::vector<std::string> includesOf(const std::string& text) {
  std::vector<std::string> out;
  std::istringstream in(text);
  std::string line;
  while (std::getline(in, line)) {
    size_t p = line.find_first_not_of(" \t");
    if (p == std::string::npos || line.compare(p, 8, "#include") != 0) continue;
    size_t a = line.find('"', p), b = a == std::string::npos ? a : line.find('"', a + 1);
    if (b != std::string::npos) out.push_back(line.substr(a + 1, b - a - 1));
  }
  return out;
}

struct Body {
  int node;
  std::string code;
};

// Adds the top-level functions and resources of one file.
void parseFile(const ShaderFile& file, bool isMain, ShaderGraph& g, std::vector<Body>& bodies) {
  std::string code = codeOnly(file.text);
  size_t start = 0; // where the current top-level declaration began
  for (size_t i = 0; i < code.size(); i++) {
    char c = code[i];
    if (c != '{' && c != ';') continue;
    std::string head = code.substr(start, i - start);
    size_t headStart = start + (head.find_first_not_of(" \t\r\n") == std::string::npos ? 0 : head.find_first_not_of(" \t\r\n"));
    std::string text = squeeze(head);
    if (c == ';') {
      // A resource: `[[vk::binding(b, s)]] Type name : register(...)`.
      if (text.find("register(") != std::string::npos) {
        size_t colon = text.rfind(" : register(");
        std::string decl = colon == std::string::npos ? text : text.substr(0, colon);
        size_t attr = decl.find("]] ");
        if (attr != std::string::npos) decl = decl.substr(attr + 3);
        ShaderNode n{ShaderNode::Kind::Resource, lastIdent(decl, decl.size()), text.substr(text.find("]] ") == std::string::npos ? 0 : text.find("]] ") + 3),
                     file.name, lineAt(code, headStart)};
        if (g.find(n.name) < 0) g.nodes.push_back(n);
      }
      start = i + 1;
      continue;
    }
    // '{' at top level: a function, a struct, or a cbuffer. Find the matching '}'.
    int depth = 1;
    size_t j = i + 1;
    for (; j < code.size() && depth > 0; j++) depth += code[j] == '{' ? 1 : code[j] == '}' ? -1 : 0;
    std::string body = j >= i + 2 ? code.substr(i + 1, j - i - 2) : std::string();
    if (text.rfind("cbuffer ", 0) == 0 || text.find(" cbuffer ") != std::string::npos) {
      // `cbuffer Name : register(...) { Type member; }`: the member is what code reads.
      std::string member = squeeze(body);
      size_t semi = member.find(';');
      if (semi != std::string::npos) member = member.substr(0, semi);
      ShaderNode n{ShaderNode::Kind::Resource, lastIdent(member, member.size()), squeeze(text.substr(text.find("cbuffer"))) + " { " + member + "; }",
                   file.name, lineAt(code, headStart)};
      if (g.find(n.name) < 0) g.nodes.push_back(n);
    } else if (text.find('(') != std::string::npos && text.rfind("struct ", 0) != 0) {
      size_t paren = text.find('(');
      std::string name = lastIdent(text, paren);
      bool entry = isMain && (name == "vsMain" || name == "fsMain");
      int index = g.find(name);
      if (index < 0) { // overloads (float / float3 versions) share one node
        g.nodes.push_back({entry ? ShaderNode::Kind::Entry : ShaderNode::Kind::Function, name, text, file.name, lineAt(code, headStart)});
        index = (int)g.nodes.size() - 1;
      }
      bodies.push_back({index, body});
    }
    i = j - 1;
    start = j;
    // A struct declaration ends with "};": skip the ';' so it does not start a declaration.
    while (start < code.size() && (code[start] == ';' || std::isspace((unsigned char)code[start]))) start++;
    i = start - 1;
  }
}

} // namespace

int ShaderGraph::find(const std::string& name) const {
  for (size_t i = 0; i < nodes.size(); i++)
    if (nodes[i].name == name) return (int)i;
  return -1;
}

std::vector<std::pair<int, int>> ShaderGraph::reachable(int entry) const {
  std::vector<std::pair<int, int>> out;
  if (entry < 0) {
    for (size_t i = 0; i < nodes.size(); i++) out.push_back({(int)i, 0});
    return out;
  }
  std::vector<int> depth(nodes.size(), -1);
  depth[entry] = 0;
  out.push_back({entry, 0});
  for (size_t k = 0; k < out.size(); k++) {
    for (const ShaderEdge& e : edges) {
      if (e.from != out[k].first || depth[e.to] >= 0) continue;
      depth[e.to] = out[k].second + 1;
      out.push_back({e.to, depth[e.to]});
    }
  }
  return out;
}

ShaderGraph parseShader(const std::vector<ShaderFile>& files, const std::string& main) {
  ShaderGraph g;
  std::vector<Body> bodies;
  std::set<std::string> seen;
  // Headers first (depth-first, in include order), then the shader itself.
  std::vector<std::string> order;
  auto visit = [&](auto& self, const std::string& name) -> void {
    if (!seen.insert(name).second) return;
    for (const ShaderFile& f : files)
      if (f.name == name) {
        for (const std::string& inc : includesOf(f.text)) self(self, inc);
        order.push_back(name);
      }
  };
  visit(visit, main);
  for (const std::string& name : order)
    for (const ShaderFile& f : files)
      if (f.name == name) parseFile(f, name == main, g, bodies);

  // Edges: every function name followed by '(' and every resource name in a body.
  std::set<std::pair<int, int>> made;
  for (const Body& b : bodies) {
    const std::string& s = b.code;
    for (size_t i = 0; i < s.size();) {
      if (!identStart(s[i]) || (i > 0 && (identChar(s[i - 1]) || s[i - 1] == '.'))) {
        i++;
        continue;
      }
      size_t e = i;
      while (e < s.size() && identChar(s[e])) e++;
      int target = g.find(s.substr(i, e - i));
      size_t after = s.find_first_not_of(" \t\r\n", e);
      bool call = after != std::string::npos && s[after] == '(';
      if (target >= 0 && target != b.node && (g.nodes[target].kind == ShaderNode::Kind::Resource || call) &&
          made.insert({b.node, target}).second)
        g.edges.push_back({b.node, target});
      i = e;
    }
  }
  return g;
}

std::vector<ShaderFile> loadShaderFolder(const std::string& dir) {
  std::vector<ShaderFile> out;
  std::error_code ec;
  for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
    std::string ext = entry.path().extension().string();
    if (ext != ".hlsl" && ext != ".hlsli" && ext != ".h") continue;
    std::ifstream in(entry.path(), std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    out.push_back({entry.path().filename().string(), text.str()});
  }
  std::sort(out.begin(), out.end(), [](const ShaderFile& a, const ShaderFile& b) { return a.name < b.name; });
  return out;
}

} // namespace ace
