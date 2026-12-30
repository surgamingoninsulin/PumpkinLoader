#pragma once
#include <string>

namespace pl {
// Writes every live object as "index | class | path" to <dir>\ObjectDump.txt and logs a summary.
void DumpObjects(const std::wstring& dir);
}  // namespace pl
