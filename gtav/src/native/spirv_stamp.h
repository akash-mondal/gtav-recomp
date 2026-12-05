// SPIR-V made by an older shader translation is thrown away and translated again on use.
// kSpirvStamp changes with every change to what a shader translates to (xenosrecomp-gtav.patch,
// constant_array_fix.h, the DXC arguments); the stamp file sits in the SPIR-V folder. Shared by the
// game (shader_compiler.cpp) and the launcher's phone shader translation (loader/src/install.cpp).
#pragma once

#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

namespace gtav::native {

// 0.6.0: co-issued ALU ops read their sources first (#26), pixel constants to c255 and constant
// arrays widened to their declared size (#62).
inline constexpr char kSpirvStamp[] = "spirv-0.6.0-1";

// True when `dir` holds SPIR-V of an older translation (it is then emptied and stamped). An empty
// or new folder is only stamped.
inline bool RefreshSpirvDir(const std::filesystem::path& dir) {
  namespace fs = std::filesystem;
  std::error_code ec;
  fs::create_directories(dir, ec);
  const fs::path stamp = dir / "translation.txt";
  std::string have;
  if (std::ifstream in{stamp}) std::getline(in, have);
  if (have == kSpirvStamp) return false;
  bool removed = false;
  for (fs::directory_iterator it{dir, ec}, end; !ec && it != end; it.increment(ec)) {
    const fs::path& p = it->path();
    const auto ext = p.extension();
    if (ext == ".spv" || ext == ".indirect" || ext == ".tmp") removed |= fs::remove(p, ec);
  }
  std::ofstream{stamp, std::ios::trunc} << kSpirvStamp << "\n";
  return removed;
}

}  // namespace gtav::native
