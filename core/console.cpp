// SMAPI-style console. Two ways in, both always running the same commands on the game thread:
//  - the optional terminal window next to the game (log in colour + typed commands), and
//  - PumpkinLoader.exe's CONSOLE page, through two local named pipes:
//      \\.\pipe\PumpkinLoader.log  game -> exe: last 2000 log lines, then every new line
//      \\.\pipe\PumpkinLoader.cmd  exe -> game: one command per line
#include "console.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <vector>

#include "chat.h"
#include "dump.h"
#include "footsteps.h"
#include "hooks.h"
#include "log.h"
#include "mods.h"

namespace pl::console {
namespace {
struct Command {
    std::string help, owner;
    CommandFn fn;
};
std::mutex g_mutex;
std::map<std::string, Command> g_commands;  // sorted for "help"
std::wstring g_dir;

std::string Lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

void Run(const std::string& line) {
    const size_t sp = line.find(' ');
    const std::string name = Lower(line.substr(0, sp));
    std::string args;
    if (sp != std::string::npos) {
        const size_t start = line.find_first_not_of(' ', sp);
        if (start != std::string::npos) args = line.substr(start);
    }
    CommandFn fn;
    {
        std::lock_guard lock(g_mutex);
        auto it = g_commands.find(name);
        if (it == g_commands.end()) {
            Log("Unknown command '%s'. Type 'help' for the list.", name.c_str());
            return;
        }
        fn = it->second.fn;
    }
    fn(args);
}

void Submit(const std::string& line) {
    Log("> %s", line.c_str());
    hooks::RunOnGameThread([line] { Run(line); });
}

// ---- pipes for PumpkinLoader.exe
std::mutex g_qMutex;
std::condition_variable g_qCv;
std::deque<std::string> g_queue;

bool WriteLine(HANDLE h, const std::string& line) {
    std::string out = line + "\n";
    DWORD wrote = 0;
    return WriteFile(h, out.data(), static_cast<DWORD>(out.size()), &wrote, nullptr) && wrote == out.size();
}

DWORD WINAPI LogPipeThread(LPVOID) {
    for (;;) {
        HANDLE h = CreateNamedPipeW(L"\\\\.\\pipe\\PumpkinLoader.log", PIPE_ACCESS_OUTBOUND,
                                    PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 1 << 16, 0, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) { Sleep(2000); continue; }
        if (!ConnectNamedPipe(h, nullptr) && GetLastError() != ERROR_PIPE_CONNECTED) { CloseHandle(h); continue; }
        std::vector<std::string> backlog;
        {
            std::lock_guard q(g_qMutex);
            g_queue.clear();
        }
        LogAttachSink([](const std::string& l) {
            {
                std::lock_guard q(g_qMutex);
                if (g_queue.size() < 20000) g_queue.push_back(l);
            }
            g_qCv.notify_one();
        }, &backlog);
        bool ok = true;
        for (const auto& l : backlog) {
            ok = WriteLine(h, l);
            if (!ok) break;
        }
        while (ok) {
            std::deque<std::string> batch;
            {
                std::unique_lock q(g_qMutex);
                g_qCv.wait_for(q, std::chrono::seconds(1), [] { return !g_queue.empty(); });
                batch.swap(g_queue);
            }
            if (batch.empty()) ok = WriteLine(h, "");  // keep-alive, also notices a closed exe
            for (const auto& l : batch) {
                ok = WriteLine(h, l);
                if (!ok) break;
            }
        }
        LogAttachSink(nullptr, nullptr);
        DisconnectNamedPipe(h);
        CloseHandle(h);
    }
}

DWORD WINAPI CmdPipeThread(LPVOID) {
    for (;;) {
        HANDLE h = CreateNamedPipeW(L"\\\\.\\pipe\\PumpkinLoader.cmd", PIPE_ACCESS_INBOUND,
                                    PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 0, 4096, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) { Sleep(2000); continue; }
        if (!ConnectNamedPipe(h, nullptr) && GetLastError() != ERROR_PIPE_CONNECTED) { CloseHandle(h); continue; }
        std::string buf;
        char tmp[1024];
        DWORD got = 0;
        while (ReadFile(h, tmp, sizeof tmp, &got, nullptr) && got) {
            buf.append(tmp, got);
            for (size_t p; (p = buf.find('\n')) != std::string::npos;) {
                std::string line = buf.substr(0, p);
                buf.erase(0, p + 1);
                while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
                if (!line.empty()) Submit(line);
            }
        }
        DisconnectNamedPipe(h);
        CloseHandle(h);
    }
}

DWORD WINAPI InputThread(LPVOID) {
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    wchar_t buf[1024];
    for (;;) {
        DWORD got = 0;
        if (!ReadConsoleW(in, buf, 1023, &got, nullptr)) return 0;
        while (got && (buf[got - 1] == L'\n' || buf[got - 1] == L'\r')) --got;
        if (!got) continue;
        buf[got] = 0;
        int n = WideCharToMultiByte(CP_UTF8, 0, buf, -1, nullptr, 0, nullptr, nullptr);
        std::string line(n > 0 ? n - 1 : 0, '\0');
        WideCharToMultiByte(CP_UTF8, 0, buf, -1, line.data(), n, nullptr, nullptr);
        Submit(line);
    }
}

void AddBuiltins() {
    AddCommand("help", "lists the commands", "PumpkinLoader", [](const std::string&) {
        std::lock_guard lock(g_mutex);
        Log("Commands:");
        for (auto& [name, c] : g_commands)
            Log("  %-10s %s%s", name.c_str(), c.help.c_str(), c.owner == "PumpkinLoader" ? "" : ("  (" + c.owner + ")").c_str());
    });
    AddCommand("mods", "lists the installed mods", "PumpkinLoader", [](const std::string&) {
        for (const std::string& line : mods::Describe()) Log("  %s", line.c_str());
    });
    AddCommand("chat", "chat <text>: shows text in the game's chat window", "PumpkinLoader", [](const std::string& a) {
        if (a.empty()) Log("usage: chat <text>");
        else chat::Print(a);
    });
    AddCommand("dump", "writes ObjectDump.txt (every loaded object, for modders)", "PumpkinLoader",
               [](const std::string&) { DumpObjects(g_dir); });
    AddCommand("ground", "shows what is under the player and which footstep sound type it uses", "PumpkinLoader",
               [](const std::string&) { Log("Ground: %s", footsteps::DescribeGround().c_str()); });
    AddCommand("clear", "clears the console", "PumpkinLoader", [](const std::string&) { LogClearConsole(); });
}
}  // namespace

bool Execute(const std::string& line) {
    const std::string name = Lower(line.substr(0, line.find(' ')));
    {
        std::lock_guard lock(g_mutex);
        if (!g_commands.count(name)) return false;
    }
    Run(line);
    return true;
}

bool AddCommand(const std::string& name, const std::string& help, const std::string& owner, CommandFn fn) {
    std::lock_guard lock(g_mutex);
    const std::string key = Lower(name);
    if (key.empty() || key.find(' ') != std::string::npos || g_commands.count(key)) return false;
    g_commands[key] = Command{help, owner, std::move(fn)};
    return true;
}

void Start(const std::wstring& loaderDir, const char* title, bool window) {
    g_dir = loaderDir;
    AddBuiltins();
    if (window) {
        LogOpenConsole(title);
        if (HANDLE t = CreateThread(nullptr, 0, InputThread, nullptr, 0, nullptr)) CloseHandle(t);
    }
    for (auto fn : {LogPipeThread, CmdPipeThread})
        if (HANDLE t = CreateThread(nullptr, 0, fn, nullptr, 0, nullptr)) CloseHandle(t);
}
}  // namespace pl::console
