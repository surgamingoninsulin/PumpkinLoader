#pragma once
#include <string>

namespace pl::content {
// Reads <modDir>\content.json (Content Patcher style) and registers its changes.
// GAME THREAD ONLY. Format:
// {
//   "Changes": [
//     { "Action": "ReplaceTexture", "Target": "/Game/Textures/Icons/Crops/Potato.Potato",
//       "FromFile": "assets/potato.png" }
//   ]
// }
void LoadMod(const std::string& modName, const std::wstring& modDir);
}  // namespace pl::content
