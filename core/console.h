#pragma once
#include <functional>
#include <string>

namespace pl::console {
using CommandFn = std::function<void(const std::string& args)>;

// Registers the built-in commands and opens the pipes PumpkinLoader.exe's CONSOLE page uses
// (log out, commands in). With `window`, also opens the classic console window next to the game.
// Commands run on the GAME THREAD.
void Start(const std::wstring& loaderDir, const char* title, bool window);

// Runs one command line ("give Potato 5") on the game thread. False if the command is unknown.
bool Execute(const std::string& line);

// Adds a command; `owner` is shown in "help". Returns false if the name is taken.
bool AddCommand(const std::string& name, const std::string& help, const std::string& owner, CommandFn fn);
}  // namespace pl::console
