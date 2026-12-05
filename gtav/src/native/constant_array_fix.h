// gtav - widen XenosRecomp's constant-array accessors to the array they declare.
//
// XenosRecomp bounds a constant array's accessor by the register count in the shader's constant
// table, which can be smaller than the array it declares: GTA V's sun passes declare
// deferredLightParams[4] (c223-c226) with a count of 1, so deferredLightParams(1) (sun direction)
// and (3) (sun colour) read 0.0. No direct sunlight reached the scene and the sun-shadow mask had
// nothing to darken. The registers are uploaded (the renderer copies what the microcode reads),
// so the accessor is widened to the declared size.
//
// Shared by the game's shader compiler (shader_compiler.cpp) and the launcher's phone shader
// translation (loader/src/install.cpp), so both produce the same SPIR-V.

#pragma once

#include <regex>
#include <string>

namespace gtav::native {

// Returns true if `text` changed.
inline bool WidenConstantArrays(std::string& text) {
  static const std::regex decl(R"(float4 (\w+)\[(\d+)\] : packoffset\(c\d+\);)");
  std::string out = text;
  for (auto it = std::sregex_iterator(text.begin(), text.end(), decl); it != std::sregex_iterator(); ++it) {
    const std::string name = (*it)[1];
    const int size = std::stoi((*it)[2]);
    const std::regex bound("(#define " + name + R"(\(INDEX\) select\(\(INDEX\) < )(\d+)(, .*?min\(INDEX, )(\d+)\))");
    std::string widened;
    auto last = out.cbegin();
    bool changed = false;
    for (auto m = std::sregex_iterator(out.begin(), out.end(), bound); m != std::sregex_iterator(); ++m) {
      // Some bounds are a wrapped negative count (4294967291): 64-bit parse, and those are wide already.
      if (std::stoull((*m)[2]) >= static_cast<unsigned long long>(size)) continue;
      widened.append(last, (*m)[0].first);
      widened += (*m)[1].str() + std::to_string(size) + (*m)[3].str() + std::to_string(size - 1) + ")";
      last = (*m)[0].second;
      changed = true;
    }
    if (!changed) continue;
    widened.append(last, out.cend());
    out = std::move(widened);
  }
  if (out == text) return false;
  text = std::move(out);
  return true;
}

}  // namespace gtav::native
