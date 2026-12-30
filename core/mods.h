#pragma once
#include <string>
#include <vector>

namespace pl::mods {
// Reads every Mods\<Name>\mod.json and loads enabled C++ mods. GAME THREAD ONLY.
void LoadAll(const std::wstring& loaderDir);
// One line per installed mod (name, version, author, parts, state) for the console.
std::vector<std::string> Describe();
}  // namespace pl::mods
