#pragma once
// Data table rows and engine-owned strings (API v6).
#include <string>

#include "engine.h"

namespace pl::datatable {
// Adds a row to a UDataTable (or returns the existing one). The new row is zero-filled memory from
// the game's allocator, sized for the table's row struct. Returns null on failure. GAME THREAD ONLY.
void* AddRow(ue::UObject* table, const std::string& rowName);
// Replaces the text of an FString with memory from the game's allocator. Returns false on failure.
bool WriteFString(void* fstring, const std::string& utf8);
// Appends count zero-filled elements to a TArray using the game's allocator. Returns the first new element.
void* ArrayAdd(void* tarray, int elementSize, int count);
}  // namespace pl::datatable
