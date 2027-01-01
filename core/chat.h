#pragma once
#include <string>

namespace pl::chat {
// Shows a line in the game's chat window (no player name in front).
// Safe from any hook or tick: the message is queued and shown on the next game tick,
// so a reply sent from a chat hook appears after the player's own message.
void Print(const std::string& utf8);

// Minecraft-style commands in the chat: the "/" key opens the chat input with "/" typed, and a
// chat message that starts with "/" runs as a console command instead of being sent.
// Call once on the game thread, after the hooks are installed.
void InstallSlashCommands();
}  // namespace pl::chat
