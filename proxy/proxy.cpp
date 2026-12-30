// xinput1_3.dll proxy for Pumpkin Days.
// The game imports XInputGetState (ord 2) and XInputSetState (ord 3) from XINPUT1_3.dll.
// Windows looks in the exe folder first, so this DLL is loaded instead of the system one.
// It forwards every XInput call to the real system DLL and starts PumpkinLoader.dll.
#include <windows.h>
#include <cwctype>
#include <string>

namespace {
HMODULE g_real = nullptr;
HMODULE g_self = nullptr;

FARPROC Real(const char* name, WORD ordinal) {
    if (!g_real) {
        wchar_t sys[MAX_PATH];
        GetSystemDirectoryW(sys, MAX_PATH);
        for (const wchar_t* dll : {L"\\XInput1_3.dll", L"\\XInput1_4.dll", L"\\XInput9_1_0.dll"}) {
            g_real = LoadLibraryW((std::wstring(sys) + dll).c_str());
            if (g_real) break;
        }
        if (!g_real) return nullptr;
    }
    FARPROC p = name ? GetProcAddress(g_real, name) : nullptr;
    if (!p) p = GetProcAddress(g_real, MAKEINTRESOURCEA(ordinal));
    return p;
}

// True if the game was started with this switch (Steam launch options), e.g. -nomods
bool HasSwitch(const wchar_t* sw) {
    std::wstring cmd = GetCommandLineW(), s = sw;
    for (auto& c : cmd) c = static_cast<wchar_t>(towlower(c));
    for (size_t p = cmd.find(s); p != std::wstring::npos; p = cmd.find(s, p + 1)) {
        const bool startOk = p > 0 && (cmd[p - 1] == L' ' || cmd[p - 1] == L'"');
        const size_t e = p + s.size();
        const bool endOk = e == cmd.size() || cmd[e] == L' ' || cmd[e] == L'"';
        if (startOk && endOk) return true;
    }
    return false;
}

DWORD WINAPI StartCore(LPVOID) {
    // Steam launch option "-nomods": play the unmodded game (controllers still work).
    if (HasSwitch(L"-nomods")) {
        OutputDebugStringW(L"[PumpkinLoader proxy] -nomods: PumpkinLoader not started");
        return 0;
    }
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(g_self, path, MAX_PATH);
    std::wstring dir(path);
    dir = dir.substr(0, dir.find_last_of(L"\\/"));
    std::wstring core = dir + L"\\PumpkinLoader\\PumpkinLoader.dll";
    if (!LoadLibraryW(core.c_str())) {
        std::wstring msg = L"[PumpkinLoader proxy] could not load " + core;
        OutputDebugStringW(msg.c_str());
    }
    return 0;
}
}  // namespace

#define FWD(ret, name, ord, params, args, fail)                               \
    extern "C" ret WINAPI name params {                                       \
        using Fn = ret(WINAPI*) params;                                       \
        static Fn fn = reinterpret_cast<Fn>(Real(#name, ord));                \
        return fn ? fn args : fail;                                           \
    }

FWD(DWORD, XInputGetState, 2, (DWORD i, void* s), (i, s), ERROR_DEVICE_NOT_CONNECTED)
FWD(DWORD, XInputSetState, 3, (DWORD i, void* v), (i, v), ERROR_DEVICE_NOT_CONNECTED)
FWD(DWORD, XInputGetCapabilities, 4, (DWORD i, DWORD f, void* c), (i, f, c), ERROR_DEVICE_NOT_CONNECTED)
FWD(DWORD, XInputGetDSoundAudioDeviceGuids, 6, (DWORD i, GUID* a, GUID* b), (i, a, b), ERROR_DEVICE_NOT_CONNECTED)
FWD(DWORD, XInputGetBatteryInformation, 7, (DWORD i, BYTE t, void* b), (i, t, b), ERROR_DEVICE_NOT_CONNECTED)
FWD(DWORD, XInputGetKeystroke, 8, (DWORD i, DWORD r, void* k), (i, r, k), ERROR_DEVICE_NOT_CONNECTED)
FWD(DWORD, XInputGetStateEx, 100, (DWORD i, void* s), (i, s), ERROR_DEVICE_NOT_CONNECTED)
FWD(DWORD, XInputWaitForGuideButton, 101, (DWORD i, DWORD f, void* l), (i, f, l), ERROR_DEVICE_NOT_CONNECTED)
FWD(DWORD, XInputCancelGuideButtonWait, 102, (DWORD i), (i), ERROR_DEVICE_NOT_CONNECTED)
FWD(DWORD, XInputPowerOffController, 103, (DWORD i), (i), ERROR_DEVICE_NOT_CONNECTED)

extern "C" void WINAPI XInputEnable(BOOL enable) {
    using Fn = void(WINAPI*)(BOOL);
    static Fn fn = reinterpret_cast<Fn>(Real("XInputEnable", 5));
    if (fn) fn(enable);
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = inst;
        DisableThreadLibraryCalls(inst);
        // Never load other DLLs inside DllMain (loader lock); do it on a new thread.
        if (HANDLE t = CreateThread(nullptr, 0, StartCore, nullptr, 0, nullptr)) CloseHandle(t);
    }
    return TRUE;
}
