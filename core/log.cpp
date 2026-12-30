#include "log.h"

#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>

namespace pl {
namespace {
FILE* g_file = nullptr;
HANDLE g_console = nullptr;
std::mutex g_mutex;
std::deque<std::string> g_recent;                 // last lines, for PumpkinLoader.exe
std::function<void(const std::string&)> g_sink;  // PumpkinLoader.exe console, when connected

enum : WORD {
    kGray = FOREGROUND_INTENSITY,
    kWhite = FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE,
    kRed = FOREGROUND_RED | FOREGROUND_INTENSITY,
    kYellow = FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_INTENSITY,
    kGreen = FOREGROUND_GREEN | FOREGROUND_INTENSITY,
    kCyan = FOREGROUND_GREEN | FOREGROUND_BLUE | FOREGROUND_INTENSITY,
};

bool Has(const char* s, const char* word) { return strstr(s, word) != nullptr; }

WORD ColorFor(const char* msg) {
    if (Has(msg, "ERROR") || Has(msg, "failed") || Has(msg, "not supported")) return kRed;
    if (Has(msg, "WARNING") || Has(msg, "could not") || Has(msg, "cannot") || Has(msg, "skipped")) return kYellow;
    if (strncmp(msg, "[trace]", 7) == 0) return kGray;
    if (msg[0] == '[') return kCyan;  // "[ModName] ..." lines written by mods
    if (msg[0] == '>') return kWhite;  // echoed console command
    if (Has(msg, "loaded") || Has(msg, "hooked") || Has(msg, "replaced") || Has(msg, "found ")) return kGreen;
    return kWhite;
}

void WriteConsoleLine(const char* time, const char* msg) {
    DWORD n = 0;
    SetConsoleTextAttribute(g_console, kGray);
    WriteConsoleA(g_console, time, static_cast<DWORD>(strlen(time)), &n, nullptr);
    SetConsoleTextAttribute(g_console, ColorFor(msg));
    WriteConsoleA(g_console, msg, static_cast<DWORD>(strlen(msg)), &n, nullptr);
    WriteConsoleA(g_console, "\r\n", 2, &n, nullptr);
    SetConsoleTextAttribute(g_console, kWhite);
}
}  // namespace

void LogInit(const std::wstring& dir) {
    std::wstring path = dir + L"\\PumpkinLoader.log";
    g_file = _wfsopen(path.c_str(), L"w", _SH_DENYWR);
}

void LogOpenConsole(const char* title) {
    if (g_console || !AllocConsole()) return;
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    SetConsoleTitleA(title);
    // Closing a console window ends the whole process (the game), as in SMAPI: hide the X.
    if (HWND w = GetConsoleWindow())
        if (HMENU m = GetSystemMenu(w, FALSE)) DeleteMenu(m, SC_CLOSE, MF_BYCOMMAND);
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    SetConsoleScreenBufferSize(out, COORD{140, 9000});
    std::lock_guard lock(g_mutex);
    g_console = out;
}

void LogClearConsole() {
    std::lock_guard lock(g_mutex);
    if (!g_console) return;
    CONSOLE_SCREEN_BUFFER_INFO info{};
    if (!GetConsoleScreenBufferInfo(g_console, &info)) return;
    DWORD cells = static_cast<DWORD>(info.dwSize.X) * info.dwSize.Y, n = 0;
    FillConsoleOutputCharacterA(g_console, ' ', cells, COORD{0, 0}, &n);
    FillConsoleOutputAttribute(g_console, kWhite, cells, COORD{0, 0}, &n);
    SetConsoleCursorPosition(g_console, COORD{0, 0});
}

void Log(const char* fmt, ...) {
    char msg[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    SYSTEMTIME t;
    GetLocalTime(&t);
    char time[24];
    snprintf(time, sizeof time, "[%02d:%02d:%02d] ", t.wHour, t.wMinute, t.wSecond);
    std::lock_guard lock(g_mutex);
    if (g_file) {
        fprintf(g_file, "[%02d:%02d:%02d.%03d] %s\n", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, msg);
        fflush(g_file);
    }
    if (g_console) WriteConsoleLine(time, msg);
    std::string line(time + 1, 8);  // "HH:MM:SS"
    line += '\t';
    line += msg;
    g_recent.push_back(line);
    if (g_recent.size() > 2000) g_recent.pop_front();
    if (g_sink) g_sink(line);
    OutputDebugStringA(msg);
}

void LogAttachSink(std::function<void(const std::string&)> sink, std::vector<std::string>* backlog) {
    std::lock_guard lock(g_mutex);
    if (backlog) backlog->assign(g_recent.begin(), g_recent.end());
    g_sink = std::move(sink);
}
}  // namespace pl
