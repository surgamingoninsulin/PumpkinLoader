#pragma once
#include <functional>
#include <string>

#include "PumpkinLoader/PumpkinLoader.h"

namespace pl::hooks {
// Installs the ProcessEvent detour. Call once the engine is resolved (any thread).
bool Install();

// Function tracer: logs the first call of every function whose path contains `filter`
// (case-insensitive). Call before Install(); empty = off.
void SetTraceFilter(const std::string& filter);

// Queues work that must run on the game thread (mod init etc.); executed from inside
// ProcessEvent, at most once per ~16 ms.
void RunOnGameThread(std::function<void()> fn);

int AddProcessEventHook(PL_HookFn pre, PL_HookFn post, void* user);
int AddFunctionHook(const std::string& path, PL_HookFn pre, PL_HookFn post, void* user);
int AddTick(PL_TickFn fn, void* user);
bool OnGameThread();

// During a hook callback: the storage of the running function's parameter `name`. For a
// reference / out parameter that is the caller's variable (found through the frame's out
// parameter list), otherwise the parameter block. nullptr outside a hook or if absent.
void* HookParam(const char* name);
}  // namespace pl::hooks
