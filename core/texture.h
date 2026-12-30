#pragma once
#include <string>

namespace pl::texture {
// Registers a replacement: whenever the texture at `texturePath` (e.g.
// /Game/Textures/Icons/Crops/Potato.Potato) is loaded, the game draws `pngFile` instead.
// Any size works; mipmaps are generated. A later call for the same texture wins.
// `owner` is a mod name for the log. GAME THREAD ONLY. Returns false if the PNG can't be read.
bool Replace(const std::string& texturePath, const std::wstring& pngFile, const std::string& owner);

// Applies pending replacements; called from the game-thread tick (cheap when nothing changed).
void Tick();
}  // namespace pl::texture
