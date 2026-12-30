#pragma once
#include <string>

#include "nlohmann/json.hpp"

namespace pl::footsteps {
// Registers a content.json "Footsteps" change (see docs in footsteps.cpp). Later mods override
// earlier ones. GAME THREAD ONLY. Returns false if no sound could be loaded.
bool Register(const std::string& modName, const std::wstring& modDir, const nlohmann::ordered_json& change);

// Plays steps for the local player; called from the game-thread tick.
void Tick();

// Console: describes the ground under the player and which sound type it maps to.
std::string DescribeGround();
}  // namespace pl::footsteps
