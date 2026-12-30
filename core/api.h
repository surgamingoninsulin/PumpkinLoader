#pragma once
#include "PumpkinLoader/PumpkinLoader.h"

namespace pl {
// The single API table handed to every C++ mod (and used by the Lua module in F3).
const PL_API* GetApi();
}  // namespace pl
