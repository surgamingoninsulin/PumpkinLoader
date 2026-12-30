#pragma once
#include <functional>
#include <string>
#include <vector>

namespace pl {
// Opens PumpkinLoader\PumpkinLoader.log (overwritten each launch).
void LogInit(const std::wstring& dir);
// Opens the console window (like SMAPI); every log line is also shown there, in colour.
void LogOpenConsole(const char* title);
void LogClearConsole();
void Log(const char* fmt, ...);
// Sends every new log line ("HH:MM:SS<TAB>message") to `sink` (nullptr = stop) and copies the
// last 2000 lines into `backlog` at the same moment, so nothing is missed or doubled.
// `sink` runs inside the log lock: it must not call Log.
void LogAttachSink(std::function<void(const std::string&)> sink, std::vector<std::string>* backlog);
}  // namespace pl
