// PumpkinLoader core.
// F1: find the engine, read objects, dump.  F2: ProcessEvent + per-function hooks, C++ mods.
// F3: Lua module (separate DLL).  Next: F4+ Content module (textures, models, paks, maps).
#include <windows.h>

#include <cwctype>
#include <string>

#include "console.h"
#include "chat.h"
#include "dump.h"
#include "engine.h"
#include "hooks.h"
#include "log.h"
#include "mods.h"

namespace {
HMODULE g_self = nullptr;
#ifndef PL_VERSION_STR
#define PL_VERSION_STR "dev"
#endif
constexpr const char* kVersion = PL_VERSION_STR;  // from the VERSION file (CMake)

std::wstring LoaderDir() {
    wchar_t p[MAX_PATH];
    GetModuleFileNameW(g_self, p, MAX_PATH);
    std::wstring s(p);
    return s.substr(0, s.find_last_of(L"\\/"));
}

void EnsureIni(const std::wstring& ini) {
    if (GetFileAttributesW(ini.c_str()) != INVALID_FILE_ATTRIBUTES) return;
    if (FILE* f = _wfopen(ini.c_str(), L"w")) {
        fputs("; PumpkinLoader settings\n"
              "[General]\n"
              "; 1 = write ObjectDump.txt (every loaded object) about 15 s after start. Useful for modders.\n"
              "DumpObjectsOnStart=0\n"
              "; 1 = open the PumpkinLoader console window next to the game (log + commands).\n"
              "Console=1\n"
              "\n[Debug]\n"
              "; Log the first call of every function whose path contains this text, e.g. Chat\n"
              "; (shows which game functions really run; leave empty for normal play).\n"
              "TraceFunctions=\n",
              f);
        fclose(f);
    }
}

DWORD WINAPI Main(LPVOID) {
    const std::wstring dir = LoaderDir();
    const std::wstring ini = dir + L"\\PumpkinLoader.ini";
    pl::LogInit(dir);
    CreateDirectoryW((dir + L"\\Mods").c_str(), nullptr);
    EnsureIni(ini);
    // Steam launch option "-noconsole" hides the console window for this start only
    std::wstring cmdLine = GetCommandLineW();
    for (auto& ch : cmdLine) ch = static_cast<wchar_t>(towlower(ch));
    const bool noConsole = cmdLine.find(L" -noconsole") != std::wstring::npos;
    // (PumpkinLoader.exe's LAUNCH GAME passes -noconsole: its CONSOLE page shows the log instead)
    const bool window = !noConsole && GetPrivateProfileIntW(L"General", L"Console", 1, ini.c_str()) == 1;
    const std::string title = std::string("PumpkinLoader ") + kVersion + " - Pumpkin Days";
    pl::console::Start(dir, title.c_str(), window);
    pl::Log("PumpkinLoader %s starting", kVersion);

    if (!pl::ue::Resolve()) {
        pl::Log("ERROR: some engine functions were not found. This game build is not supported yet.");
        return 0;
    }
    pl::Log("Waiting for the engine to create its objects...");
    if (!pl::ue::WaitForObjects(120000)) {
        pl::Log("ERROR: GUObjectArray not found within 120 s.");
        return 0;
    }
    wchar_t trace[256] = {};
    GetPrivateProfileStringW(L"Debug", L"TraceFunctions", L"", trace, 256, ini.c_str());
    if (trace[0]) {
        char t8[512];
        WideCharToMultiByte(CP_UTF8, 0, trace, -1, t8, sizeof t8, nullptr, nullptr);
        pl::hooks::SetTraceFilter(t8);
    }
    if (!pl::hooks::Install()) return 0;
    pl::hooks::RunOnGameThread([] { pl::chat::InstallSlashCommands(); });

    // Mods start on the game thread, from inside the first ProcessEvent tick.
    pl::hooks::RunOnGameThread([dir] { pl::mods::LoadAll(dir); });

    if (GetPrivateProfileIntW(L"General", L"DumpObjectsOnStart", 0, ini.c_str()) == 1) {
        Sleep(15000);
        pl::DumpObjects(dir);
    }
    return 0;
}
}  // namespace

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = inst;
        DisableThreadLibraryCalls(inst);
        if (HANDLE t = CreateThread(nullptr, 0, Main, nullptr, 0, nullptr)) CloseHandle(t);
    }
    return TRUE;
}
