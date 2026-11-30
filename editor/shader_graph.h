// Reads an HLSL shader for the editor's Shaders panel, which shows the same
// shader two ways: as its HLSL text, and as a graph of what it is made of
// (entry points, the functions they call, the resources each one reads).
//
// Not a compiler: it finds top-level declarations by brace depth and calls by
// name, which is exact for AceEngine's shaders (plain HLSL, no macros that
// define functions). The graph is generated from the text every time, so the
// two views can never disagree.
#pragma once
#include "core/base.h"

namespace ace {

struct ShaderFile {
  std::string name; // file name, e.g. "pathtrace.hlsl"
  std::string text;
};

struct ShaderNode {
  enum class Kind { Entry, Function, Resource };
  Kind kind = Kind::Function;
  std::string name;
  std::string detail; // a function's signature; a resource's type and register
  std::string file;   // where it is declared (the shader or an included header)
  int line = 0;       // 1-based line of the declaration in `file`
};

// `from` uses `to`: calls the function, or reads the resource.
struct ShaderEdge {
  int from = 0, to = 0;
};

struct ShaderGraph {
  std::vector<ShaderNode> nodes;
  std::vector<ShaderEdge> edges;
  int find(const std::string& name) const; // node index, or -1
  // Nodes reachable from `entry` (itself first), in breadth-first order, with
  // their distance from it. All nodes, at depth 0, when entry is -1.
  std::vector<std::pair<int, int>> reachable(int entry) const;
};

// `files` holds the shader and every header it may include; `main` names the
// shader. Includes are followed by file name (each file parsed once).
ShaderGraph parseShader(const std::vector<ShaderFile>& files, const std::string& main);

// The .hlsl, .hlsli and .h files of a folder, sorted by name.
std::vector<ShaderFile> loadShaderFolder(const std::string& dir);

} // namespace ace
