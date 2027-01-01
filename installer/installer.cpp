// PumpkinLoader.exe: installer, launcher, mod manager and console for PumpkinLoader.
// Finds Pumpkin Days through Steam, then installs / updates / removes the loader files:
//   <game>\PumpkinOnline\Binaries\Win64\PumpkinLoader.exe                (this program; Steam starts it)
//   <game>\PumpkinOnline\Binaries\Win64\PumpkinLoader\PumpkinLoader.dll   (core)
//   <game>\PumpkinOnline\Binaries\Win64\PumpkinLoader\PumpkinLoader.Lua.dll
//   <game>\PumpkinOnline\Binaries\Win64\PumpkinLoader\Mods\               (mods PumpkinLoader loads)
// INSTALL also sets Pumpkin Days' Steam launch option to  "<...>\PumpkinLoader.exe" %command%,
// so pressing Play in Steam starts this program, which starts the game with PumpkinLoader.dll
// loaded and shows its log on the CONSOLE page (pipes \\.\pipe\PumpkinLoader.log / .cmd).
// LAUNCH GAME starts Steam if needed, then the game through Steam.
// MANAGE MODS lists the mods, adds new ones (.zip or a folder with mod.json), moves removed mods
// to the Windows Recycle Bin and edits a mod's .ini / .json settings in a form (settings_form.cpp).
// INSTALL / REINSTALL / UPDATE first downloads the latest GitHub release (kGitHubRepo) and installs
// the files inside it. Offline, or with Shift held, it installs the files built into this exe.
#include <windows.h>
#include <objidl.h>
#include <shlwapi.h>
#include <shellapi.h>
#include <commctrl.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <exdisp.h>
#include <shldisp.h>
#include <tlhelp32.h>
#include <winhttp.h>

#include <algorithm>
namespace Gdiplus { using std::min; using std::max; }  // gdiplus.h needs min/max (NOMINMAX is on)
#include <gdiplus.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "nlohmann/json.hpp"
#include "installer_config.h"
#include "settings_form.h"
#include "resource_ids.h"

using namespace Gdiplus;
namespace fs = std::filesystem;

// ---------------------------------------------------------------- settings
// "owner/repo" of the GitHub project, e.g. L"someone/PumpkinLoader". Empty = not hosted yet.
static const wchar_t* kGitHubRepo = L"surgamingoninsulin/PumpkinLoader";
static const wchar_t* kAuthorGitHub = L"surgamingoninsulin";  // ABOUT ME shows this GitHub profile
static const wchar_t* kDevDocsUrl = L"https://surgamingoninsulin.github.io/PumpkinLoaderDev/";  // PumpkinLoaderDev website (GitHub Pages)
// GET MODS: GitHub repositories with this topic are listed as PumpkinLoader mods. Each needs a
// mod.json at its root; "LoaderVersion" (lowest PumpkinLoader it works with) and "GameVersion"
// decide green (works with this setup) or red.
static const wchar_t* kModTopic = L"pumpkinloader-mod";
static const wchar_t* kGameVersion = L"1.0.6";  // Pumpkin Days (final version, support ended)
static const wchar_t* kAppId = L"618850";  // Pumpkin Days on Steam
static const wchar_t* kGameExe = L"PumpkinOnline-Win64-Shipping.exe";
static const float kW = 960.f, kH = 640.f;  // layout size in 96-DPI pixels
// Purple mod card / row: installed, but a mod it needs (mod.json "Dependencies") is missing or off.
static const Gdiplus::Color kPurpleTop(255, 234, 220, 250), kPurpleBottom(255, 214, 192, 242),
    kPurpleEdge(255, 128, 76, 196), kPurpleText(255, 104, 52, 168);

// ---------------------------------------------------------------- state
enum class State { NotFound, NotInstalled, UpToDate, Different, NeedsSteam };
enum class Page { Main, Mods, Console, Edit, About };
enum Id {
    NONE, B_INSTALL, B_UNINSTALL, B_MANAGE, B_FOLDER, B_EXIT, B_GITHUB, B_LOG, B_GAMEDIR, B_CLOSE, B_MIN,
    B_TAB_ON, B_TAB_WEB, B_WEB_REFRESH, B_F_WORKS, B_F_NEW, B_F_TYPE, B_PG_PREV, B_PG_NEXT, B_ADDMOD, B_BACK, B_OPEN_MODS, B_LAUNCH, B_CONSOLE, B_SEND, B_CLEAR, B_MAX,
    B_CFG_SAVE, B_CFG_REVERT, B_CFG_FOLDER, B_CFG_TEXT, B_ABOUT, B_DEVDOCS, B_ABOUT_PROFILE, B_ABOUT_RETRY,
    B_ROW = 1000,  // B_ROW + i = REMOVE button of list row i (GET MODS: INSTALL button of mod i)
    B_SET = 2000,  // B_SET + i = SETTINGS button of installed mod i
    B_FILE = 3000  // B_FILE + k = settings file tab k
};

struct Button {
    int id;
    RectF r;
    std::wstring text;
    bool mini;
};
struct ModInfo {
    std::wstring folder, name, version, author, desc;
    bool dll = false, lua = false, content = false, enabled = true, noManifest = false;
    bool gameData = false;  // has a GameData folder (game data tables)
    int loadOrder = 0;
    // GET MODS (GitHub) rows
    std::wstring repo, branch, loaderVer, gameVer, reason;
    std::wstring instVer;  // version installed now
    std::vector<std::wstring> cfgFiles;  // .ini / .json settings files in the mod folder (not mod.json)
    std::vector<std::wstring> deps;      // mod.json "Dependencies": mods this one needs (a name, or "owner/Repo")
    std::wstring missingDeps;            // installed, but these dependencies are not (or are off): purple card
    bool compatible = false, installed = false;
};

static HWND g_hwnd;
static float g_scale = 1.f;
static std::wstring g_game;  // game root folder
static State g_state = State::NotFound;
static Page g_page = Page::Main;
static std::mutex g_mu;
static std::wstring g_status;
static std::atomic<bool> g_busy{false}, g_rescan{false};
static int g_hover = NONE, g_down = NONE;
static std::vector<Button> g_buttons;
static std::vector<ModInfo> g_on;         // installed mods
static bool g_showWeb = false;            // GET MODS tab selected
static std::vector<ModInfo> g_web, g_webPending;  // GitHub mods (pending: filled by the worker)
static bool g_webReady = false, g_webFetched = false;
static std::wstring g_webMsg;             // shown when the GitHub list is empty
static ModInfo g_webPick;                 // mod to install from GitHub
static std::wstring g_addFolder;          // folder name for a downloaded mod
static HWND g_search;                     // GET MODS search box
// mod settings page (a form of checkboxes, key pickers and fields: settings_form.cpp)
static SettingsForm g_form;
static ModInfo g_cfgMod;
static int g_cfgFile = 0;
static bool g_cfgDirty = false, g_cfgLocked = false;
static int g_cfgTick = 0;
static HFONT g_searchFont;
static std::wstring g_query;
static int g_webPage = 0, g_fType = 0;    // type filter: 0 any, 1 DLL, 2 Lua, 3 content
static bool g_fWorks = false, g_fNew = false;
static float g_scroll = 0;
static std::unique_ptr<PrivateFontCollection> g_fonts;
static FontFamily* g_family = nullptr;           // Lilita One (built in)
static std::unique_ptr<FontFamily> g_uiFamily;   // Segoe UI for small text
static std::unique_ptr<Bitmap> g_wood, g_logo;
constexpr UINT WM_APP_REFRESH = WM_APP + 1;
constexpr UINT WM_APP_LATEST = WM_APP + 30;  // the GitHub version check finished
constexpr UINT WM_APP_ABOUT = WM_APP + 31;   // the GitHub profile for ABOUT ME arrived (wParam 1) or failed (0)
// Sent by the copy Steam starts (LAUNCH GAME) to the window that asked Steam: "I took over, close now".
static const UINT WM_PL_HANDOVER = RegisterWindowMessageW(L"PumpkinLoader.Handover");
static const wchar_t* kWndClass = L"PumpkinLoaderInstaller";

// mod list geometry
static float g_lh = 640.f, g_ox = 0.f;  // layout height (grows with the window) and x offset (centring)
static float DY() { return g_lh - kH; }  // extra height
static RectF ListRect() { return RectF(60, 128, 840, 360 + DY()); }
static const float kRowH = 58.f;

// console page
struct LogLine { std::wstring time, msg; };
static std::mutex g_logMu;
static std::deque<LogLine> g_lines;           // what the game sent (last 5000)
static std::atomic<bool> g_pipeUp{false};     // connected to the running game
static std::atomic<bool> g_gotoConsole{false};
static std::mutex g_cmdMu;
static HANDLE g_cmdPipe = INVALID_HANDLE_VALUE;
static float g_conScroll = 0;
static bool g_follow = true;                  // stick to the newest line
static HWND g_edit;
static WNDPROC g_editProc;
static HFONT g_editFont;
static HBRUSH g_editBrush;
static std::vector<std::wstring> g_history;
static size_t g_histPos = 0;
static RectF LogRect() { return RectF(60, 84, 840, 366 + DY()); }
static RectF InputRect() { return RectF(60, 460 + DY(), 730, 32); }
static size_t g_rowCount = 0;  // wrapped console rows (last paint)
static const float kLineH = 17.f;

// ---------------------------------------------------------------- small helpers
static void SetStatus(const std::wstring& s) {
    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_status = s;
    }
    PostMessageW(g_hwnd, WM_APP_REFRESH, 0, 0);
}
static std::wstring GetStatus() {
    std::lock_guard<std::mutex> lk(g_mu);
    return g_status;
}
static bool Exists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }
static std::wstring Bin() { return g_game + L"\\PumpkinOnline\\Binaries\\Win64"; }
static std::wstring LoaderDir() { return Bin() + L"\\PumpkinLoader"; }
static std::wstring ModsDir() { return LoaderDir() + L"\\Mods"; }
static bool IsGameDir(const std::wstring& d) {
    return !d.empty() && Exists(d + L"\\PumpkinOnline\\Binaries\\Win64\\" + kGameExe);
}
static std::wstring LastErrorText(DWORD e = GetLastError()) {
    wchar_t* buf = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                   nullptr, e, 0, reinterpret_cast<wchar_t*>(&buf), 0, nullptr);
    std::wstring s = buf ? buf : L"error " + std::to_wstring(e);
    if (buf) LocalFree(buf);
    while (!s.empty() && (s.back() == L'\n' || s.back() == L'\r' || s.back() == L'.')) s.pop_back();
    return s;
}
static std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}
static std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}
static bool ProcRunning(const wchar_t* exe) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe{sizeof(pe)};
    bool found = false;
    for (BOOL ok = Process32FirstW(snap, &pe); ok && !found; ok = Process32NextW(snap, &pe))
        found = _wcsicmp(pe.szExeFile, exe) == 0;
    CloseHandle(snap);
    return found;
}
static bool ReadAll(const std::wstring& path, std::vector<uint8_t>& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    GetFileSizeEx(h, &sz);
    out.resize((size_t)sz.QuadPart);
    DWORD got = 0;
    bool ok = out.empty() || (ReadFile(h, out.data(), (DWORD)out.size(), &got, nullptr) && got == out.size());
    CloseHandle(h);
    return ok;
}
// A file built into this exe (mod = nullptr) or into a downloaded PumpkinLoader.exe.
static bool Resource(int id, const uint8_t*& data, DWORD& size, HMODULE mod = nullptr) {
    HRSRC r = FindResourceW(mod, MAKEINTRESOURCEW(id), RT_RCDATA);
    if (!r) return false;
    HGLOBAL g = LoadResource(mod, r);
    if (!g) return false;
    data = static_cast<const uint8_t*>(LockResource(g));
    size = SizeofResource(mod, r);
    return data && size;
}
static std::wstring Stamp() {
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t b[32];
    swprintf_s(b, L"%04u-%02u-%02u_%02u%02u%02u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    return b;
}
// Moves a file or folder to the Windows Recycle Bin (the player can restore it from there).
static bool ToRecycleBin(const std::wstring& path) {
    std::wstring from = path;
    from.push_back(L'\0');  // the list ends with two zeros
    SHFILEOPSTRUCTW op{};
    op.wFunc = FO_DELETE;
    op.pFrom = from.c_str();
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
    return SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted && !Exists(path);
}

static bool HttpGet(const std::wstring& url, std::string& out, DWORD* statusOut = nullptr, size_t maxBytes = 64u << 20);
static int VerCmp(const std::wstring& a, const std::wstring& b);

// ---------------------------------------------------------------- finding the game through Steam
static std::wstring RegStr(HKEY root, const wchar_t* key, const wchar_t* val) {
    wchar_t buf[1024];
    DWORD sz = sizeof(buf);
    if (RegGetValueW(root, key, val, RRF_RT_REG_SZ, nullptr, buf, &sz) == ERROR_SUCCESS) return buf;
    return L"";
}
// All "quoted strings" of a Valve KeyValues file (.vdf / .acf), in order, unescaped.
static std::vector<std::wstring> VdfTokens(const std::wstring& path) {
    std::vector<uint8_t> raw;
    std::vector<std::wstring> out;
    if (!ReadAll(path, raw)) return out;
    std::string cur;
    bool in = false;
    for (size_t i = 0; i < raw.size(); ++i) {
        char c = (char)raw[i];
        if (!in) {
            if (c == '"') { in = true; cur.clear(); }
        } else if (c == '\\' && i + 1 < raw.size()) {
            cur += (char)raw[++i];
        } else if (c == '"') {
            in = false;
            out.push_back(Utf8ToWide(cur));
        } else {
            cur += c;
        }
    }
    return out;
}
static std::wstring Slashes(std::wstring p) {
    std::replace(p.begin(), p.end(), L'/', L'\\');
    while (p.size() > 3 && p.back() == L'\\') p.pop_back();
    return p;
}
static std::wstring FindGame() {
    std::vector<std::wstring> steams = {
        RegStr(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath"),
        RegStr(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Valve\\Steam", L"InstallPath"),
        RegStr(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Valve\\Steam", L"InstallPath"),
    };
    std::vector<std::wstring> libs;
    auto addLib = [&](const std::wstring& l) {
        std::wstring s = Slashes(l);
        if (s.empty()) return;
        for (auto& x : libs)
            if (_wcsicmp(x.c_str(), s.c_str()) == 0) return;
        libs.push_back(s);
    };
    for (auto& s : steams) {
        if (s.empty()) continue;
        addLib(s);
        auto t = VdfTokens(Slashes(s) + L"\\steamapps\\libraryfolders.vdf");
        for (size_t i = 0; i + 1 < t.size(); ++i)
            if (_wcsicmp(t[i].c_str(), L"path") == 0) addLib(t[i + 1]);
    }
    for (auto& lib : libs) {
        auto t = VdfTokens(lib + L"\\steamapps\\appmanifest_" + kAppId + L".acf");
        for (size_t i = 0; i + 1 < t.size(); ++i)
            if (_wcsicmp(t[i].c_str(), L"installdir") == 0) {
                std::wstring d = lib + L"\\steamapps\\common\\" + t[i + 1];
                if (IsGameDir(d)) return d;
            }
        std::wstring d = lib + L"\\steamapps\\common\\Pumpkin Online";
        if (IsGameDir(d)) return d;
    }
    std::wstring u = Slashes(RegStr(HKEY_LOCAL_MACHINE,
        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Steam App 618850", L"InstallLocation"));
    if (IsGameDir(u)) return u;
    return L"";
}
// Accepts the game folder itself or any folder inside it (e.g. ...\Binaries\Win64).
static std::wstring NormalizeGameDir(std::wstring d) {
    d = Slashes(d);
    for (int i = 0; i < 5 && !d.empty(); ++i) {
        if (IsGameDir(d)) return d;
        size_t p = d.find_last_of(L'\\');
        if (p == std::wstring::npos) break;
        d.resize(p);
    }
    return L"";
}

// ---------------------------------------------------------------- install logic
// Installed files (below Binaries\Win64):
//   PumpkinLoader.exe                      this program (Steam starts it, it starts the game)
//   PumpkinLoader\PumpkinLoader.dll        the loader, loaded into the game by PumpkinLoader.exe
//   PumpkinLoader\PumpkinLoader.Lua.dll
static bool WriteFileSafe(const std::wstring& path, const uint8_t* d, DWORD n, std::wstring& err);
struct Payload { int id; const wchar_t* rel; };
static const Payload kFiles[] = {
    {IDR_CORE, L"PumpkinLoader\\PumpkinLoader.dll"},
    {IDR_LUA, L"PumpkinLoader\\PumpkinLoader.Lua.dll"},
};
static bool g_launchSet = false;  // Steam launch option points at our exe

static std::wstring SelfPath() {
    wchar_t p[MAX_PATH * 2];
    GetModuleFileNameW(nullptr, p, (DWORD)std::size(p));
    return p;
}
static std::wstring ExePath() { return Bin() + L"\\PumpkinLoader.exe"; }
static bool ContainsWide(const std::vector<uint8_t>& data, const wchar_t* text) {
    std::vector<uint8_t> pat;
    for (const wchar_t* p = text; *p; ++p) { pat.push_back((uint8_t)(*p & 0xFF)); pat.push_back((uint8_t)(*p >> 8)); }
    return std::search(data.begin(), data.end(), pat.begin(), pat.end()) != data.end();
}
static bool SameAsResource(const std::wstring& path, int id) {
    const uint8_t* d; DWORD n;
    std::vector<uint8_t> f;
    return Resource(id, d, n) && ReadAll(path, f) && f.size() == n && memcmp(f.data(), d, n) == 0;
}
static bool SameAsSelf(const std::wstring& path) {
    if (_wcsicmp(path.c_str(), SelfPath().c_str()) == 0) return true;
    std::vector<uint8_t> a, b;
    return ReadAll(path, a) && ReadAll(SelfPath(), b) && a == b;
}
// xinput1_3.dll from PumpkinLoader 0.6 and older (loaded the loader before PumpkinLoader.exe did)
static bool OldProxyPresent() {
    std::vector<uint8_t> f;
    return ReadAll(Bin() + L"\\xinput1_3.dll", f) && ContainsWide(f, L"PumpkinLoader");
}

// ---- Steam launch option (userdata\<id>\config\localconfig.vdf, apps\618850\LaunchOptions)
static std::wstring SteamExe() {
    std::wstring e = Slashes(RegStr(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamExe"));
    if (!e.empty() && Exists(e)) return e;
    std::wstring p = Slashes(RegStr(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath"));
    if (!p.empty() && Exists(p + L"\\steam.exe")) return p + L"\\steam.exe";
    return L"";
}
static std::vector<std::wstring> LocalConfigs() {
    std::vector<std::wstring> out;
    std::wstring steam = Slashes(RegStr(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath"));
    std::error_code ec;
    if (steam.empty()) return out;
    for (const auto& e : fs::directory_iterator(steam + L"\\userdata", ec)) {
        fs::path f = e.path() / L"config" / L"localconfig.vdf";
        if (fs::exists(f, ec)) out.push_back(f.wstring());
    }
    return out;
}
static std::string LowerA(std::string s) {
    for (auto& c : s) c = (char)tolower((unsigned char)c);
    return s;
}
static std::string Trim(std::string s) {
    while (!s.empty() && isspace((unsigned char)s.back())) s.pop_back();
    size_t i = 0;
    while (i < s.size() && isspace((unsigned char)s[i])) ++i;
    return s.substr(i);
}
struct VdfSpot {                 // where things are in the localconfig.vdf text
    size_t appsOpen = 0;         // just after the "{" of ...\Steam\apps
    size_t appOpen = 0;          // just after the "{" of apps\618850
    size_t optB = 0, optE = 0;   // the quoted value of LaunchOptions
    std::string options;         // its unescaped text
    bool apps = false, app = false, opt = false;
};
static VdfSpot FindSpot(const std::string& t) {
    VdfSpot s;
    std::vector<std::string> path;
    std::string pendingKey;
    size_t pendB = 0;
    bool havePending = false;
    auto pathIs = [&](size_t extra) {
        static const char* want[] = {"software", "valve", "steam", "apps"};
        if (path.size() != 4 + extra + 1) return false;  // UserLocalConfigStore + 4 (+ appid)
        for (int i = 0; i < 4; ++i)
            if (LowerA(path[1 + i]) != want[i]) return false;
        return true;
    };
    for (size_t i = 0; i < t.size();) {
        char c = t[i];
        if (c == '/' && i + 1 < t.size() && t[i + 1] == '/') { while (i < t.size() && t[i] != '\n') ++i; continue; }
        if (c == '"') {
            size_t b = i;
            std::string v;
            ++i;
            while (i < t.size() && t[i] != '"') {
                if (t[i] == '\\' && i + 1 < t.size()) { v += t[i + 1]; i += 2; continue; }
                v += t[i++];
            }
            ++i;  // closing quote
            if (havePending) {  // key + value
                if (pathIs(1) && path.back() == "618850" && LowerA(pendingKey) == "launchoptions") {
                    s.opt = true;
                    s.optB = b;
                    s.optE = i;
                    s.options = v;
                }
                havePending = false;
            } else {
                pendingKey = v;
                pendB = b;
                havePending = true;
            }
            continue;
        }
        if (c == '{') {
            path.push_back(havePending ? pendingKey : std::string());
            havePending = false;
            if (pathIs(0)) { s.apps = true; s.appsOpen = i + 1; }
            if (pathIs(1) && path.back() == "618850") { s.app = true; s.appOpen = i + 1; }
        } else if (c == '}') {
            if (!path.empty()) path.pop_back();
            havePending = false;
        }
        ++i;
    }
    (void)pendB;
    return s;
}
static std::string VdfQuote(const std::string& v) {
    std::string o = "\"";
    for (char c : v) {
        if (c == '\\' || c == '"') o += '\\';
        o += c;
    }
    return o + "\"";
}
static std::string OurOption() { return WideToUtf8(L"\"" + ExePath() + L"\" %command%"); }
// New LaunchOptions text: ours in front of the user's own extras (or only the extras when removing).
// Returns false if another tool's wrapper is already in there (then we don't touch it).
static bool NewOptions(const std::string& old, bool install, std::string& out) {
    std::string rest = Trim(old);
    size_t c = LowerA(old).find("%command%");
    if (c != std::string::npos) {
        if (LowerA(old.substr(0, c)).find("pumpkinloader.exe") == std::string::npos) return false;
        rest = Trim(old.substr(c + 9));
    }
    out = install ? OurOption() + (rest.empty() ? "" : " " + rest) : rest;
    return true;
}
static bool LaunchOptionSet() {
    std::string want = LowerA(OurOption());
    for (auto& f : LocalConfigs()) {
        std::vector<uint8_t> raw;
        if (!ReadAll(f, raw)) continue;
        VdfSpot s = FindSpot(std::string(raw.begin(), raw.end()));
        if (s.opt && LowerA(s.options).rfind(want, 0) == 0) return true;
    }
    return false;
}
// Writes the option into every Steam user's localconfig.vdf (a backup is kept next to it).
static bool WriteLaunchOption(bool install, std::wstring& err) {
    auto files = LocalConfigs();
    if (files.empty()) { err = L"no Steam user settings found"; return false; }
    int done = 0;
    for (auto& f : files) {
        std::vector<uint8_t> raw;
        if (!ReadAll(f, raw)) continue;
        std::string t(raw.begin(), raw.end());
        VdfSpot s = FindSpot(t);
        std::string opt;
        if (!NewOptions(s.options, install, opt)) { err = L"another tool already uses the launch options"; return false; }
        if (s.opt) t.replace(s.optB, s.optE - s.optB, VdfQuote(opt));
        else if (!install) continue;
        else if (s.app) t.insert(s.appOpen, "\n\t\t\t\t\t\t\"LaunchOptions\"\t\t" + VdfQuote(opt));
        else if (s.apps) t.insert(s.appsOpen, "\n\t\t\t\t\t\"618850\"\n\t\t\t\t\t{\n\t\t\t\t\t\t\"LaunchOptions\"\t\t" + VdfQuote(opt) + "\n\t\t\t\t\t}");
        else continue;
        std::wstring bak = f + L".PumpkinLoader-backup";
        if (!Exists(bak)) CopyFileW(f.c_str(), bak.c_str(), TRUE);
        std::wstring e2;
        if (!WriteFileSafe(f, (const uint8_t*)t.data(), (DWORD)t.size(), e2)) { err = e2; return false; }
        ++done;
    }
    if (install && !done) { err = L"Pumpkin Days was not found in the Steam user settings"; return false; }
    return true;
}
static void CopyToClipboard(const std::wstring& s) {
    if (!OpenClipboard(nullptr)) return;
    EmptyClipboard();
    size_t bytes = (s.size() + 1) * sizeof(wchar_t);
    if (HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
        memcpy(GlobalLock(g), s.c_str(), bytes);
        GlobalUnlock(g);
        if (!SetClipboardData(CF_UNICODETEXT, g)) GlobalFree(g);
    }
    CloseClipboard();
}
// Steam only reads/writes localconfig.vdf while it is closed, so close it for a moment if needed.
static std::atomic<bool> g_mayCloseSteam{false};  // asked on the UI thread before the task starts
static bool SetSteamOption(bool install) {
    std::wstring steam = SteamExe();
    bool wasRunning = ProcRunning(L"steam.exe");
    std::wstring line = L"\"" + ExePath() + L"\" %command%";
    if (wasRunning && !g_mayCloseSteam) {
        if (install) {
            CopyToClipboard(line);
            SetStatus(L"Copied! In Steam: Pumpkin Days > Properties > Launch Options, paste (Ctrl+V).");
        } else {
            SetStatus(L"Remember to clear Pumpkin Days' launch options in Steam (Properties).");
        }
        return false;
    }
    if (wasRunning) {
        SetStatus(L"Closing Steam for a moment...");
        ShellExecuteW(nullptr, L"open", steam.c_str(), L"-shutdown", nullptr, SW_SHOWNORMAL);
        for (int i = 0; i < 120 && ProcRunning(L"steam.exe"); ++i) Sleep(500);
        if (ProcRunning(L"steam.exe")) {
            if (install) CopyToClipboard(line);
            SetStatus(L"Steam did not close. Launch option copied: paste it in Pumpkin Days > Properties > Launch Options.");
            return false;
        }
        Sleep(1000);
    }
    std::wstring err;
    bool ok = WriteLaunchOption(install, err);
    if (wasRunning) ShellExecuteW(nullptr, L"open", steam.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if (!ok) {
        if (install) CopyToClipboard(line);
        SetStatus(L"Could not set the Steam launch option (" + err + L"). It is copied: paste it in Properties > Launch Options.");
    }
    return ok;
}

// Newest PumpkinLoader on GitHub, filled in by CheckGitHub() at startup ("" until known or if offline).
static std::mutex g_latestMu;
static std::wstring g_latestVer;
static std::wstring LatestOnGitHub() {
    std::lock_guard<std::mutex> l(g_latestMu);
    return g_latestVer;
}
// The newest version we know of: this program's own, or a newer release on GitHub.
static std::wstring NewestKnown() {
    std::wstring web = LatestOnGitHub();
    return !web.empty() && VerCmp(web, PL_VERSION_W) > 0 ? web : std::wstring(PL_VERSION_W);
}

// "0.7.3" from a program's version info, or "" if it has none.
static std::wstring FileVersion(const std::wstring& path) {
    DWORD h = 0, n = GetFileVersionInfoSizeW(path.c_str(), &h);
    if (!n) return L"";
    std::vector<uint8_t> b(n);
    VS_FIXEDFILEINFO* fi = nullptr;
    UINT len = 0;
    if (!GetFileVersionInfoW(path.c_str(), 0, n, b.data()) || !VerQueryValueW(b.data(), L"\\", (void**)&fi, &len) || !fi) return L"";
    return std::to_wstring(HIWORD(fi->dwFileVersionMS)) + L"." + std::to_wstring(LOWORD(fi->dwFileVersionMS)) + L"." +
           std::to_wstring(HIWORD(fi->dwFileVersionLS));
}
static std::wstring g_installedVer;  // version of the installed PumpkinLoader.exe
static State Detect() {
    if (!IsGameDir(g_game)) return State::NotFound;
    g_launchSet = LaunchOptionSet();
    bool any = Exists(ExePath()) || Exists(Bin() + L"\\" + kFiles[0].rel) || OldProxyPresent();
    if (!any) return State::NotInstalled;
    bool complete = Exists(ExePath()) && !OldProxyPresent();
    for (auto& p : kFiles) complete = complete && Exists(Bin() + L"\\" + p.rel);
    if (!complete) return State::Different;
    g_installedVer = FileVersion(ExePath());
    bool same;
    if (!g_installedVer.empty()) {
        same = VerCmp(g_installedVer, NewestKnown()) >= 0;  // older than this program or GitHub's latest = UPDATE
    } else {  // no version info (very old): compare the files
        same = VerCmp(NewestKnown(), PL_VERSION_W) <= 0 && SameAsSelf(ExePath());
        for (auto& p : kFiles) same = same && SameAsResource(Bin() + L"\\" + p.rel, p.id);
    }
    if (!same) return State::Different;
    return g_launchSet ? State::UpToDate : State::NeedsSteam;
}
static bool GameRunning() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe{sizeof(pe)};
    bool found = false;
    for (BOOL ok = Process32FirstW(snap, &pe); ok && !found; ok = Process32NextW(snap, &pe)) {
        if (_wcsicmp(pe.szExeFile, kGameExe) != 0 && _wcsicmp(pe.szExeFile, L"PumpkinOnline.exe") != 0) continue;
        // only the copy of the game in the selected folder matters; unknown path = assume it's ours
        found = true;
        if (HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID)) {
            wchar_t path[MAX_PATH * 2];
            DWORD n = (DWORD)std::size(path);
            if (QueryFullProcessImageNameW(p, 0, path, &n))
                found = _wcsnicmp(path, (g_game + L"\\").c_str(), g_game.size() + 1) == 0;
            CloseHandle(p);
        }
    }
    CloseHandle(snap);
    return found;
}
static bool WriteFileSafe(const std::wstring& path, const uint8_t* d, DWORD n, std::wstring& err) {
    std::wstring tmp = path + L".new";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) { err = LastErrorText(); return false; }
    DWORD wrote = 0;
    BOOL ok = WriteFile(h, d, n, &wrote, nullptr) && wrote == n;
    DWORD e = GetLastError();
    CloseHandle(h);
    if (!ok) { DeleteFileW(tmp.c_str()); err = LastErrorText(e); return false; }
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        err = LastErrorText();
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

// ---- latest release from GitHub
// A release has one asset, PumpkinLoader-<version>-<game version>.exe. That exe carries the loader
// files as resources, so they are read straight out of it (loaded as data, never run).
struct Release {
    std::wstring version, file;  // file = the downloaded exe in %TEMP%
    std::vector<uint8_t> exe;
    HMODULE mod = nullptr;
    ~Release() {
        if (mod) FreeLibrary(mod);
        if (!file.empty()) DeleteFileW(file.c_str());
    }
};
// Asks GitHub for the latest release: its version and the download link of its .exe.
static bool LatestRelease(std::wstring& ver, std::wstring& url, std::wstring& why) {
    if (!kGitHubRepo[0]) { why = L"no GitHub project set"; return false; }
    std::string body;
    DWORD st = 0;
    if (!HttpGet(std::wstring(L"https://api.github.com/repos/") + kGitHubRepo + L"/releases/latest", body, &st)) {
        why = st == 404 ? L"there is no release on GitHub yet" : st == 403 ? L"GitHub is busy, try again in a minute"
                                                                           : L"GitHub could not be reached";
        return false;
    }
    nlohmann::json j = nlohmann::json::parse(body, nullptr, false);
    if (!j.is_object()) { why = L"GitHub sent an answer PumpkinLoader does not understand"; return false; }
    ver = Utf8ToWide(j.value("tag_name", ""));
    if (!ver.empty() && (ver[0] == L'v' || ver[0] == L'V')) ver.erase(0, 1);
    url.clear();
    if (j.contains("assets") && j["assets"].is_array())
        for (const auto& a : j["assets"]) {
            std::string n = LowerA(a.value("name", ""));
            if (n.rfind("pumpkinloader", 0) == 0 && n.size() > 4 && n.compare(n.size() - 4, 4, ".exe") == 0) {
                url = Utf8ToWide(a.value("browser_download_url", ""));
                break;
            }
        }
    if (ver.empty() || url.empty()) { why = L"the latest release has no PumpkinLoader .exe"; return false; }
    return true;
}
// Background check at startup, so the main page can show UPDATE when GitHub has a newer loader.
static void CheckGitHub() {
    std::thread([] {
        std::wstring ver, url, why;
        if (LatestRelease(ver, url, why)) {
            std::lock_guard<std::mutex> l(g_latestMu);
            g_latestVer = ver;
        }
        PostMessageW(g_hwnd, WM_APP_LATEST, 0, 0);
    }).detach();
}

// ---- ABOUT ME: the author's public GitHub profile (name, bio, avatar...), asked once per run
struct AboutInfo {
    std::wstring name, login, bio, location, blog, url, since;
    int repos = -1, followers = -1;
};
static std::mutex g_aboutMu;
static AboutInfo g_about;
static std::string g_avatarData;            // picture bytes from GitHub; made into g_avatar on the UI thread
static std::unique_ptr<Bitmap> g_avatar;
static std::atomic<int> g_aboutState{0};     // 0 not asked, 1 asking, 2 have it, 3 failed
static void FetchAbout() {
    int st = g_aboutState.load();
    if (st == 1 || st == 2) return;
    g_aboutState = 1;
    std::thread([] {
        std::string body, img;
        AboutInfo a;
        bool ok = false;
        if (HttpGet(std::wstring(L"https://api.github.com/users/") + kAuthorGitHub, body, nullptr, 1u << 20)) {
            nlohmann::json j = nlohmann::json::parse(body, nullptr, false);
            if (j.is_object()) {
                auto str = [&](const char* k) { return j.contains(k) && j[k].is_string() ? Utf8ToWide(j[k].get<std::string>()) : std::wstring(); };
                auto num = [&](const char* k) { return j.contains(k) && j[k].is_number_integer() ? j[k].get<int>() : -1; };
                a.name = str("name"); a.login = str("login"); a.bio = str("bio"); a.location = str("location");
                a.blog = str("blog"); a.url = str("html_url");
                a.repos = num("public_repos"); a.followers = num("followers");
                std::wstring created = str("created_at");
                if (created.size() >= 4) a.since = created.substr(0, 4);
                ok = !a.login.empty();
                std::wstring av = str("avatar_url");
                if (ok && !av.empty()) HttpGet(av + (av.find(L'?') == std::wstring::npos ? L"?s=256" : L"&s=256"), img, nullptr, 4u << 20);
            }
        }
        {
            std::lock_guard<std::mutex> l(g_aboutMu);
            if (ok) { g_about = a; g_avatarData = std::move(img); }
        }
        g_aboutState = ok ? 2 : 3;
        PostMessageW(g_hwnd, WM_APP_ABOUT, ok ? 1 : 0, 0);
    }).detach();
}
static bool FetchLatestFromGitHub(Release& rel, std::wstring& why) {
    std::wstring ver, url;
    if (!LatestRelease(ver, url, why)) return false;
    {
        std::lock_guard<std::mutex> l(g_latestMu);
        g_latestVer = ver;
    }
    if (VerCmp(ver, PL_VERSION_W) < 0) { why = L"this program is newer than the latest release (" + ver + L")"; return false; }
    SetStatus(L"Downloading PumpkinLoader " + ver + L" from GitHub...");
    std::string data;
    if (!HttpGet(url, data)) { why = L"the download failed"; return false; }
    if (data.size() < 4096 || data[0] != 'M' || data[1] != 'Z') { why = L"the download is not a Windows program"; return false; }
    wchar_t t[MAX_PATH];
    GetTempPathW(MAX_PATH, t);
    rel.file = std::wstring(t) + L"PumpkinLoader-" + ver + L"-" + Stamp() + L".exe";
    std::wstring err;
    if (!WriteFileSafe(rel.file, (const uint8_t*)data.data(), (DWORD)data.size(), err)) { why = L"could not save the download: " + err; return false; }
    rel.mod = LoadLibraryExW(rel.file.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    bool ok = rel.mod != nullptr;
    for (auto& p : kFiles) {
        const uint8_t* d; DWORD n;
        ok = ok && Resource(p.id, d, n, rel.mod) && n > 2 && d[0] == 'M' && d[1] == 'Z';
    }
    if (!ok) { why = L"the downloaded program does not hold the loader files"; return false; }
    rel.exe.assign(data.begin(), data.end());
    rel.version = ver;
    return true;
}

static std::atomic<bool> g_useBuiltIn{false};  // Shift held on INSTALL: skip GitHub
static void DoInstall() {
    if (GameRunning()) { SetStatus(L"Close Pumpkin Days first, then press INSTALL again."); return; }
    Release rel;
    std::wstring why;
    bool web = false;
    if (g_useBuiltIn) {
        SetStatus(L"Shift was held: installing the files inside this program...");
        Sleep(800);
    } else {
        SetStatus(L"Getting the latest PumpkinLoader from GitHub...");
        web = FetchLatestFromGitHub(rel, why);
        if (!web) {
            SetStatus(L"Installing the files inside this program (" + why + L")...");
            Sleep(1800);
        }
    }
    const std::wstring ver = web ? rel.version : std::wstring(PL_VERSION_W);
    SHCreateDirectoryExW(nullptr, ModsDir().c_str(), nullptr);
    std::wstring err;
    std::vector<uint8_t> exe, cur;
    if (web) exe = rel.exe;
    else if (!ReadAll(SelfPath(), exe)) { SetStatus(L"Could not read this program's own file."); return; }
    if (!(ReadAll(ExePath(), cur) && cur == exe)) {
        SetStatus(L"Installing PumpkinLoader.exe...");
        std::wstring old = ExePath() + L".old";
        bool movedSelf = false;
        if (_wcsicmp(ExePath().c_str(), SelfPath().c_str()) == 0) {  // replacing the running program: move it aside first
            DeleteFileW(old.c_str());
            movedSelf = MoveFileExW(ExePath().c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
        }
        if (!WriteFileSafe(ExePath(), exe.data(), (DWORD)exe.size(), err)) {
            if (movedSelf) MoveFileExW(old.c_str(), ExePath().c_str(), 0);
            SetStatus(L"Could not write PumpkinLoader.exe: " + err + L". Try running PumpkinLoader.exe as administrator.");
            return;
        }
    }
    for (auto& p : kFiles) {
        const uint8_t* d; DWORD n;
        SetStatus(std::wstring(L"Installing ") + p.rel + L"...");
        if (!Resource(p.id, d, n, web ? rel.mod : nullptr)) { SetStatus(L"This program is damaged (missing built-in files)."); return; }
        if (!WriteFileSafe(Bin() + L"\\" + p.rel, d, n, err)) {
            SetStatus(std::wstring(L"Could not write ") + p.rel + L": " + err + L". Try running PumpkinLoader.exe as administrator.");
            return;
        }
        Sleep(150);
    }
    if (OldProxyPresent()) DeleteFileW((Bin() + L"\\xinput1_3.dll").c_str());  // 0.6 way of loading, not needed now
    SetStatus(L"Setting the Steam launch option...");
    if (!LaunchOptionSet() && !SetSteamOption(true)) return;  // status already says what to do
    std::wstring from = web ? L" (latest from GitHub)" : L"";
    if (web && VerCmp(ver, PL_VERSION_W) > 0) from += L". Restart PumpkinLoader.exe to use the new version";
    SetStatus(L"PumpkinLoader " + ver + L" is installed" + from + L"! Press Play in Steam or LAUNCH GAME.");
}

static void DoUninstall() {
    if (GameRunning()) { SetStatus(L"Close Pumpkin Days first, then press UNINSTALL again."); return; }
    if (LaunchOptionSet()) {
        SetStatus(L"Removing the Steam launch option...");
        SetSteamOption(false);
    }
    if (OldProxyPresent()) DeleteFileW((Bin() + L"\\xinput1_3.dll").c_str());
    for (auto& p : kFiles) DeleteFileW((Bin() + L"\\" + p.rel).c_str());
    std::wstring exe = ExePath();
    if (_wcsicmp(exe.c_str(), SelfPath().c_str()) == 0) {
        // running from the game folder: delete this exe a moment after it closes
        std::wstring cmd = L"cmd.exe /c ping -n 3 127.0.0.1 >nul & del /f /q \"" + exe + L"\"";
        STARTUPINFOW si{sizeof(si)};
        PROCESS_INFORMATION pi{};
        if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
        SetStatus(L"PumpkinLoader removed (this program deletes itself when you close it). Your mods were kept.");
        return;
    }
    DeleteFileW(exe.c_str());
    if (!LaunchOptionSet())
        SetStatus(L"PumpkinLoader removed. Your mods and settings in the PumpkinLoader folder were kept.");
}

static void RunTask(void (*fn)()) {
    if (g_busy.exchange(true)) return;
    PostMessageW(g_hwnd, WM_APP_REFRESH, 0, 0);
    std::thread([fn] {
        fn();
        g_state = Detect();
        g_rescan = true;
        g_busy = false;
        PostMessageW(g_hwnd, WM_APP_REFRESH, 0, 0);
    }).detach();
}

static void DescribeState() {
    switch (g_state) {
    case State::NotFound:     SetStatus(L"Pumpkin Days was not found. Press CHANGE FOLDER and pick it."); break;
    case State::NotInstalled: SetStatus(L"Pumpkin Days found. PumpkinLoader " + NewestKnown() + L" is not installed yet."); break;
    case State::UpToDate:
        SetStatus(L"");  // all fine: nothing to say, so no status bar
        break;
    case State::Different:
        if (!g_installedVer.empty() && VerCmp(g_installedVer, NewestKnown()) < 0)
            SetStatus(L"PumpkinLoader " + NewestKnown() + L" is out (you have " + g_installedVer + L"). Press UPDATE.");
        else
            SetStatus(L"An older or different PumpkinLoader is installed. Press UPDATE.");
        break;
    case State::NeedsSteam:   SetStatus(L"Installed, but Steam's launch option is missing. Press FIX STEAM."); break;
    }
}

// ---------------------------------------------------------------- launching the game
static DWORD SteamActiveUser() {
    DWORD v = 0, sz = sizeof(v);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam\\ActiveProcess", L"ActiveUser", RRF_RT_REG_DWORD, nullptr, &v, &sz);
    return v;
}
static void DoLaunch() {
    if (GameRunning()) { SetStatus(L"Pumpkin Days is already running."); return; }
    std::wstring steam = SteamExe();
    if (steam.empty()) { SetStatus(L"Steam was not found. Start Steam yourself, then press LAUNCH GAME again."); return; }
    if (!ProcRunning(L"steam.exe")) {
        SetStatus(L"Steam is not running, starting Steam...");
        ShellExecuteW(nullptr, L"open", steam.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        Sleep(1500);
    }
    if (!(ProcRunning(L"steam.exe") && SteamActiveUser() != 0)) {
        SetStatus(L"Waiting for Steam to be ready (logged in)...");
        int i = 0;
        for (; i < 240 && !(ProcRunning(L"steam.exe") && SteamActiveUser() != 0); ++i) Sleep(500);
        if (i == 240) { SetStatus(L"Steam is not ready yet. Log in to Steam, then press LAUNCH GAME again."); return; }
        Sleep(2000);  // let Steam finish starting up
    }
    bool viaUs = g_launchSet;
    SetStatus(viaUs ? L"Starting Pumpkin Days..." : L"Starting Pumpkin Days WITHOUT mods (Steam's launch option is not set)...");
    // Steam applies the launch option, so it starts PumpkinLoader.exe, which starts the game with the loader
    ShellExecuteW(nullptr, L"open", steam.c_str(), L"-applaunch 618850", nullptr, SW_SHOWNORMAL);
    for (int i = 0; i < 180; ++i) {
        if (GameRunning()) {
            if (viaUs) {
                // the copy Steam started takes this window's place and closes it (WM_PL_HANDOVER);
                // this is only the fallback for an older copy in the game folder that does not do that
                SetStatus(L"Pumpkin Days is running! Its console opens in this place.");
                Sleep(4000);
                PostMessageW(g_hwnd, WM_PL_HANDOVER, 0, 0);
            } else {
                SetStatus(L"Pumpkin Days is running (without mods).");
            }
            return;
        }
        Sleep(500);
    }
    SetStatus(L"Pumpkin Days has not started yet. Check Steam for a message.");
}

// ---------------------------------------------------------------- shell mode: Steam started us with %command%
// Steam launch option:  "<...>\Binaries\Win64\PumpkinLoader.exe" %command%
// %command% is "<game>\PumpkinOnline.exe" <args>. That small Unreal starter only runs
// PumpkinOnline\Binaries\Win64\PumpkinOnline-Win64-Shipping.exe with the same args, so we run that
// exe ourselves (paused), load PumpkinLoader.dll into it, let it run and show its console.
static bool g_shell = false;
static HANDLE g_gameProc = nullptr;
static DWORD g_gameExit = 0;
constexpr UINT WM_APP_GAMEEXIT = WM_APP + 2;

static std::wstring QuoteArg(const std::wstring& a) {
    if (!a.empty() && a.find_first_of(L" \t\"") == std::wstring::npos) return a;
    std::wstring o = L"\"";
    for (wchar_t c : a) {
        if (c == L'"') o += L'\\';
        o += c;
    }
    return o + L"\"";
}

// Starts a program as Explorer's child (IShellDispatch2::ShellExecute on the desktop's shell view),
// the way a double-click does. False if Explorer is not running.
static bool StartViaExplorer(const std::wstring& exe, const std::wstring& args) {
    bool ok = false;
    IShellWindows* windows = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(&windows)))) return false;
    VARIANT loc{}, root{};
    loc.vt = VT_I4; loc.lVal = CSIDL_DESKTOP;
    root.vt = VT_EMPTY;
    long hwnd = 0;
    IDispatch* disp = nullptr;
    if (SUCCEEDED(windows->FindWindowSW(&loc, &root, SWC_DESKTOP, &hwnd, SWFO_NEEDDISPATCH, &disp)) && disp) {
        IServiceProvider* sp = nullptr;
        IShellBrowser* browser = nullptr;
        IShellView* view = nullptr;
        IDispatch* bg = nullptr;
        IShellFolderViewDual* folderView = nullptr;
        IDispatch* app = nullptr;
        IShellDispatch2* shell = nullptr;
        if (SUCCEEDED(disp->QueryInterface(IID_PPV_ARGS(&sp))) &&
            SUCCEEDED(sp->QueryService(SID_STopLevelBrowser, IID_PPV_ARGS(&browser))) &&
            SUCCEEDED(browser->QueryActiveShellView(&view)) &&
            SUCCEEDED(view->GetItemObject(SVGIO_BACKGROUND, IID_PPV_ARGS(&bg))) &&
            SUCCEEDED(bg->QueryInterface(IID_PPV_ARGS(&folderView))) &&
            SUCCEEDED(folderView->get_Application(&app)) &&
            SUCCEEDED(app->QueryInterface(IID_PPV_ARGS(&shell)))) {
            BSTR file = SysAllocString(exe.c_str());
            VARIANT vArgs{}, vDir{}, vOp{}, vShow{};
            vArgs.vt = VT_BSTR; vArgs.bstrVal = SysAllocString(args.c_str());
            const std::wstring dir = exe.substr(0, exe.find_last_of(L"\\/"));
            vDir.vt = VT_BSTR; vDir.bstrVal = SysAllocString(dir.c_str());
            vOp.vt = VT_BSTR; vOp.bstrVal = SysAllocString(L"open");
            vShow.vt = VT_I4; vShow.lVal = SW_SHOWNORMAL;
            ok = SUCCEEDED(shell->ShellExecute(file, vArgs, vDir, vOp, vShow));
            SysFreeString(file);
            VariantClear(&vArgs); VariantClear(&vDir); VariantClear(&vOp);
        }
        for (IUnknown* u : std::initializer_list<IUnknown*>{shell, app, folderView, bg, view, browser, sp, disp})
            if (u) u->Release();
    }
    windows->Release();
    return ok;
}

static bool InjectDll(HANDLE proc, const std::wstring& dll, std::wstring& err) {
    size_t bytes = (dll.size() + 1) * sizeof(wchar_t);
    void* mem = VirtualAllocEx(proc, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!mem) { err = LastErrorText(); return false; }
    bool ok = false;
    if (WriteProcessMemory(proc, mem, dll.c_str(), bytes, nullptr)) {
        auto loadLib = reinterpret_cast<LPTHREAD_START_ROUTINE>(
            reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW")));
        if (HANDLE t = CreateRemoteThread(proc, nullptr, 0, loadLib, mem, 0, nullptr)) {
            WaitForSingleObject(t, 20000);
            DWORD code = 0;
            GetExitCodeThread(t, &code);
            CloseHandle(t);
            ok = code != 0;  // low 32 bits of the module handle; 0 = LoadLibrary failed
            if (!ok) err = L"LoadLibrary failed inside the game";
        } else {
            err = LastErrorText();
        }
    } else {
        err = LastErrorText();
    }
    VirtualFreeEx(proc, mem, 0, MEM_RELEASE);
    return ok;
}
static std::wstring ApplyGameData(bool off);

// Returns true if this start is a Steam %command% start (then the game was started here).
static bool StartGameFromSteam(std::wstring& problem) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return false;
    int k = -1;
    for (int i = 1; i < argc && k < 0; ++i) {
        size_t n = wcslen(argv[i]);
        if (n > 4 && _wcsicmp(argv[i] + n - 4, L".exe") == 0 && Exists(argv[i])) k = i;
    }
    if (k < 0) { LocalFree(argv); return false; }
    g_shell = true;
    fs::path given = argv[k];
    std::wstring args;
    bool noMods = false, noConsole = false;
    for (int i = k + 1; i < argc; ++i) {
        if (_wcsicmp(argv[i], L"-nomods") == 0) noMods = true;
        if (_wcsicmp(argv[i], L"-noconsole") == 0) noConsole = true;
        args += L" " + QuoteArg(argv[i]);
    }
    LocalFree(argv);
    // the real game exe: next to us, or found from the starter Steam gave us
    fs::path game = fs::path(SelfPath()).parent_path() / kGameExe;
    if (!fs::exists(game)) game = given.parent_path() / L"PumpkinOnline" / L"Binaries" / L"Win64" / kGameExe;
    if (_wcsicmp(given.filename().c_str(), kGameExe) == 0) game = given;
    bool useGiven = !fs::exists(game);
    if (useGiven) game = given;
    if (!noConsole) args += L" -noconsole";  // the log shows in this window instead
    g_game = NormalizeGameDir(game.parent_path().wstring());
    std::wstring cmd = QuoteArg(game.wstring()) + args;
    std::wstring cwd = game.parent_path().wstring();
    std::wstring dll = (game.parent_path() / L"PumpkinLoader" / L"PumpkinLoader.dll").wstring();
    bool inject = !noMods && !useGiven && fs::exists(dll);
    const std::wstring dataNote = ApplyGameData(!inject);  // the game reads its data tables when it starts
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(game.c_str(), cmd.data(), nullptr, nullptr, FALSE, inject ? CREATE_SUSPENDED : 0, nullptr,
                        cwd.c_str(), &si, &pi)) {
        problem = L"Could not start the game: " + LastErrorText();
        return true;
    }
    if (inject) {
        std::wstring err;
        if (!InjectDll(pi.hProcess, dll, err)) problem = L"The game started WITHOUT mods: could not load PumpkinLoader.dll (" + err + L").";
        ResumeThread(pi.hThread);
    } else if (noMods) {
        problem = L"Started with -nomods: no PumpkinLoader, no mods.";
    } else {
        problem = L"PumpkinLoader.dll was not found, so the game started without mods.";
    }
    if (problem.empty()) problem = dataNote;
    CloseHandle(pi.hThread);
    g_gameProc = pi.hProcess;
    std::thread([] {
        WaitForSingleObject(g_gameProc, INFINITE);
        GetExitCodeProcess(g_gameProc, &g_gameExit);
        PostMessageW(g_hwnd, WM_APP_GAMEEXIT, 0, 0);
    }).detach();
    return true;
}

// ---------------------------------------------------------------- console (pipes to the loader in the game)
static void AddLine(std::wstring time, std::wstring msg) {
    std::lock_guard<std::mutex> lk(g_logMu);
    g_lines.push_back({std::move(time), std::move(msg)});
    if (g_lines.size() > 5000) g_lines.pop_front();
}
static void CloseCmdPipe() {
    std::lock_guard<std::mutex> lk(g_cmdMu);
    if (g_cmdPipe != INVALID_HANDLE_VALUE) CloseHandle(g_cmdPipe);
    g_cmdPipe = INVALID_HANDLE_VALUE;
}
static void PipeThread() {
    for (;;) {
        HANDLE h = CreateFileW(L"\\\\.\\pipe\\PumpkinLoader.log", GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) { Sleep(1000); continue; }
        {
            std::lock_guard<std::mutex> lk(g_logMu);
            g_lines.clear();  // the game sends its recent lines again
        }
        g_pipeUp = true;
        PostMessageW(g_hwnd, WM_APP_REFRESH, 0, 0);
        std::string buf;
        char tmp[8192];
        DWORD got = 0;
        while (ReadFile(h, tmp, sizeof tmp, &got, nullptr) && got) {
            buf.append(tmp, got);
            bool added = false;
            for (size_t p; (p = buf.find('\n')) != std::string::npos;) {
                std::string line = buf.substr(0, p);
                buf.erase(0, p + 1);
                if (line.empty()) continue;  // keep-alive
                size_t tab = line.find('\t');
                if (tab == std::string::npos) AddLine(L"", Utf8ToWide(line));
                else AddLine(Utf8ToWide(line.substr(0, tab)), Utf8ToWide(line.substr(tab + 1)));
                added = true;
            }
            if (added) PostMessageW(g_hwnd, WM_APP_REFRESH, 0, 0);
        }
        CloseHandle(h);
        CloseCmdPipe();
        g_pipeUp = false;
        AddLine(L"", L"--- Pumpkin Days closed ---");
        PostMessageW(g_hwnd, WM_APP_REFRESH, 0, 0);
    }
}
static bool SendCommand(const std::wstring& cmd) {
    std::string s = WideToUtf8(cmd) + "\n";
    std::lock_guard<std::mutex> lk(g_cmdMu);
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (g_cmdPipe == INVALID_HANDLE_VALUE)
            g_cmdPipe = CreateFileW(L"\\\\.\\pipe\\PumpkinLoader.cmd", GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (g_cmdPipe == INVALID_HANDLE_VALUE) return false;
        DWORD wrote = 0;
        if (WriteFile(g_cmdPipe, s.data(), (DWORD)s.size(), &wrote, nullptr) && wrote == s.size()) return true;
        CloseHandle(g_cmdPipe);  // the game restarted: open the new pipe once
        g_cmdPipe = INVALID_HANDLE_VALUE;
    }
    return false;
}
static size_t LineCount() {
    std::lock_guard<std::mutex> lk(g_logMu);
    return g_lines.size();
}
static float ConMaxScroll() { return (std::max)(0.f, (std::max)(g_rowCount, LineCount()) * kLineH + 16 - LogRect().Height); }
static void SubmitInput() {
    wchar_t buf[1024];
    GetWindowTextW(g_edit, buf, 1024);
    std::wstring cmd = buf;
    while (!cmd.empty() && cmd.back() == L' ') cmd.pop_back();
    while (!cmd.empty() && cmd.front() == L' ') cmd.erase(0, 1);
    if (cmd.empty()) return;
    if (g_history.empty() || g_history.back() != cmd) g_history.push_back(cmd);
    g_histPos = g_history.size();
    SetWindowTextW(g_edit, L"");
    if (_wcsicmp(cmd.c_str(), L"clear") == 0) {
        std::lock_guard<std::mutex> lk(g_logMu);
        g_lines.clear();
    }
    if (!g_pipeUp) SetStatus(L"Pumpkin Days is not running. Press LAUNCH GAME first.");
    else if (!SendCommand(cmd)) SetStatus(L"Could not send the command to the game.");
    else SetStatus(L"Sent: " + cmd);
    g_follow = true;
    InvalidateRect(g_hwnd, nullptr, FALSE);
}

// ---------------------------------------------------------------- mods
// mod.json "Dependencies": ["PumpkinCamera", "someone/TheirMod"]. A plain name is a mod from GET MODS
// (the GitHub topic list) or an installed mod; "owner/Repo" is a GitHub repository.
static std::vector<std::wstring> ReadDeps(const nlohmann::json& j) {
    std::vector<std::wstring> out;
    if (j.contains("Dependencies") && j["Dependencies"].is_array())
        for (const auto& d : j["Dependencies"])
            if (d.is_string() && !d.get<std::string>().empty()) out.push_back(Utf8ToWide(d.get<std::string>()));
    return out;
}
static std::wstring DepName(const std::wstring& d) {  // "owner/Repo" -> "Repo"
    size_t k = d.find(L'/');
    return k == std::wstring::npos ? d : d.substr(k + 1);
}
static ModInfo ReadMod(const fs::path& dir) {
    ModInfo m;
    m.folder = dir.filename().wstring();
    m.name = m.folder;
    m.gameData = fs::is_directory(dir / L"GameData");
    m.content = fs::exists(dir / L"content.json") || m.gameData;
    std::ifstream f(dir / L"mod.json", std::ios::binary);
    if (!f) { m.noManifest = true; return m; }
    nlohmann::json j = nlohmann::json::parse(f, nullptr, false, true);  // comments allowed, like the loader
    if (j.is_discarded() || !j.is_object()) { m.noManifest = true; return m; }
    auto str = [&](const char* k) { return j.contains(k) && j[k].is_string() ? Utf8ToWide(j[k].get<std::string>()) : L""; };
    if (!str("Name").empty()) m.name = str("Name");
    m.version = str("Version");
    m.author = str("Author");
    m.desc = str("Description");
    m.dll = !str("Dll").empty();
    m.lua = !str("Lua").empty();
    if (j.contains("Enabled") && j["Enabled"].is_boolean()) m.enabled = j["Enabled"].get<bool>();
    if (j.contains("LoadOrder") && j["LoadOrder"].is_number_integer()) m.loadOrder = j["LoadOrder"].get<int>();
    m.deps = ReadDeps(j);
    return m;
}
static std::vector<ModInfo> ScanMods(const std::wstring& dir) {
    std::vector<ModInfo> out;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(dir, ec))
        if (e.is_directory(ec)) out.push_back(ReadMod(e.path()));
    std::sort(out.begin(), out.end(), [](const ModInfo& a, const ModInfo& b) { return _wcsicmp(a.name.c_str(), b.name.c_str()) < 0; });
    return out;
}
// ---- game data tables from mods (GameData folder)
// Pumpkin Days has its own data-table modding: PumpkinOnline\Content\Modding\Mod_Profiles\<profile>\...
// with .json files that change rows of the game's tables, and Modding_Settings.txt choosing ONE profile.
// A mod's GameData folder has the same layout as a profile (e.g. GameData\Blueprints\Data_Tables\X.json).
// Before the game starts, the profile the player had selected (their own edits) and then every enabled
// mod's GameData, in load order, are merged into the profile "PumpkinLoader", and that profile is selected.
// Merging: rows with the same RowName are combined field by field (the later mod wins), new rows are added.
static const wchar_t* kDataProfile = L"PumpkinLoader";

static std::wstring ModdingDir() { return g_game + L"\\PumpkinOnline\\Content\\Modding"; }

// Reads "Mod_Selector = X" from Modding_Settings.txt ("Default" if missing).
static std::string ReadSelector(std::vector<std::string>& lines) {
    lines.clear();
    std::ifstream f(fs::path(ModdingDir()) / L"Modding_Settings.txt");
    std::string line, sel = "Default";
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(line);
        size_t k = line.find("Mod_Selector");
        size_t eq = line.find('=');
        if (k != std::string::npos && eq != std::string::npos && line.find('#') != 0) {
            std::string v = line.substr(eq + 1);
            v.erase(0, v.find_first_not_of(" \t"));
            v.erase(v.find_last_not_of(" \t") + 1);
            if (!v.empty()) sel = v;
        }
    }
    return sel;
}
static bool WriteSelector(std::vector<std::string> lines, const std::string& sel) {
    bool found = false;
    for (auto& l : lines)
        if (l.find("Mod_Selector") != std::string::npos && l.find('=') != std::string::npos && l.find('#') != 0) {
            l = "Mod_Selector = " + sel;
            found = true;
        }
    if (!found) {
        if (lines.empty()) lines = {"# The mod profile to use", "Mod_Selector = " + sel, "",
                                    "# Retain previous logs by adding to the end of log files, or start log files from scratch every time?",
                                    "Retain_Previous_Logs = false"};
        else lines.insert(lines.begin(), "Mod_Selector = " + sel);
    }
    std::string out;
    for (auto& l : lines) out += l + "\r\n";
    std::error_code ec;
    fs::create_directories(ModdingDir(), ec);
    std::ofstream f(fs::path(ModdingDir()) / L"Modding_Settings.txt", std::ios::binary | std::ios::trunc);
    f << out;
    return (bool)f;
}

using OJson = nlohmann::ordered_json;
// Adds one table file into the merged set. Returns false if the file is not valid table JSON.
static bool MergeTable(std::map<std::wstring, std::pair<std::wstring, OJson>>& tables, const fs::path& file,
                       const std::wstring& rel) {
    std::ifstream f(file, std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(f)), {});
    if (text.size() >= 3 && (uint8_t)text[0] == 0xEF && (uint8_t)text[1] == 0xBB && (uint8_t)text[2] == 0xBF) text.erase(0, 3);
    OJson j = OJson::parse(text, nullptr, false, true);
    if (j.is_discarded() || !j.is_object() || !j.contains("Rows") || !j["Rows"].is_array()) return false;
    std::wstring key = rel;
    for (auto& c : key) c = (wchar_t)towlower(c);
    auto it = tables.find(key);
    if (it == tables.end()) {
        tables[key] = {rel, std::move(j)};
        return true;
    }
    OJson& into = it->second.second;
    for (auto& [k, v] : j.items())
        if (k != "Rows") into[k] = v;
    OJson& rows = into["Rows"];
    for (const auto& row : j["Rows"]) {
        OJson* same = nullptr;
        if (row.is_object() && row.contains("RowName"))
            for (auto& r : rows)
                if (r.is_object() && r.contains("RowName") && r["RowName"] == row["RowName"]) { same = &r; break; }
        if (!same) { rows.push_back(row); continue; }
        for (auto& [k, v] : row.items()) (*same)[k] = v;
    }
    return true;
}
static void AddTablesFrom(std::map<std::wstring, std::pair<std::wstring, OJson>>& tables, const fs::path& root,
                          std::vector<std::wstring>& bad) {
    std::error_code ec;
    for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path& p = it->path();
        if (it->is_directory(ec)) {
            if (it.depth() == 0 && _wcsicmp(p.filename().c_str(), L"Logs") == 0) it.disable_recursion_pending();
            continue;
        }
        if (_wcsicmp(p.extension().c_str(), L".json") != 0) continue;
        std::wstring rel = fs::relative(p, root, ec).wstring();
        if (!MergeTable(tables, p, rel)) bad.push_back(rel);
    }
}

// Builds and selects the "PumpkinLoader" profile from the mods' GameData (off = no mods: the player's
// own profile is selected again). Returns a short note for the status line ("" if nothing to say).
static std::wstring ApplyGameData(bool off) {
    if (!IsGameDir(g_game)) return L"";
    std::vector<std::string> lines;
    const std::string cur = ReadSelector(lines);
    const fs::path ours = fs::path(ModdingDir()) / L"Mod_Profiles" / kDataProfile;
    const fs::path baseFile = ours / L"_selected_before_PumpkinLoader.txt";
    std::string base = cur;
    if (_stricmp(cur.c_str(), WideToUtf8(kDataProfile).c_str()) == 0) {
        std::ifstream bf(baseFile);
        if (!(bf >> base)) base = "Default";
    }
    std::vector<ModInfo> mods;
    if (!off) {
        for (auto& m : ScanMods(ModsDir()))
            if (m.enabled && !m.noManifest && m.gameData) mods.push_back(m);
        std::sort(mods.begin(), mods.end(), [](const ModInfo& a, const ModInfo& b) {
            return a.loadOrder != b.loadOrder ? a.loadOrder < b.loadOrder : WideToUtf8(a.name) < WideToUtf8(b.name);
        });
    }
    if (mods.empty()) {  // nothing from mods: give the player their own profile back
        if (base != cur) WriteSelector(lines, base);
        return L"";
    }
    std::map<std::wstring, std::pair<std::wstring, OJson>> tables;
    std::vector<std::wstring> bad;
    fs::path baseDir = fs::path(ModdingDir()) / L"Mod_Profiles" / Utf8ToWide(base);
    std::string report = "Made by PumpkinLoader.exe when the game starts - do not edit, it is rebuilt every start.\r\n"
                         "Edit your own profile (" + base + ") or the mods' GameData folders instead.\r\n\r\nLayers, first to last:\r\n";
    if (fs::is_directory(baseDir)) {
        AddTablesFrom(tables, baseDir, bad);
        report += "  profile " + base + "\r\n";
    }
    for (auto& m : mods) {
        AddTablesFrom(tables, fs::path(ModsDir()) / m.folder / L"GameData", bad);
        report += "  mod " + WideToUtf8(m.name) + " " + WideToUtf8(m.version) + "\r\n";
    }
    // rebuild our profile (the game's Logs folder in it is kept)
    std::error_code ec;
    fs::create_directories(ours, ec);
    for (auto& e : fs::directory_iterator(ours, ec))
        if (_wcsicmp(e.path().filename().c_str(), L"Logs") != 0) fs::remove_all(e.path(), ec);
    int written = 0;
    for (auto& [key, t] : tables) {
        fs::path out = ours / t.first;
        fs::create_directories(out.parent_path(), ec);
        std::ofstream f(out, std::ios::binary | std::ios::trunc);
        f << t.second.dump(2);
        if (f) { ++written; report += "\r\n" + WideToUtf8(t.first); }
    }
    for (auto& b : bad) report += "\r\nSKIPPED (not valid table JSON with a Rows array): " + WideToUtf8(b);
    { std::ofstream bf(baseFile, std::ios::binary | std::ios::trunc); bf << base; }
    { std::ofstream rf(ours / L"_made_by_PumpkinLoader.txt", std::ios::binary | std::ios::trunc); rf << report; }
    WriteSelector(lines, WideToUtf8(kDataProfile));
    (void)written;  // the console says the game started; only problems are worth a line
    if (bad.empty()) return L"";
    return std::to_wstring(bad.size()) + L" game data file(s) of the mods skipped: not valid JSON.";
}

static std::vector<std::wstring> ConfigFiles(const std::wstring& dir) {
    std::vector<std::wstring> out;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(dir, ec)) {
        if (!e.is_regular_file(ec)) continue;
        std::wstring n = e.path().filename().wstring(), x = e.path().extension().wstring();
        if (_wcsicmp(n.c_str(), L"mod.json") == 0) continue;      // the loader's own file
        if (_wcsicmp(n.c_str(), L"content.json") == 0) continue;  // the mod's content, not settings
        if (_wcsicmp(x.c_str(), L".ini") == 0 || _wcsicmp(x.c_str(), L".json") == 0) out.push_back(n);
    }
    std::sort(out.begin(), out.end(), [](const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) < 0; });
    return out;
}
// An installed mod whose dependencies are not installed (or are off) does not load: the loader
// skips it. Also checks the dependencies of those dependencies.
static const ModInfo* FindInstalled(const std::vector<ModInfo>& mods, const std::wstring& dep) {
    std::wstring n = DepName(dep);
    for (const auto& m : mods)
        if (_wcsicmp(m.name.c_str(), n.c_str()) == 0 || _wcsicmp(m.folder.c_str(), n.c_str()) == 0) return &m;
    return nullptr;
}
static void MarkMissingDeps(std::vector<ModInfo>& mods) {
    for (auto& m : mods) m.missingDeps.clear();
    for (bool changed = true; changed;) {
        changed = false;
        for (auto& m : mods) {
            if (!m.missingDeps.empty()) continue;
            for (const auto& d : m.deps) {
                const ModInfo* o = FindInstalled(mods, d);
                if (o && o->enabled && o->missingDeps.empty()) continue;
                m.missingDeps = DepName(d) + (!o ? L"" : !o->enabled ? L" (off)" : L" (needs a mod too)");
                changed = true;
                break;
            }
        }
    }
}
static void Rescan() {
    g_on = IsGameDir(g_game) ? ScanMods(ModsDir()) : std::vector<ModInfo>{};
    for (auto& m : g_on) m.cfgFiles = ConfigFiles(ModsDir() + L"\\" + m.folder);
    MarkMissingDeps(g_on);
    std::lock_guard<std::mutex> lk(g_mu);
    if (g_webReady) {
        g_web.swap(g_webPending);
        g_webReady = false;
    }
    for (auto& w : g_web) {  // already installed?
        w.installed = false;
        for (auto& m : g_on)
            if (_wcsicmp(m.name.c_str(), w.name.c_str()) == 0 || _wcsicmp(m.folder.c_str(), w.folder.c_str()) == 0) {
                w.installed = true;
                w.instVer = m.version;
                w.missingDeps = m.missingDeps;
            }
    }
}
static std::wstring InUseHint(DWORD e) {
    return (e == ERROR_SHARING_VIOLATION || e == ERROR_ACCESS_DENIED) && GameRunning()
               ? L" - it is in use. Close Pumpkin Days and try again."
               : L": " + LastErrorText(e);
}
// Installed -> Windows Recycle Bin (the player can restore it from there).
static void RemoveMod(const ModInfo& m) {
    std::wstring dir = ModsDir() + L"\\" + m.folder;
    if (!ToRecycleBin(dir)) {
        SetStatus(L"Could not remove " + m.name + InUseHint(Exists(dir) ? ERROR_SHARING_VIOLATION : GetLastError()));
        return;
    }
    SetStatus(m.name + L" moved to the Recycle Bin. PumpkinLoader won't load it from the next game start.");
}

// Finds the folder that holds mod.json: dir itself or up to 2 levels below it.
static fs::path FindModRoot(const fs::path& dir, int depth = 0) {
    std::error_code ec;
    if (fs::exists(dir / L"mod.json", ec)) return dir;
    if (depth >= 2) return {};
    for (const auto& e : fs::directory_iterator(dir, ec))
        if (e.is_directory(ec))
            if (auto r = FindModRoot(e.path(), depth + 1); !r.empty()) return r;
    return {};
}
static bool Unzip(const std::wstring& zip, const std::wstring& dest) {
    wchar_t sys[MAX_PATH];
    GetSystemDirectoryW(sys, MAX_PATH);
    std::wstring cmd = L"\"" + std::wstring(sys) + L"\\tar.exe\" -xf \"" + zip + L"\" -C \"" + dest + L"\"";
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return false;
    WaitForSingleObject(pi.hProcess, 120000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return code == 0;
}

static std::wstring g_addPath;  // picked .zip or mod.json, for the worker
static void DoAddMod() {
    fs::path pick = g_addPath, tmp, root;
    std::error_code ec;
    std::wstring nameHint;
    if (_wcsicmp(pick.extension().c_str(), L".zip") == 0) {
        SetStatus(L"Unpacking " + pick.filename().wstring() + L"...");
        wchar_t t[MAX_PATH];
        GetTempPathW(MAX_PATH, t);
        tmp = fs::path(t) / (L"PumpkinLoaderMod_" + Stamp());
        fs::create_directories(tmp, ec);
        if (!Unzip(pick.wstring(), tmp.wstring())) {
            SetStatus(L"Could not unpack that zip.");
            fs::remove_all(tmp, ec);
            return;
        }
        root = FindModRoot(tmp);
        nameHint = pick.stem().wstring();
    } else {
        root = pick.parent_path();  // picked a mod.json
    }
    if (root.empty()) {
        SetStatus(L"That is not a PumpkinLoader mod (no mod.json inside).");
        if (!tmp.empty()) fs::remove_all(tmp, ec);
        return;
    }
    std::wstring folder = (root == tmp) ? nameHint : root.filename().wstring();
    if (!g_addFolder.empty()) folder = g_addFolder;  // downloaded from GitHub: the repository name
    std::wstring target = ModsDir() + L"\\" + folder, note;
    if (fs::equivalent(root, fs::path(target), ec)) { SetStatus(folder + L" is already installed."); return; }
    SHCreateDirectoryExW(nullptr, ModsDir().c_str(), nullptr);
    if (Exists(target)) {  // older copy -> Recycle Bin
        if (!ToRecycleBin(target)) {
            SetStatus(L"Could not replace the installed " + folder + InUseHint(ERROR_SHARING_VIOLATION));
            if (!tmp.empty()) fs::remove_all(tmp, ec);
            return;
        }
        note = L" The old copy is in the Recycle Bin.";
    }
    SetStatus(L"Copying " + folder + L"...");
    fs::copy(root, target, fs::copy_options::recursive, ec);
    if (!tmp.empty()) fs::remove_all(tmp, ec);
    if (ec) { SetStatus(L"Could not copy the mod: " + Utf8ToWide(ec.message())); return; }
    std::vector<ModInfo> now = ScanMods(ModsDir());
    MarkMissingDeps(now);
    for (const auto& m : now)
        if (_wcsicmp(m.folder.c_str(), folder.c_str()) == 0 && !m.missingDeps.empty() && g_addFolder.empty()) {
            SetStatus(m.name + L" added, but it needs " + m.missingDeps + L": get it in GET MODS (the purple one does not load until then)." + note);
            return;
        }
    SetStatus(ReadMod(target).name + L" added! It loads from the next game start." + note);
}

// ---------------------------------------------------------------- GET MODS (GitHub)
// Plain HTTPS GET with WinHTTP (follows redirects). Sends no personal data, only a program name.
static bool HttpGet(const std::wstring& url, std::string& out, DWORD* statusOut, size_t maxBytes) {
    out.clear();
    URL_COMPONENTS uc{sizeof(uc)};
    wchar_t host[256] = L"", path[2048] = L"";
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 2048;
    wchar_t extra[2048] = L"";
    uc.lpszExtraInfo = extra;
    uc.dwExtraInfoLength = 2048;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) return false;
    std::wstring ua = std::wstring(L"PumpkinLoader/") + PL_VERSION_W;
    HINTERNET ses = WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!ses) ses = WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!ses) return false;
    WinHttpSetTimeouts(ses, 10000, 10000, 20000, 60000);
    bool ok = false;
    DWORD status = 0;
    if (HINTERNET con = WinHttpConnect(ses, host, uc.nPort, 0)) {
        std::wstring target = std::wstring(path) + extra;
        if (HINTERNET req = WinHttpOpenRequest(con, L"GET", target.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                               uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)) {
            const wchar_t* hdr = L"Accept: application/vnd.github+json\r\n";
            if (WinHttpSendRequest(req, hdr, (DWORD)-1L, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(req, nullptr)) {
                DWORD len = sizeof(status);
                WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &len, WINHTTP_NO_HEADER_INDEX);
                ok = true;
                for (DWORD avail = 0; WinHttpQueryDataAvailable(req, &avail) && avail;) {
                    size_t at = out.size();
                    if (at + avail > maxBytes) { ok = false; break; }
                    out.resize(at + avail);
                    DWORD got = 0;
                    if (!WinHttpReadData(req, out.data() + at, avail, &got)) { ok = false; break; }
                    out.resize(at + got);
                }
            }
            WinHttpCloseHandle(req);
        }
        WinHttpCloseHandle(con);
    }
    WinHttpCloseHandle(ses);
    if (statusOut) *statusOut = status;
    return ok && status >= 200 && status < 300;
}

// "0.7.2" < "0.10.0"; missing parts count as 0.
static int VerCmp(const std::wstring& a, const std::wstring& b) {
    size_t i = 0, j = 0;
    while (i < a.size() || j < b.size()) {
        long x = 0, y = 0;
        while (i < a.size() && iswdigit(a[i])) x = x * 10 + (a[i++] - L'0');
        while (j < b.size() && iswdigit(b[j])) y = y * 10 + (b[j++] - L'0');
        if (x != y) return x < y ? -1 : 1;
        while (i < a.size() && !iswdigit(a[i])) ++i;
        while (j < b.size() && !iswdigit(b[j])) ++j;
    }
    return 0;
}

static void DoFetchWeb() {
    SetStatus(L"Searching GitHub for PumpkinLoader mods...");
    std::vector<ModInfo> list;
    std::wstring msg;
    std::string body;
    DWORD st = 0;
    std::wstring q = std::wstring(L"https://api.github.com/search/repositories?q=topic:") + kModTopic + L"&sort=updated&per_page=40";
    if (!HttpGet(q, body, &st)) {
        msg = st == 403 ? L"GitHub says: too many searches. Wait a minute and press Refresh."
                        : L"Could not reach GitHub. Check your internet connection and press Refresh.";
    } else {
        nlohmann::json j = nlohmann::json::parse(body, nullptr, false);
        if (j.is_object() && j.contains("items") && j["items"].is_array()) {
            for (const auto& r : j["items"]) {
                if (!r.is_object()) continue;
                ModInfo m;
                m.repo = Utf8ToWide(r.value("full_name", ""));
                m.branch = Utf8ToWide(r.value("default_branch", "main"));
                m.folder = Utf8ToWide(r.value("name", ""));
                m.name = m.folder;
                m.desc = r.contains("description") && r["description"].is_string() ? Utf8ToWide(r["description"].get<std::string>()) : L"";
                if (r.contains("owner") && r["owner"].is_object()) m.author = Utf8ToWide(r["owner"].value("login", ""));
                if (m.repo.empty()) continue;
                SetStatus(L"Reading " + m.repo + L"...");
                std::string mj;
                if (HttpGet(L"https://raw.githubusercontent.com/" + m.repo + L"/" + m.branch + L"/mod.json", mj)) {
                    nlohmann::json d = nlohmann::json::parse(mj, nullptr, false, true);
                    if (d.is_object()) {
                        auto str = [&](const char* k) { return d.contains(k) && d[k].is_string() ? Utf8ToWide(d[k].get<std::string>()) : L""; };
                        if (!str("Name").empty()) m.name = str("Name");
                        if (!str("Author").empty()) m.author = str("Author");
                        if (!str("Description").empty()) m.desc = str("Description");
                        m.version = str("Version");
                        m.loaderVer = str("LoaderVersion");
                        m.gameVer = str("GameVersion");
                        m.dll = !str("Dll").empty();
                        m.lua = !str("Lua").empty();
                        m.deps = ReadDeps(d);
                    } else m.noManifest = true;
                } else m.noManifest = true;
                if (m.noManifest) m.reason = L"no mod.json in the repository";
                else if (m.loaderVer.empty()) m.reason = L"mod.json has no LoaderVersion";
                else if (VerCmp(m.loaderVer, PL_VERSION_W) > 0) m.reason = L"needs PumpkinLoader " + m.loaderVer;
                else if (!m.gameVer.empty() && VerCmp(m.gameVer, kGameVersion) != 0) m.reason = L"made for game " + m.gameVer;
                m.compatible = m.reason.empty();
                list.push_back(m);
            }
            std::stable_sort(list.begin(), list.end(), [](const ModInfo& a, const ModInfo& b) { return a.compatible > b.compatible; });
            if (list.empty()) msg = std::wstring(L"No mods on GitHub yet. Mod makers: give your repository the topic \"") + kModTopic + L"\".";
        } else msg = L"GitHub sent an answer PumpkinLoader does not understand. Press Refresh to try again.";
    }
    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_webPending = std::move(list);
        g_webReady = true;
        g_webMsg = msg;
    }
    g_webFetched = true;
    size_t green = 0;
    for (auto& m : g_webPending) green += m.compatible;
    SetStatus(msg.empty() ? L"Found mods on GitHub. Green = works with PumpkinLoader " + std::wstring(PL_VERSION_W) + L" and Pumpkin Days " + kGameVersion + L"." : msg);
}

static bool InstallWebOne(const ModInfo& m) {
    SetStatus(L"Getting the latest " + m.name + L" from GitHub...");
    std::wstring url;
    std::string body;
    if (HttpGet(L"https://api.github.com/repos/" + m.repo + L"/releases/latest", body)) {  // a release with a .zip
        nlohmann::json j = nlohmann::json::parse(body, nullptr, false);
        if (j.is_object() && j.contains("assets") && j["assets"].is_array())
            for (const auto& a : j["assets"]) {
                std::string n = a.value("name", "");
                if (n.size() > 4 && _stricmp(n.c_str() + n.size() - 4, ".zip") == 0) { url = Utf8ToWide(a.value("browser_download_url", "")); break; }
            }
    }
    if (url.empty()) url = L"https://api.github.com/repos/" + m.repo + L"/zipball/" + m.branch;  // the repository itself
    std::string zip;
    if (!HttpGet(url, zip)) { SetStatus(L"Could not download " + m.name + L" from GitHub."); return false; }
    wchar_t t[MAX_PATH];
    GetTempPathW(MAX_PATH, t);
    std::wstring file = std::wstring(t) + L"PumpkinLoaderDownload_" + Stamp() + L".zip";
    {
        std::ofstream o(file, std::ios::binary);
        o.write(zip.data(), (std::streamsize)zip.size());
    }
    g_addPath = file;
    g_addFolder = m.folder;
    DoAddMod();
    g_addFolder.clear();
    DeleteFileW(file.c_str());
    return Exists(ModsDir() + L"\\" + m.folder + L"\\mod.json");
}

// Turns a mod on ("Enabled": true in its mod.json) if it was off.
static void EnableMod(const std::wstring& folder) {
    fs::path p = fs::path(ModsDir()) / folder / L"mod.json";
    nlohmann::json j;
    {
        std::ifstream f(p, std::ios::binary);
        if (!f) return;
        j = nlohmann::json::parse(f, nullptr, false, true);
    }
    if (!j.is_object() || !j.contains("Enabled") || !j["Enabled"].is_boolean() || j["Enabled"].get<bool>()) return;
    j["Enabled"] = true;
    std::ofstream o(p, std::ios::binary | std::ios::trunc);
    o << j.dump(2) << "\n";
}

// A dependency from GitHub: a mod of the GET MODS list (by name or repository name), else the
// repository "owner/Repo" itself (its mod.json on the default branch).
static bool ResolveWebDep(const std::wstring& dep, ModInfo& out) {
    const std::wstring n = DepName(dep);
    {
        std::lock_guard<std::mutex> lk(g_mu);
        for (const auto& w : g_web)
            if (_wcsicmp(w.name.c_str(), n.c_str()) == 0 || _wcsicmp(w.folder.c_str(), n.c_str()) == 0 ||
                _wcsicmp(w.repo.c_str(), dep.c_str()) == 0) { out = w; return !w.noManifest; }
    }
    if (dep.find(L'/') == std::wstring::npos) return false;
    std::string body, mj;
    if (!HttpGet(L"https://api.github.com/repos/" + dep, body)) return false;
    nlohmann::json r = nlohmann::json::parse(body, nullptr, false);
    if (!r.is_object()) return false;
    out = ModInfo{};
    out.repo = Utf8ToWide(r.value("full_name", ""));
    out.branch = Utf8ToWide(r.value("default_branch", "main"));
    out.folder = out.name = Utf8ToWide(r.value("name", ""));
    if (out.repo.empty() || !HttpGet(L"https://raw.githubusercontent.com/" + out.repo + L"/" + out.branch + L"/mod.json", mj)) return false;
    nlohmann::json d = nlohmann::json::parse(mj, nullptr, false, true);
    if (!d.is_object()) return false;
    if (d.contains("Name") && d["Name"].is_string()) out.name = Utf8ToWide(d["Name"].get<std::string>());
    out.deps = ReadDeps(d);
    return true;
}

// INSTALL in GET MODS: the mod and everything it needs. Dependencies (and theirs, and so on) come
// from GitHub when they are not installed yet, are installed first, and every one of them is turned on.
static void DoInstallWeb() {
    const ModInfo pick = g_webPick;
    const std::vector<ModInfo> installed = ScanMods(ModsDir());
    std::vector<ModInfo> order;          // to download, dependencies first
    std::vector<std::wstring> seen, enable, notFound;
    std::function<void(const ModInfo&, bool)> visit = [&](const ModInfo& m, bool download) {
        std::wstring key = DepName(m.folder.empty() ? m.name : m.folder);
        for (auto& c : key) c = (wchar_t)towlower(c);
        if (std::find(seen.begin(), seen.end(), key) != seen.end()) return;
        seen.push_back(key);
        for (const auto& d : m.deps) {
            if (const ModInfo* have = FindInstalled(installed, d)) {
                enable.push_back(have->folder);
                visit(*have, false);  // installed already: still check what it needs
                continue;
            }
            ModInfo web;
            SetStatus(L"Looking up " + DepName(d) + L" (needed by " + m.name + L")...");
            if (ResolveWebDep(d, web)) visit(web, true);
            else notFound.push_back(DepName(d));
        }
        if (download) order.push_back(m);
    };
    visit(pick, true);
    std::wstring failed;
    for (const auto& m : order) {
        if (!InstallWebOne(m)) { failed += (failed.empty() ? L"" : L", ") + m.name; continue; }
        enable.push_back(m.folder);
    }
    for (const auto& f : enable) EnableMod(f);
    std::wstring deps;
    for (const auto& m : order)
        if (&m != &order.back()) deps += (deps.empty() ? L"" : L", ") + m.name;
    if (!failed.empty()) SetStatus(L"Could not install " + failed + L". Press INSTALL to try again.");
    else if (!notFound.empty()) {
        std::wstring nf;
        for (const auto& n : notFound) nf += (nf.empty() ? L"" : L", ") + n;
        SetStatus(pick.name + L" installed, but it needs " + nf + L", which is not on GitHub. Its card stays purple until you add it.");
    } else if (!deps.empty())
        SetStatus(pick.name + L" installed, with what it needs: " + deps + L". All are on and load from the next game start.");
}

// ---------------------------------------------------------------- dialogs / shell
static bool PickPath(bool folders, const wchar_t* title, std::wstring& out) {
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return false;
    DWORD opt = 0;
    dlg->GetOptions(&opt);
    dlg->SetOptions(opt | FOS_FORCEFILESYSTEM | (folders ? FOS_PICKFOLDERS : FOS_FILEMUSTEXIST));
    dlg->SetTitle(title);
    if (!folders) {
        COMDLG_FILTERSPEC spec[] = {{L"PumpkinLoader mod (.zip or mod.json)", L"*.zip;mod.json"}};
        dlg->SetFileTypes(1, spec);
    }
    bool ok = false;
    if (SUCCEEDED(dlg->Show(g_hwnd))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item))) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                out = path;
                ok = true;
                CoTaskMemFree(path);
            }
            item->Release();
        }
    }
    dlg->Release();
    return ok;
}
static void PickGameFolder() {
    std::wstring p;
    if (!PickPath(true, L"Pick the Pumpkin Days folder (steamapps\\common\\Pumpkin Online)", p)) return;
    std::wstring d = NormalizeGameDir(p);
    if (d.empty()) {
        SetStatus(L"That is not the Pumpkin Days folder (no PumpkinOnline\\Binaries\\Win64 inside).");
        return;
    }
    g_game = d;
    g_state = Detect();
    Rescan();
    DescribeState();
}
static void Open(const std::wstring& what) {
    ShellExecuteW(g_hwnd, L"open", what.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

// ---------------------------------------------------------------- drawing helpers
static void RoundRect(GraphicsPath& p, RectF r, float rad) {
    float d = rad * 2;
    p.AddArc(r.X, r.Y, d, d, 180, 90);
    p.AddArc(r.GetRight() - d, r.Y, d, d, 270, 90);
    p.AddArc(r.GetRight() - d, r.GetBottom() - d, d, d, 0, 90);
    p.AddArc(r.X, r.GetBottom() - d, d, d, 90, 90);
    p.CloseFigure();
}
static void Text(Graphics& g, const std::wstring& s, FontFamily* fam, float size, RectF box, Color fill,
                 Color outline = Color(0, 0, 0, 0), float ow = 0, StringAlignment align = StringAlignmentCenter,
                 int style = FontStyleRegular) {
    GraphicsPath path;
    StringFormat sf;
    sf.SetAlignment(align);
    sf.SetLineAlignment(StringAlignmentCenter);
    sf.SetFormatFlags(StringFormatFlagsNoWrap);
    sf.SetTrimming(StringTrimmingEllipsisCharacter);
    path.AddString(s.c_str(), -1, fam, style, size, box, &sf);
    if (ow > 0) {
        Pen pen(outline, ow);
        pen.SetLineJoin(LineJoinRound);
        g.DrawPath(&pen, &path);
    }
    SolidBrush b(fill);
    g.FillPath(&b, &path);
}
static void Panel(Graphics& g, RectF r, float rad = 10.f, BYTE alpha = 240) {
    GraphicsPath p;
    RoundRect(p, r, rad);
    SolidBrush fill(Color(alpha, 252, 228, 204));
    g.FillPath(&fill, &p);
    Pen green(Color(255, 116, 178, 62), 3.f);
    g.DrawPath(&green, &p);
}

static std::vector<ModInfo>& ShownMods() { return g_showWeb ? g_web : g_on; }
static float MaxScroll() {
    if (g_showWeb) return 0;
    float content = ShownMods().size() * kRowH + 12;
    return (std::max)(0.f, content - ListRect().Height);
}
static RectF RowRect(size_t i) { return RectF(ListRect().X + 10, ListRect().Y + 8 + i * kRowH - g_scroll, ListRect().Width - 20, kRowH - 6); }

// ---- GET MODS cards: search + filter chips on top, 2 columns of cards, pages at the bottom
static RectF SearchRect() { return RectF(72, 140, 350, 34); }
static RectF CardArea() { return RectF(72, 184, 816, 256 + DY()); }
static const float kCardH = 122.f, kCardGap = 12.f;
static int CardRows() { return (std::max)(1, (int)((CardArea().Height + kCardGap) / (kCardH + kCardGap))); }
static int CardsPerPage() { return CardRows() * 2; }
static std::vector<size_t> WebFiltered() {
    std::vector<size_t> out;
    auto low = [](std::wstring t) { for (auto& c : t) c = (wchar_t)towlower(c); return t; };
    std::wstring q = low(g_query);
    for (size_t i = 0; i < g_web.size(); ++i) {
        const ModInfo& m = g_web[i];
        if (g_fWorks && !m.compatible) continue;
        if (g_fNew && m.installed) continue;
        if (g_fType == 1 && !m.dll) continue;
        if (g_fType == 2 && !m.lua) continue;
        if (g_fType == 3 && (m.dll || m.lua || m.noManifest)) continue;
        if (!q.empty() && low(m.name + L" " + m.desc + L" " + m.author + L" " + m.repo).find(q) == std::wstring::npos) continue;
        out.push_back(i);
    }
    return out;
}
static int WebPages() { return (std::max)(1, ((int)WebFiltered().size() + CardsPerPage() - 1) / CardsPerPage()); }
static RectF CardRect(int slot) {
    RectF a = CardArea();
    int rows = CardRows();
    float w = (a.Width - kCardGap) / 2, h = (a.Height - (rows - 1) * kCardGap) / rows;
    return RectF(a.X + (slot % 2) * (w + kCardGap), a.Y + (slot / 2) * (h + kCardGap), w, (std::min)(h, kCardH + 30));
}
static void UpdateSearchBox() { if (g_search) ShowWindow(g_search, g_page == Page::Mods && g_showWeb ? SW_SHOW : SW_HIDE); }

static void LayoutButtons() {
    g_buttons.clear();
    if (g_page == Page::Main) {
        std::wstring install = L"INSTALL";
        if (g_state == State::UpToDate) install = L"REINSTALL";
        if (g_state == State::Different) install = L"UPDATE";
        if (g_state == State::NeedsSteam) install = L"FIX STEAM";
        g_buttons.push_back({B_LAUNCH, RectF(290, 298 + DY() / 2, 380, 52), L"LAUNCH GAME", false});
        const wchar_t* grid[] = {install.c_str(), L"UNINSTALL", L"MANAGE MODS", L"CONSOLE", L"CHANGE FOLDER", L"EXIT"};
        int ids[] = {B_INSTALL, B_UNINSTALL, B_MANAGE, B_CONSOLE, B_FOLDER, B_EXIT};
        for (int i = 0; i < 6; ++i)
            g_buttons.push_back({ids[i], RectF(i % 2 ? 485.f : 225.f, 364.f + DY() / 2 + (i / 2) * 48.f, 250, 40), grid[i], false});
        g_buttons.push_back({B_GITHUB, RectF(60, 598 + DY(), 120, 30), L"GitHub", true});
        g_buttons.push_back({B_LOG, RectF(186, 598 + DY(), 120, 30), L"Open Log", true});
        g_buttons.push_back({B_GAMEDIR, RectF(312, 598 + DY(), 140, 30), L"Game Folder", true});
        g_buttons.push_back({B_ABOUT, RectF(458, 598 + DY(), 120, 30), L"About Me", true});
        g_buttons.push_back({B_DEVDOCS, RectF(584, 598 + DY(), 120, 30), L"Dev Docs", true});
    } else if (g_page == Page::About) {
        g_buttons.push_back({B_BACK, RectF(60, 598 + DY(), 120, 30), L"< Back", true});
        g_buttons.push_back({B_ABOUT_PROFILE, RectF(186, 598 + DY(), 150, 30), L"GitHub Profile", true});
        g_buttons.push_back({B_DEVDOCS, RectF(342, 598 + DY(), 120, 30), L"Dev Docs", true});
        if (g_aboutState == 3) g_buttons.push_back({B_ABOUT_RETRY, RectF(468, 598 + DY(), 100, 30), L"Retry", true});
    } else if (g_page == Page::Console) {
        g_buttons.push_back({B_SEND, RectF(InputRect().GetRight() + 10, InputRect().Y, 900 - InputRect().GetRight() - 10, InputRect().Height), L"SEND", false});
        g_buttons.push_back({B_BACK, RectF(60, 598 + DY(), 120, 30), L"< Back", true});
        g_buttons.push_back({B_CLEAR, RectF(186, 598 + DY(), 120, 30), L"Clear", true});
        g_buttons.push_back({B_LOG, RectF(312, 598 + DY(), 150, 30), L"Open Log File", true});
    } else if (g_page == Page::Edit) {
        size_t n = g_cfgMod.cfgFiles.size();
        float w = n ? (std::min)(220.f, (700.f - (n - 1) * 8.f) / n) : 0;  // room for Open File on the right
        for (size_t k = 0; k < n; ++k)
            g_buttons.push_back({B_FILE + (int)k, RectF(60 + k * (w + 8), 80, w, 38), g_cfgMod.cfgFiles[k], false});
        g_buttons.push_back({B_BACK, RectF(60, 598 + DY(), 120, 30), L"< Back", true});
        g_buttons.push_back({B_CFG_SAVE, RectF(186, 598 + DY(), 120, 30), L"Save", true});
        g_buttons.push_back({B_CFG_REVERT, RectF(312, 598 + DY(), 120, 30), L"Undo All", true});
        g_buttons.push_back({B_CFG_FOLDER, RectF(438, 598 + DY(), 150, 30), L"Open Folder", true});
        g_buttons.push_back({B_CFG_TEXT, RectF(780, 84, 120, 30), L"Open File", true});
    } else {
        g_buttons.push_back({B_TAB_ON, RectF(60, 80, 276, 38), L"INSTALLED (" + std::to_wstring(g_on.size()) + L")", false});
        g_buttons.push_back({B_TAB_WEB, RectF(344, 80, 276, 38), L"GET MODS", false});
        g_buttons.push_back({B_ADDMOD, RectF(628, 80, 272, 38), L"ADD MOD...", false});
        auto& mods = ShownMods();
        if (g_showWeb) {
            static const wchar_t* types[] = {L"TYPE: ANY", L"TYPE: DLL", L"TYPE: LUA", L"TYPE: CONTENT"};
            g_buttons.push_back({B_F_WORKS, RectF(432, 140, 140, 34), L"WORKS ONLY", false});
            g_buttons.push_back({B_F_NEW, RectF(580, 140, 150, 34), L"NOT INSTALLED", false});
            g_buttons.push_back({B_F_TYPE, RectF(738, 140, 150, 34), types[g_fType & 3], false});
            auto list = WebFiltered();
            g_webPage = (std::max)(0, (std::min)(g_webPage, WebPages() - 1));
            int per = CardsPerPage();
            for (int k = 0; k < per && g_webPage * per + k < (int)list.size(); ++k) {
                const ModInfo& m = g_web[list[g_webPage * per + k]];
                RectF c = CardRect(k);
                std::wstring label = !m.installed ? L"Install" : VerCmp(m.version, m.instVer) > 0 ? L"Update" : L"Reinstall";
                g_buttons.push_back({B_ROW + (int)list[g_webPage * per + k], RectF(c.GetRight() - 112, c.GetBottom() - 38, 100, 30), label, true});
            }
            float py = CardArea().GetBottom() + 8;
            g_buttons.push_back({B_PG_PREV, RectF(72, py, 110, 30), L"< Prev", true});
            g_buttons.push_back({B_PG_NEXT, RectF(778, py, 110, 30), L"Next >", true});
        }
        for (size_t i = 0; i < mods.size() && !g_showWeb; ++i) {
            RectF row = RowRect(i);
            RectF b(row.GetRight() - 124, row.Y + (row.Height - 32) / 2, 112, 32);
            if (b.Y >= ListRect().Y + 4 && b.GetBottom() <= ListRect().GetBottom() - 4)  // only fully visible ones are clickable
            {
                g_buttons.push_back({B_ROW + (int)i, b, L"Remove", true});
                if (!mods[i].cfgFiles.empty()) {
                    RectF sb = b;
                    sb.Offset(-120, 0);
                    g_buttons.push_back({B_SET + (int)i, sb, L"Settings", true});
                }
            }
        }
        g_buttons.push_back({B_BACK, RectF(60, 598 + DY(), 120, 30), L"< Back", true});
        g_buttons.push_back({B_OPEN_MODS, RectF(186, 598 + DY(), 170, 30), L"Open Mods Folder", true});
        if (g_showWeb) g_buttons.push_back({B_WEB_REFRESH, RectF(362, 598 + DY(), 120, 30), L"Refresh", true});
    }
    g_buttons.push_back({B_MIN, RectF(844 + g_ox, 12, 30, 30), L"_", true});  // window's top-right corner
    g_buttons.push_back({B_MAX, RectF(880 + g_ox, 12, 30, 30), IsZoomed(g_hwnd) ? L"\u2750" : L"\u25A1", true});
    g_buttons.push_back({B_CLOSE, RectF(916 + g_ox, 12, 30, 30), L"X", true});
}
static bool Enabled(int id) {
    if (g_busy) return id == B_EXIT || id == B_CLOSE || id == B_MIN || id == B_MAX || id == B_GITHUB || id == B_DEVDOCS;
    bool game = IsGameDir(g_game);
    switch (id) {
    case B_INSTALL: return g_state != State::NotFound;
    case B_UNINSTALL: return g_state == State::UpToDate || g_state == State::Different || g_state == State::NeedsSteam;
    case B_MANAGE: return game;
    case B_LAUNCH: return game;
    case B_LOG: return game && Exists(LoaderDir() + L"\\PumpkinLoader.log");
    case B_GAMEDIR: return game;
    case B_OPEN_MODS: return game;
    case B_CFG_SAVE: return !g_cfgLocked && g_cfgDirty;
    case B_CFG_REVERT: return !g_cfgLocked && g_cfgDirty;
    case B_PG_PREV: return g_webPage > 0;
    case B_PG_NEXT: return g_webPage < WebPages() - 1;
    default: return true;
    }
}

static void DrawButton(Graphics& g, const Button& b) {
    bool en = Enabled(b.id), hot = en && g_hover == b.id, down = hot && g_down == b.id;
    bool selectedTab = (b.id == B_TAB_ON && !g_showWeb) || (b.id == B_TAB_WEB && g_showWeb) || (b.id == B_LAUNCH && en) || (b.id == B_F_WORKS && g_fWorks) ||
                       (b.id == B_F_NEW && g_fNew) || (b.id == B_F_TYPE && g_fType != 0) ||
                       (g_page == Page::Edit && b.id == B_FILE + g_cfgFile);
    RectF r = b.r;
    if (down) r.Offset(0, 2);
    float rad = b.mini ? 6.f : 7.f;
    if (b.id == B_CLOSE || b.id == B_MIN || b.id == B_MAX) rad = 15.f;
    {
        GraphicsPath sh;
        RectF s = r;
        s.Offset(0, down ? 1.f : 3.f);
        RoundRect(sh, s, rad);
        SolidBrush sb(Color(70, 40, 20, 10));
        g.FillPath(&sb, &sh);
    }
    GraphicsPath p;
    RoundRect(p, r, rad);
    Color top = b.mini ? Color(255, 160, 104, 82) : Color(255, 250, 244, 228);
    Color bot = b.mini ? Color(255, 128, 78, 60) : Color(255, 232, 220, 192);
    if (hot) top = b.mini ? Color(255, 182, 124, 98) : Color(255, 255, 252, 240);
    if ((b.id == B_TAB_ON || b.id == B_TAB_WEB || b.id == B_F_WORKS || b.id == B_F_NEW || b.id == B_F_TYPE ||
         (g_page == Page::Edit && b.id >= B_FILE)) && !selectedTab) { top = Color(255, 214, 196, 166); bot = Color(255, 194, 174, 142); }
    if (!en) { top = Color(255, 205, 196, 180); bot = Color(255, 180, 170, 152); }
    LinearGradientBrush fill(PointF(0, r.Y), PointF(0, r.GetBottom()), top, bot);
    g.FillPath(&fill, &p);
    Color edge = (hot || selectedTab) ? Color(255, 108, 168, 60) : Color(255, 122, 62, 51);  // green like PATCH NOTES
    Pen pen(edge, (hot || selectedTab) ? 3.f : 2.f);
    g.DrawPath(&pen, &p);
    GraphicsPath inner;
    RectF ir = r;
    ir.Inflate(-3, -3);
    RoundRect(inner, ir, rad - 2 > 1 ? rad - 2 : 1);
    Pen hl(Color(90, 255, 255, 255), 1.f);
    g.DrawPath(&hl, &inner);

    Color txt = en ? Color(255, 92, 44, 34) : Color(255, 140, 128, 118);
    if (b.mini) txt = en ? Color(255, 255, 240, 214) : Color(255, 220, 210, 200);
    float size = b.mini ? 17.f : (r.Height < 40 ? 21.f : r.Height > 46 ? 31.f : 25.f);
    for (; size > 11.f; size -= 1.f) {  // shrink long labels so they fit
        Font f(g_family, size, FontStyleRegular, UnitPixel);
        RectF box;
        g.MeasureString(b.text.c_str(), -1, &f, PointF(0, 0), &box);
        if (box.Width <= r.Width - 20) break;
    }
    RectF tr = r;
    tr.Offset(0, 1);
    Text(g, b.text, g_family, size, tr, txt, b.mini ? Color(160, 60, 30, 20) : Color(200, 255, 248, 232),
         b.mini ? 2.f : 3.f);
}

static void DrawWoodFallback(Graphics& g, float LW) {
    LinearGradientBrush bg(PointF(0, 0), PointF(0, g_lh), Color(255, 172, 120, 84), Color(255, 150, 100, 68));
    g.FillRectangle(&bg, 0.f, 0.f, LW, g_lh);
    uint32_t seed = 12345;
    auto rnd = [&](float a, float b) { seed = seed * 1664525u + 1013904223u; return a + (b - a) * ((seed >> 8) / 16777216.f); };
    for (int i = 0; i < 260; ++i) {
        float y = rnd(0, g_lh), x = rnd(-100, LW), w = rnd(60, 360), h = rnd(2, 9);
        SolidBrush s(Color((BYTE)rnd(18, 50), 90, 56, 34));
        g.FillEllipse(&s, x, y, w, h);
    }
}

static void Badge(Graphics& g, float& right, float y, const wchar_t* text, Color c) {
    float w = 14.f + 8.5f * (float)wcslen(text);
    RectF r(right - w, y, w, 22);
    GraphicsPath p;
    RoundRect(p, r, 11);
    SolidBrush b(c);
    g.FillPath(&b, &p);
    Text(g, text, g_family, 14.f, r, Color(255, 255, 255, 255));
    right -= w + 6;
}

// A sad pumpkin: shown when GET MODS finds nothing.
static void DrawSadPumpkin(Graphics& g, float cx, float cy, float r) {
    SolidBrush stem(Color(255, 108, 78, 40));
    GraphicsPath sp;
    RoundRect(sp, RectF(cx - r * 0.1f, cy - r * 1.02f, r * 0.2f, r * 0.34f), r * 0.06f);
    g.FillPath(&stem, &sp);
    SolidBrush leaf(Color(255, 116, 178, 62));
    g.FillEllipse(&leaf, cx + r * 0.06f, cy - r * 0.98f, r * 0.42f, r * 0.18f);
    Color body(255, 238, 132, 38), dark(255, 196, 92, 22);
    SolidBrush b(body);
    Pen edge(dark, r * 0.05f);
    float lobes[][2] = {{-0.55f, 0.62f}, {0.55f, 0.62f}, {-0.25f, 0.78f}, {0.25f, 0.78f}};
    for (auto& l : lobes) {
        float w = r * l[1] * 1.6f, h = r * 1.5f;
        g.FillEllipse(&b, cx + r * l[0] - w / 2, cy - h / 2 + r * 0.05f, w, h);
        g.DrawEllipse(&edge, cx + r * l[0] - w / 2, cy - h / 2 + r * 0.05f, w, h);
    }
    g.FillEllipse(&b, cx - r * 0.42f, cy - r * 0.7f, r * 0.84f, r * 1.5f);
    SolidBrush face(Color(255, 82, 40, 20));
    for (int sgn = -1; sgn <= 1; sgn += 2) {  // eyes drooping to the outside
        PointF eye[3] = {PointF(cx + sgn * r * 0.14f, cy - r * 0.24f), PointF(cx + sgn * r * 0.48f, cy - r * 0.06f),
                         PointF(cx + sgn * r * 0.16f, cy + r * 0.02f)};
        g.FillPolygon(&face, eye, 3);
        Pen brow(Color(255, 82, 40, 20), r * 0.06f);
        brow.SetStartCap(LineCapRound);
        brow.SetEndCap(LineCapRound);
        g.DrawLine(&brow, cx + sgn * r * 0.14f, cy - r * 0.36f, cx + sgn * r * 0.46f, cy - r * 0.24f);
    }
    Pen mouth(Color(255, 82, 40, 20), r * 0.09f);
    mouth.SetStartCap(LineCapRound);
    mouth.SetEndCap(LineCapRound);
    g.DrawArc(&mouth, cx - r * 0.32f, cy + r * 0.24f, r * 0.64f, r * 0.4f, 200, 140);  // frown
    SolidBrush tear(Color(230, 110, 170, 230));
    g.FillEllipse(&tear, cx + r * 0.34f, cy + r * 0.06f, r * 0.1f, r * 0.16f);
}

static void DrawWebPage(Graphics& g) {
    Panel(g, ListRect(), 12.f);
    {   // search box frame (the edit control sits inside)
        GraphicsPath p;
        RoundRect(p, SearchRect(), 8);
        SolidBrush f(Color(255, 255, 250, 238));
        g.FillPath(&f, &p);
        Pen e(Color(255, 122, 62, 51), 2.f);
        g.DrawPath(&e, &p);
        Text(g, L"\u2315", g_uiFamily.get(), 18.f, RectF(SearchRect().X + 6, SearchRect().Y, 24, 34), Color(255, 140, 96, 76));
    }
    auto list = WebFiltered();
    bool searching;
    std::wstring msg;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        searching = g_busy || !g_webFetched;
        msg = g_webMsg;
    }
    if (list.empty()) {
        RectF a = CardArea();
        if (searching && g_web.empty()) {
            Text(g, L"Searching GitHub...", g_family, 24.f, a, Color(255, 140, 96, 76));
        } else {
            DrawSadPumpkin(g, a.X + a.Width / 2, a.Y + a.Height / 2 - 26, 62.f);
            std::wstring t = !g_web.empty() ? L"No mods match your search or filters." : msg.empty() ? L"No mods found." : msg;
            Text(g, t, g_family, 20.f, RectF(a.X, a.Y + a.Height / 2 + 52, a.Width, 30), Color(255, 140, 96, 76));
        }
    }
    int per = CardsPerPage();
    for (int k = 0; k < per && g_webPage * per + k < (int)list.size(); ++k) {
        const ModInfo& m = g_web[list[g_webPage * per + k]];
        RectF c = CardRect(k);
        GraphicsPath cp;
        RoundRect(cp, c, 10);
        {
            GraphicsPath sh;
            RectF s = c;
            s.Offset(0, 3);
            RoundRect(sh, s, 10);
            SolidBrush sb(Color(50, 40, 20, 10));
            g.FillPath(&sb, &sh);
        }
        // green = works, red = not compatible, purple = installed but a mod it needs is missing
        const bool purple = m.installed && !m.missingDeps.empty();
        LinearGradientBrush fill(PointF(0, c.Y), PointF(0, c.GetBottom()),
                                 purple ? kPurpleTop : m.compatible ? Color(255, 222, 244, 204) : Color(255, 252, 218, 208),
                                 purple ? kPurpleBottom : m.compatible ? Color(255, 196, 230, 172) : Color(255, 240, 190, 178));
        g.FillPath(&fill, &cp);
        Pen edge(purple ? kPurpleEdge : m.compatible ? Color(255, 92, 160, 56) : Color(255, 196, 64, 48), 3.f);
        g.DrawPath(&edge, &cp);
        float right = c.GetRight() - 10;
        Badge(g, right, c.Y + 10, m.compatible ? L"WORKS" : L"NOT COMPATIBLE", m.compatible ? Color(255, 76, 150, 46) : Color(255, 190, 56, 40));
        if (m.installed) Badge(g, right, c.Y + 10, L"INSTALLED", Color(255, 120, 100, 80));
        if (purple) Badge(g, right, c.Y + 10, L"NEEDS A MOD", kPurpleEdge);
        if (m.lua) Badge(g, right, c.Y + 10, L"LUA", Color(255, 60, 110, 170));
        if (m.dll) Badge(g, right, c.Y + 10, L"DLL", Color(255, 170, 70, 50));
        {   // title: shrink the font until the whole name fits next to the badges
            const float tw = right - c.X - 14;
            float size = 21.f;
            for (; size > 12.f; size -= 0.5f) {
                Font f(g_family, size, FontStyleRegular, UnitPixel);
                RectF b;
                g.MeasureString(m.name.c_str(), -1, &f, PointF(0, 0), &b);
                if (b.Width <= tw) break;
            }
            Text(g, m.name, g_family, size, RectF(c.X + 12, c.Y + 6, tw, 28), Color(255, 92, 44, 34), Color(0, 0, 0, 0), 0,
                 StringAlignmentNear);
        }
        std::wstring meta = m.version.empty() ? L"" : L"v" + m.version;
        if (!m.author.empty()) meta += (meta.empty() ? L"by " : L"  \u00B7  by ") + m.author;
        meta += (meta.empty() ? L"" : L"  \u00B7  ") + std::wstring(L"github.com/") + m.repo;
        Text(g, meta, g_uiFamily.get(), 11.5f, RectF(c.X + 12, c.Y + 36, c.Width - 24, 16), Color(255, 128, 88, 66), Color(0, 0, 0, 0), 0,
             StringAlignmentNear);
        {   // description: only whole lines (two when they fit), cut at a word with "..."
            Font f(g_uiFamily.get(), 11.5f, FontStyleRegular, UnitPixel);
            StringFormat sf;
            sf.SetFormatFlags(StringFormatFlagsLineLimit);
            sf.SetTrimming(StringTrimmingEllipsisWord);
            SolidBrush tb(Color(255, 100, 60, 44));
            std::wstring d = m.desc.empty() ? L"(no description)" : m.desc;
            const float line = f.GetHeight(&g);
            float h = c.GetBottom() - 36 - (c.Y + 54);
            h = (std::max)(line, std::floor(h / line) * line + 1);
            g.DrawString(d.c_str(), -1, &f, RectF(c.X + 12, c.Y + 54, c.Width - 24, h), &sf, &tb);
        }
        std::wstring req = m.compatible ? L"\u2714 PumpkinLoader " + m.loaderVer + L"+" + (m.gameVer.empty() ? L"" : L"  \u00B7  game " + m.gameVer)
                                        : L"\u2716 " + m.reason;
        if (m.installed && !m.instVer.empty()) req += L"  \u00B7  you have v" + m.instVer;
        if (purple) req = L"\u2716 needs " + m.missingDeps + L": press " + (VerCmp(m.version, m.instVer) > 0 ? L"Update" : L"Reinstall") + L" to get it";
        else if (!m.deps.empty()) {
            std::wstring d;
            for (const auto& x : m.deps) d += (d.empty() ? L"" : L", ") + DepName(x);
            req += L"  \u00B7  + " + d;
        }
        Text(g, req, g_uiFamily.get(), 12.f, RectF(c.X + 12, c.GetBottom() - 38, c.Width - 136, 30),
             purple ? kPurpleText : m.compatible ? Color(255, 56, 120, 36) : Color(255, 170, 44, 30), Color(0, 0, 0, 0), 0, StringAlignmentNear, FontStyleBold);
    }
    float py = CardArea().GetBottom() + 8;
    Text(g, L"Page " + std::to_wstring(g_webPage + 1) + L" of " + std::to_wstring(WebPages()) + L"  \u00B7  " +
                std::to_wstring(list.size()) + (list.size() == 1 ? L" mod" : L" mods"),
         g_family, 18.f, RectF(190, py, 580, 30), Color(255, 92, 44, 34));
    Text(g, std::wstring(L"Your PumpkinLoader ") + PL_VERSION_W + L"  \u00B7  Pumpkin Days " + kGameVersion +
            L"  \u00B7  green = works, red = not compatible, purple = needs a mod",
         g_uiFamily.get(), 12.5f, RectF(60, 491 + DY(), 840, 20), Color(255, 255, 246, 226), Color(170, 70, 35, 20), 2.5f);
    Text(g, std::wstring(L"Mods are found on GitHub by the topic \"") + kModTopic + L"\". Only install mods you trust.",
         g_uiFamily.get(), 12.5f, RectF(60, 510 + DY(), 840, 20), Color(255, 255, 246, 226), Color(170, 70, 35, 20), 2.5f,
         StringAlignmentCenter, FontStyleBold);
}

static void DrawModsPage(Graphics& g) {
    Text(g, L"MANAGE MODS", g_family, 44.f, RectF(0, 14, kW, 58), Color(255, 255, 246, 226), Color(255, 92, 44, 34), 6.f);
    if (g_showWeb) { DrawWebPage(g); return; }
    Panel(g, ListRect(), 12.f);
    auto& mods = ShownMods();
    GraphicsPath clip;
    RectF inner = ListRect();
    inner.Inflate(-3, -3);
    RoundRect(clip, inner, 10);
    g.SetClip(&clip);
    if (mods.empty())
        Text(g, L"No mods installed yet. Press GET MODS or ADD MOD... to add one.",
             g_family, 20.f, ListRect(), Color(255, 140, 96, 76));
    for (size_t i = 0; i < mods.size(); ++i) {
        RectF row = RowRect(i);
        if (row.GetBottom() < ListRect().Y || row.Y > ListRect().GetBottom()) continue;
        const ModInfo& m = mods[i];
        GraphicsPath rp;
        RoundRect(rp, row, 8);
        const bool purple = !m.missingDeps.empty();  // a mod it needs is missing: the loader skips it
        SolidBrush rb(purple ? kPurpleTop : i % 2 ? Color(255, 246, 216, 186) : Color(255, 250, 234, 212));
        g.FillPath(&rb, &rp);
        if (purple) {
            Pen pe(kPurpleEdge, 2.f);
            g.DrawPath(&pe, &rp);
        }
        // name + small line (version, author, description)
        std::wstring name = m.name + (m.enabled ? L"" : L"  (off in mod.json)");
        float textRight = row.GetRight() - (!m.cfgFiles.empty() ? 260 : 140);
        float right = textRight;
        if (m.noManifest) Badge(g, right, row.Y + 6, L"NO MOD.JSON", Color(255, 150, 150, 150));
        if (purple) Badge(g, right, row.Y + 6, (L"NEEDS " + DepName(m.missingDeps.substr(0, m.missingDeps.find(L' ')))).c_str(), kPurpleEdge);
        if (m.content) Badge(g, right, row.Y + 6, L"CONTENT", Color(255, 92, 150, 60));
        if (m.lua) Badge(g, right, row.Y + 6, L"LUA", Color(255, 60, 110, 170));
        if (m.dll) Badge(g, right, row.Y + 6, L"DLL", Color(255, 170, 70, 50));
        Text(g, name, g_family, 20.f, RectF(row.X + 14, row.Y + 3, right - row.X - 20, 28), Color(255, 92, 44, 34),
             Color(0, 0, 0, 0), 0, StringAlignmentNear);
        std::wstring line;
        if (!m.version.empty()) line += L"v" + m.version;
        if (!m.author.empty()) line += (line.empty() ? L"by " : L"  \u00B7  by ") + m.author;
        if (!m.desc.empty()) line += (line.empty() ? L"" : L"  \u00B7  ") + m.desc;
        if (m.folder != m.name) line += L"  \u00B7  folder: " + m.folder;
        Text(g, line, g_uiFamily.get(), 12.f, RectF(row.X + 14, row.Y + 29, textRight - row.X - 20, 20),
             Color(255, 128, 88, 66), Color(0, 0, 0, 0), 0, StringAlignmentNear);
    }
    g.ResetClip();
    // scrollbar
    if (MaxScroll() > 0) {
        float trackH = ListRect().Height - 24, thumbH = (std::max)(30.f, trackH * ListRect().Height / (ListRect().Height + MaxScroll()));
        float y = ListRect().Y + 12 + (trackH - thumbH) * (g_scroll / MaxScroll());
        GraphicsPath sp;
        RoundRect(sp, RectF(ListRect().GetRight() - 9, y, 5, thumbH), 2.5f);
        SolidBrush sb(Color(160, 116, 178, 62));
        g.FillPath(&sb, &sp);
    }
    Text(g, L"Content mods only change what is already in the game (textures, sounds, settings).",
         g_uiFamily.get(), 12.5f, RectF(60, 491 + DY(), 840, 20), Color(255, 255, 246, 226), Color(170, 70, 35, 20), 2.5f);
    Text(g, L"Only Lua script mods and DLL mods can add new features.",
         g_uiFamily.get(), 12.5f, RectF(60, 510 + DY(), 840, 20), Color(255, 255, 246, 226), Color(170, 70, 35, 20), 2.5f,
         StringAlignmentCenter, FontStyleBold);
}

static Color LineColor(const std::wstring& m) {
    auto has = [&](const wchar_t* w) { return m.find(w) != std::wstring::npos; };
    if (has(L"ERROR") || has(L"failed") || has(L"not supported")) return Color(255, 196, 40, 30);
    if (has(L"WARNING") || has(L"could not") || has(L"cannot") || has(L"skipped")) return Color(255, 186, 110, 0);
    if (m.rfind(L"[trace]", 0) == 0 || m.rfind(L"---", 0) == 0) return Color(255, 150, 130, 115);
    if (!m.empty() && m[0] == L'[') return Color(255, 40, 96, 176);   // "[ModName] ..." lines from mods
    if (!m.empty() && m[0] == L'>') return Color(255, 40, 20, 10);    // typed command
    if (has(L"loaded") || has(L"hooked") || has(L"replaced") || has(L"found ")) return Color(255, 56, 136, 40);
    return Color(255, 92, 44, 34);
}

// ---- mod settings page: one .ini / .json file as a form (settings_form.cpp); read only while the game runs
static RectF EditorRect() { return RectF(60, 128, 840, 360 + DY()); }
static std::wstring CfgPath() {
    if (g_cfgFile < 0 || g_cfgFile >= (int)g_cfgMod.cfgFiles.size()) return L"";
    return ModsDir() + L"\\" + g_cfgMod.folder + L"\\" + g_cfgMod.cfgFiles[g_cfgFile];
}
static void CfgSetLocked(bool locked) {
    g_cfgLocked = locked;
    g_form.SetLocked(locked);
    InvalidateRect(g_hwnd, nullptr, FALSE);
}
static void CfgLoad() {
    std::wstring err;
    if (!g_form.Load(CfgPath(), err)) SetStatus(err);
    g_cfgDirty = false;
    InvalidateRect(g_hwnd, nullptr, FALSE);
}
static bool CfgAskDiscard() {
    if (!g_cfgDirty) return true;
    int a = MessageBoxW(g_hwnd, (L"Save the changes to " + g_cfgMod.cfgFiles[g_cfgFile] + L"?").c_str(), L"PumpkinLoader",
                        MB_YESNOCANCEL | MB_ICONQUESTION);
    if (a == IDCANCEL) return false;
    if (a == IDYES) {
        extern bool CfgSave();
        return CfgSave();
    }
    return true;
}
bool CfgSave() {
    if (GameRunning()) {
        CfgSetLocked(true);
        SetStatus(L"Pumpkin Days is running: settings can only be changed while the game is closed.");
        return false;
    }
    const std::wstring& name = g_cfgMod.cfgFiles[g_cfgFile];
    std::wstring err;
    if (!g_form.Save(err)) {
        MessageBoxW(g_hwnd, (name + L" was not saved.\n\n" + err).c_str(), L"PumpkinLoader", MB_OK | MB_ICONWARNING);
        return false;
    }
    g_cfgDirty = false;
    SetStatus(L"Saved " + name + L" (the old one is " + name + L".bak). It is used the next time the game starts.");
    return true;
}
static void OpenSettings(const ModInfo& m) {
    g_cfgMod = m;
    g_cfgFile = 0;
    extern void GoPageEdit();
    GoPageEdit();
}
static void DrawEditPage(Graphics& g) {
    Text(g, g_cfgMod.name + L" SETTINGS", g_family, 40.f, RectF(0, 14, kW, 58), Color(255, 255, 246, 226), Color(255, 92, 44, 34), 6.f);
    RectF r = EditorRect();
    Panel(g, r, 12.f);
    RectF in = r;
    in.Inflate(-8, -8);
    GraphicsPath p;
    RoundRect(p, in, 8);
    SolidBrush f(g_cfgLocked ? Color(255, 236, 226, 212) : Color(255, 255, 250, 238));
    g.FillPath(&f, &p);
    std::wstring info = g_cfgLocked ? L"Pumpkin Days is running: read only. Close the game to change these settings."
                                    : g_cfgDirty ? L"Changed - press Save. Changes are used the next time the game starts."
                                                 : L"Tick boxes, click a key to change it, type values, then press Save.";
    Text(g, info, g_uiFamily.get(), 13.f, RectF(60, 491 + DY(), 840, 20),
         g_cfgLocked ? Color(255, 255, 214, 200) : Color(255, 255, 246, 226), Color(170, 70, 35, 20), 2.5f,
         StringAlignmentCenter, FontStyleBold);
    Text(g, L"Mods\\" + g_cfgMod.folder + L"\\" + (g_cfgMod.cfgFiles.empty() ? L"" : g_cfgMod.cfgFiles[g_cfgFile]),
         g_uiFamily.get(), 12.f, RectF(60, 510 + DY(), 840, 20), Color(255, 255, 246, 226), Color(170, 70, 35, 20), 2.5f);
}

// ABOUT ME: the author's GitHub profile on a cream card, avatar in a green ring
static void DrawAboutPage(Graphics& g) {
    const Color cream(255, 255, 246, 226), ink(255, 92, 44, 34), muted(255, 140, 96, 76), green(255, 116, 178, 62);
    Text(g, L"ABOUT ME", g_family, 44.f, RectF(0, 14, kW, 58), cream, ink, 6.f);
    const float top = 92 + DY() / 2;
    RectF card(110, top, 740, 440);
    Panel(g, card, 16.f, 250);
    AboutInfo a;
    {
        std::lock_guard<std::mutex> l(g_aboutMu);
        a = g_about;
    }
    int st = g_aboutState.load();
    // avatar
    RectF av(150, top + 40, 200, 200);
    {
        RectF sh = av;
        sh.Offset(0, 5);
        sh.Inflate(8, 8);
        SolidBrush sb(Color(70, 30, 15, 5));
        g.FillEllipse(&sb, sh);
        RectF ring = av;
        ring.Inflate(8, 8);
        SolidBrush gb(green);
        g.FillEllipse(&gb, ring);
        GraphicsPath circle;
        circle.AddEllipse(av);
        if (g_avatar) {
            g.SetClip(&circle);
            g.DrawImage(g_avatar.get(), av);
            g.ResetClip();
        } else {
            SolidBrush cb(Color(255, 246, 214, 178));
            g.FillPath(&cb, &circle);
            std::wstring ini = a.login.empty() ? L"?" : std::wstring(1, (wchar_t)towupper(a.login[0]));
            Text(g, st == 1 || st == 0 ? L"..." : ini, g_family, 80.f, av, Color(255, 200, 140, 90));
        }
        Pen inner(Color(255, 72, 120, 40), 2.f);
        g.DrawEllipse(&inner, av);
    }
    const float x = 400, w = card.GetRight() - 36 - x;
    if (st != 2) {
        Text(g, st == 3 ? L"GitHub could not be reached." : L"Loading the profile from GitHub...", g_family, 28.f,
             RectF(x, top + 90, w, 44), ink, Color(0, 0, 0, 0), 0, StringAlignmentNear);
        if (st == 3)
            Text(g, L"Check the internet connection and press Retry.", g_uiFamily.get(), 17.f, RectF(x, top + 136, w, 28), muted,
                 Color(0, 0, 0, 0), 0, StringAlignmentNear);
        return;
    }
    Text(g, a.name.empty() ? a.login : a.name, g_family, 40.f, RectF(x, top + 38, w, 52), ink, Color(0, 0, 0, 0), 0, StringAlignmentNear);
    Text(g, L"@" + a.login, g_uiFamily.get(), 18.f, RectF(x, top + 88, w, 26), muted, Color(0, 0, 0, 0), 0, StringAlignmentNear);
    float y = top + 122;
    g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
    if (!a.bio.empty()) {
        Font f(g_uiFamily.get(), 16.f, FontStyleRegular, UnitPixel);
        StringFormat sf;
        sf.SetTrimming(StringTrimmingEllipsisWord);
        RectF box(x, y, w, 70);
        SolidBrush b(ink);
        g.DrawString(a.bio.c_str(), -1, &f, box, &sf, &b);
        y += 76;
    }
    Font fValue(g_uiFamily.get(), 15.f, FontStyleRegular, UnitPixel);
    Font bold(g_uiFamily.get(), 15.f, FontStyleBold, UnitPixel);
    SolidBrush inkB(ink), mutedB(muted);
    auto line = [&](const wchar_t* label, const std::wstring& v) {
        if (v.empty()) return;
        g.DrawString(label, -1, &bold, PointF(x, y), &mutedB);
        g.DrawString(v.c_str(), -1, &fValue, PointF(x + 80, y), &inkB);
        y += 26;
    };
    line(L"Location", a.location);
    line(L"Website", a.blog);
    line(L"GitHub", a.url);
    g.SetTextRenderingHint(TextRenderingHintAntiAlias);
    // stat pills: measured first, then centred across the card under the avatar (never past its border)
    std::vector<std::wstring> pills;
    if (a.repos >= 0) pills.push_back(std::to_wstring(a.repos) + (a.repos == 1 ? L" repository" : L" repositories"));
    if (a.followers > 0) pills.push_back(std::to_wstring(a.followers) + (a.followers == 1 ? L" follower" : L" followers"));
    if (!a.since.empty()) pills.push_back(L"On GitHub since " + a.since);
    const float maxRow = card.Width - 80, gap = 12;
    float fs = 17.f, total = 0;
    std::vector<float> widths;
    for (int tries = 0; tries < 6; ++tries, fs -= 1.5f) {
        Font pf(g_family, fs, FontStyleRegular, UnitPixel);
        widths.clear();
        total = 0;
        for (auto& t : pills) {
            RectF m;
            g.MeasureString(t.c_str(), -1, &pf, PointF(0, 0), &m);
            widths.push_back(m.Width + 28);
            total += m.Width + 28;
        }
        total += gap * (pills.empty() ? 0 : pills.size() - 1);
        if (total <= maxRow) break;
    }
    float px = card.X + (card.Width - total) / 2, py = (std::max)(y + 12, top + 266);
    for (size_t i = 0; i < pills.size(); ++i) {
        RectF r(px, py, widths[i], 32);
        GraphicsPath pp;
        RoundRect(pp, r, 16);
        SolidBrush pb(Color(255, 92, 150, 60));
        g.FillPath(&pb, &pp);
        Text(g, pills[i], g_family, fs, r, Color(255, 255, 255, 255));
        px += widths[i] + gap;
    }
    // what they made
    Text(g, L"Made PumpkinLoader and the Pumpkin* mods for Pumpkin Days.", g_uiFamily.get(), 17.f,
         RectF(card.X + 40, card.GetBottom() - 96, card.Width - 80, 28), ink);
    Text(g, L"Want to make your own mod? Press Dev Docs.", g_uiFamily.get(), 16.f,
         RectF(card.X + 40, card.GetBottom() - 64, card.Width - 80, 26), muted);
}
static void DrawConsolePage(Graphics& g) {
    Text(g, L"CONSOLE", g_family, 44.f, RectF(0, 14, kW, 58), Color(255, 255, 246, 226), Color(255, 92, 44, 34), 6.f);
    {  // connection pill
        bool up = g_pipeUp;
        RectF pr(60, 30, up ? 210.f : 250.f, 28);
        GraphicsPath pp;
        RoundRect(pp, pr, 14);
        SolidBrush pb(up ? Color(255, 92, 150, 60) : Color(255, 150, 120, 100));
        g.FillPath(&pb, &pp);
        Text(g, up ? L"Connected to the game" : L"Waiting for the game...", g_family, 16.f, pr, Color(255, 255, 255, 255));
    }
    Panel(g, LogRect(), 12.f, 250);
    GraphicsPath clip;
    RectF inner = LogRect();
    inner.Inflate(-3, -3);
    RoundRect(clip, inner, 10);
    g.SetClip(&clip);
    Font mono(L"Consolas", 12.5f, FontStyleRegular, UnitPixel);
    StringFormat sf;
    sf.SetFormatFlags(StringFormatFlagsNoWrap);
    sf.SetTrimming(StringTrimmingEllipsisCharacter);
    g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
    {
        std::lock_guard<std::mutex> lk(g_logMu);
        if (g_lines.empty()) {
            g.SetTextRenderingHint(TextRenderingHintAntiAlias);
            Text(g, g_pipeUp ? L"Connected. Type help below to see the commands."
                             : L"Start Pumpkin Days with LAUNCH GAME and its log appears here.",
                 g_family, 20.f, LogRect(), Color(255, 140, 96, 76));
        }
        // word wrap: Consolas is monospaced, so wrap by character count (at a space when possible)
        static float charW = 0;
        if (charW <= 0) {
            RectF box;
            g.MeasureString(L"MMMMMMMMMMMMMMMMMMMM", 20, &mono, PointF(0, 0), StringFormat::GenericTypographic(), &box);
            charW = box.Width / 20;
        }
        const RectF lr = LogRect();
        const size_t cols = (size_t)(std::max)(20.f, (lr.Width - 100) / charW);
        struct Row { size_t line, start, len; };
        std::vector<Row> rows;
        for (size_t i = 0; i < g_lines.size(); ++i) {
            const std::wstring& m = g_lines[i].msg;
            size_t pos = 0;
            do {
                size_t len = m.size() - pos;
                size_t next = m.size();
                if (len > cols) {
                    size_t sp = m.rfind(L' ', pos + cols);
                    if (sp != std::wstring::npos && sp > pos) { len = sp - pos; next = sp + 1; }
                    else { len = cols; next = pos + cols; }
                }
                rows.push_back({i, pos, len});
                pos = next;
            } while (pos < m.size());
        }
        g_rowCount = rows.size();
        float maxScroll = (std::max)(0.f, rows.size() * kLineH + 16 - lr.Height);
        if (g_follow) g_conScroll = maxScroll;
        g_conScroll = (std::min)(g_conScroll, maxScroll);
        size_t first = (size_t)(g_conScroll / kLineH);
        SolidBrush timeBrush(Color(255, 160, 136, 116));
        for (size_t r = first; r < rows.size(); ++r) {
            float y = lr.Y + 8 + r * kLineH - g_conScroll;
            if (y > lr.GetBottom()) break;
            const LogLine& l = g_lines[rows[r].line];
            if (rows[r].start == 0 && !l.time.empty())
                g.DrawString(l.time.c_str(), -1, &mono, PointF(lr.X + 12, y), StringFormat::GenericTypographic(), &timeBrush);
            SolidBrush mb(LineColor(l.msg));
            g.DrawString(l.msg.c_str() + rows[r].start, (INT)rows[r].len, &mono, PointF(lr.X + 80, y),
                         StringFormat::GenericTypographic(), &mb);
        }
    }
    g.SetTextRenderingHint(TextRenderingHintAntiAlias);
    g.ResetClip();
    if (ConMaxScroll() > 0) {  // scrollbar
        float trackH = LogRect().Height - 24, thumbH = (std::max)(30.f, trackH * LogRect().Height / (LogRect().Height + ConMaxScroll()));
        float y = LogRect().Y + 12 + (trackH - thumbH) * (g_conScroll / ConMaxScroll());
        GraphicsPath sp;
        RoundRect(sp, RectF(LogRect().GetRight() - 9, y, 5, thumbH), 2.5f);
        SolidBrush sb(Color(160, 116, 178, 62));
        g.FillPath(&sb, &sp);
    }
    RectF box = InputRect();  // frame around the command box (the box itself is a Windows edit control)
    Panel(g, box, 7.f, 255);
    Text(g, L"Up/Down = earlier commands  \u00B7  Esc = back  \u00B7  the log of the running game shows here",
         g_uiFamily.get(), 12.f, RectF(60, 500 + DY(), 840, 22), Color(255, 255, 246, 226), Color(170, 70, 35, 20), 2.5f);
}

static void Paint(HDC hdc) {
    RECT rc;
    GetClientRect(g_hwnd, &rc);
    Bitmap buf(rc.right, rc.bottom, PixelFormat32bppPARGB);
    Graphics g(&buf);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetInterpolationMode(InterpolationModeHighQualityBicubic);
    g.SetPixelOffsetMode(PixelOffsetModeHalf);
    g.SetTextRenderingHint(TextRenderingHintAntiAlias);
    g.ScaleTransform(g_scale, g_scale);
    const float LW = kW + 2 * g_ox;  // whole window width in layout units

    // background: the menu's wood (cover the window, keep aspect)
    if (g_wood) {
        float iw = (float)g_wood->GetWidth(), ih = (float)g_wood->GetHeight();
        float k = (std::max)(LW / iw, g_lh / ih);
        g.DrawImage(g_wood.get(), RectF((LW - iw * k) / 2, (g_lh - ih * k) / 2, iw * k, ih * k));
    } else {
        DrawWoodFallback(g, LW);
    }
    {  // soft dark edges
        GraphicsPath vp;
        vp.AddRectangle(RectF(-40, -40, LW + 80, g_lh + 80));
        PathGradientBrush vb(&vp);
        Color clear(0, 0, 0, 0), edge(90, 30, 15, 5);
        int n = 1;
        vb.SetCenterColor(clear);
        vb.SetSurroundColors(&edge, &n);
        vb.SetFocusScales(0.82f, 0.75f);
        g.FillRectangle(&vb, 0.f, 0.f, LW, g_lh);
    }
    g.TranslateTransform(g_ox, 0);  // content is 960 wide, centred

    LayoutButtons();
    if (g_page == Page::Main) {
        // logo in a cream frame with a green border, like the pause menu panel
        if (g_logo) {
            float lw = 430.f, lh = lw * g_logo->GetHeight() / g_logo->GetWidth();
            RectF lr((kW - lw) / 2, 24 + DY() / 2, lw, lh), fr = lr;
            fr.Inflate(9, 9);
            GraphicsPath shadow, frame, clip;
            RectF sr = fr;
            sr.Offset(0, 5);
            RoundRect(shadow, sr, 14);
            SolidBrush sb(Color(80, 30, 15, 5));
            g.FillPath(&sb, &shadow);
            RoundRect(frame, fr, 14);
            SolidBrush cream(Color(255, 252, 226, 200));
            g.FillPath(&cream, &frame);
            RoundRect(clip, lr, 8);
            g.SetClip(&clip);
            g.DrawImage(g_logo.get(), lr);
            g.ResetClip();
            Pen green(Color(255, 116, 178, 62), 4.f);
            g.DrawPath(&green, &frame);
            Pen dark(Color(255, 72, 120, 40), 1.5f);
            g.DrawPath(&dark, &clip);
        } else {
            Text(g, L"Pumpkin Days", g_family, 92.f, RectF(0, 40 + DY() / 2, kW, 150), Color(255, 248, 140, 48),
                 Color(255, 40, 24, 16), 9.f);
        }
        Text(g, L"MOD LOADER  v" PL_VERSION_W, g_family, 26.f, RectF(0, 254 + DY() / 2, kW, 34), Color(255, 255, 246, 226),
             Color(255, 92, 44, 34), 5.f);
        // the game folder, under CHANGE FOLDER / EXIT (the button that changes it)
        std::wstring where = IsGameDir(g_game) ? L"Game folder:  " + g_game : L"Game folder: not found";
        Text(g, where, g_uiFamily.get(), 13.f, RectF(160, 506 + DY() / 2, kW - 320, 22), Color(255, 255, 240, 215),
             Color(200, 60, 28, 12), 2.5f);
    } else if (g_page == Page::Mods) {
        DrawModsPage(g);
    } else if (g_page == Page::Edit) {
        DrawEditPage(g);
    } else if (g_page == Page::About) {
        DrawAboutPage(g);
    } else {
        DrawConsolePage(g);
    }
    for (auto& b : g_buttons) DrawButton(g, b);

    // status panel: only when there is something to say
    std::wstring st = GetStatus();
    if (!st.empty()) {
    Panel(g, RectF(60, 546 + DY(), 840, 44));
    if (g_busy) {
        static const wchar_t* dots[] = {L"", L".", L"..", L"..."};
        if (st.size() > 3 && st.compare(st.size() - 3, 3, L"...") == 0) st = st.substr(0, st.size() - 3) + dots[(GetTickCount64() / 350) % 4];
    }
    Text(g, st, g_family, 18.f, RectF(76, 546 + DY(), 808, 44), Color(255, 92, 44, 34), Color(0, 0, 0, 0), 0, StringAlignmentNear);
    }

    Graphics out(hdc);
    out.DrawImage(&buf, 0, 0);
}

// ---------------------------------------------------------------- resources -> images / font
static std::unique_ptr<Bitmap> ImageFromMemory(const uint8_t* d, DWORD n) {
    IStream* s = SHCreateMemStream(d, n);
    if (!s) return nullptr;
    std::unique_ptr<Bitmap> src(Bitmap::FromStream(s));
    std::unique_ptr<Bitmap> copy;
    if (src && src->GetLastStatus() == Ok) {
        copy = std::make_unique<Bitmap>((INT)src->GetWidth(), (INT)src->GetHeight(), PixelFormat32bppPARGB);
        Graphics g(copy.get());
        g.DrawImage(src.get(), 0, 0, (INT)src->GetWidth(), (INT)src->GetHeight());
    }
    src.reset();
    s->Release();
    return copy;
}
static std::unique_ptr<Bitmap> LoadImageRes(int id) {
    const uint8_t* d; DWORD n;
    if (!Resource(id, d, n)) return nullptr;
    return ImageFromMemory(d, n);
}
static void LoadFonts() {
    g_fonts = std::make_unique<PrivateFontCollection>();
    const uint8_t* d; DWORD n;
    static FontFamily* fam = new FontFamily();  // kept for the whole run (no destructor after GdiplusShutdown)
    if (Resource(IDR_FONT, d, n) && g_fonts->AddMemoryFont(d, (INT)n) == Ok) {
        INT found = 0;
        g_fonts->GetFamilies(1, fam, &found);
        if (found == 1) g_family = fam;
    }
    g_uiFamily = std::make_unique<FontFamily>(L"Segoe UI");
    if (!g_family) g_family = g_uiFamily.get();
}

// ---------------------------------------------------------------- window
// Fits the 960 x 640 layout into the window: zoom by the smaller ratio, use extra height for the
// lists / console, centre extra width.
static void Relayout() {
    RECT rc;
    GetClientRect(g_hwnd, &rc);
    if (rc.right <= 0 || rc.bottom <= 0) return;
    float s = (std::min)(rc.right / kW, rc.bottom / kH);
    bool fontChange = std::fabs(s - g_scale) > 0.01f || !g_editFont;
    g_scale = s;
    g_lh = rc.bottom / s;
    g_ox = (rc.right / s - kW) / 2;
    if (g_edit) {
        RectF r = InputRect();
        MoveWindow(g_edit, (int)std::lround((r.X + 10 + g_ox) * s), (int)std::lround((r.Y + 7) * s),
                   (int)std::lround((r.Width - 20) * s), (int)std::lround((r.Height - 12) * s), TRUE);
        if (fontChange) {
            HFONT old = g_editFont;
            g_editFont = CreateFontW(-(int)std::lround(15 * s), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                                     CLEARTYPE_QUALITY, 0, L"Consolas");
            SendMessageW(g_edit, WM_SETFONT, (WPARAM)g_editFont, TRUE);
            if (old) DeleteObject(old);
        }
    }
    if (g_form.Hwnd()) {
        RectF r = EditorRect();
        RECT pr{(LONG)std::lround((r.X + 8 + g_ox) * s), (LONG)std::lround((r.Y + 8) * s),
                (LONG)std::lround((r.GetRight() - 8 + g_ox) * s), (LONG)std::lround((r.GetBottom() - 8) * s)};
        g_form.SetBounds(pr, s);
    }
    if (g_search) {
        RectF r = SearchRect();
        MoveWindow(g_search, (int)std::lround((r.X + 30 + g_ox) * s), (int)std::lround((r.Y + 8) * s),
                   (int)std::lround((r.Width - 40) * s), (int)std::lround((r.Height - 15) * s), TRUE);
        if (fontChange) {
            HFONT old = g_searchFont;
            g_searchFont = CreateFontW(-(int)std::lround(16 * s), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                                       CLEARTYPE_QUALITY, 0, L"Segoe UI");
            SendMessageW(g_search, WM_SETFONT, (WPARAM)g_searchFont, TRUE);
            if (old) DeleteObject(old);
        }
    }
    InvalidateRect(g_hwnd, nullptr, FALSE);
}

static int HitTest(LPARAM lp) {
    float x = (short)LOWORD(lp) / g_scale - g_ox, y = (short)HIWORD(lp) / g_scale;
    for (auto& b : g_buttons)
        if (b.r.Contains(x, y)) return b.id;
    return NONE;
}
static void GoPage(Page p) {
    g_page = p;
    g_scroll = 0;
    g_hover = g_down = NONE;
    ShowWindow(g_edit, p == Page::Console ? SW_SHOW : SW_HIDE);
    g_form.Show(p == Page::Edit);
    UpdateSearchBox();
    if (p == Page::About) {
        FetchAbout();
        SetStatus(g_aboutState == 3 ? L"GitHub could not be reached." : L"About the maker of PumpkinLoader.");
    }
    if (p == Page::Edit) {
        CfgLoad();
        CfgSetLocked(GameRunning());
        SetFocus(g_form.Hwnd());
        SetStatus(g_cfgLocked ? L"Pumpkin Days is running, so the settings are read only." : L"Settings of " + g_cfgMod.name + L".");
        return;
    }
    if (p == Page::Console) {
        g_follow = true;
        SetFocus(g_edit);
        SetStatus(g_pipeUp ? L"Type a command below and press Enter. help lists them."
                           : L"Pumpkin Days is not running. LAUNCH GAME starts it.");
    } else if (p == Page::Mods) {
        Rescan();
        SetStatus(L"Mods in PumpkinLoader\\Mods are loaded. Removed mods go to the Recycle Bin.");
    } else {
        SetFocus(g_hwnd);
        DescribeState();
    }
}
void GoPageEdit() { GoPage(Page::Edit); }
static void Click(int id) {
    if (!Enabled(id)) return;
    if (id >= B_FILE) {
        int k = id - B_FILE;
        if (k != g_cfgFile && k < (int)g_cfgMod.cfgFiles.size() && CfgAskDiscard()) {
            g_cfgFile = k;
            CfgLoad();
        }
        InvalidateRect(g_hwnd, nullptr, FALSE);
        return;
    }
    if (id >= B_SET) {
        size_t i = (size_t)(id - B_SET);
        if (i < g_on.size()) OpenSettings(g_on[i]);
        InvalidateRect(g_hwnd, nullptr, FALSE);
        return;
    }
    if (id >= B_ROW) {
        size_t i = (size_t)(id - B_ROW);
        auto& mods = ShownMods();
        if (i < mods.size()) {
            ModInfo m = mods[i];
            if (g_showWeb) {
                if (!m.compatible &&
                    MessageBoxW(g_hwnd, (m.name + L" is not compatible: " + m.reason + L".\n\nInstall it anyway?").c_str(),
                                L"PumpkinLoader", MB_YESNO | MB_ICONWARNING) != IDYES)
                    return;
                g_webPick = m;
                RunTask(DoInstallWeb);
                return;
            }
            RemoveMod(m);  // no "really delete?": it goes to the Recycle Bin, where it can be restored
            Rescan();
            g_scroll = (std::min)(g_scroll, MaxScroll());
        }
        InvalidateRect(g_hwnd, nullptr, FALSE);
        return;
    }
    switch (id) {
    case B_INSTALL: {
        g_mayCloseSteam = false;
        g_useBuiltIn = GetKeyState(VK_SHIFT) < 0;  // Shift + INSTALL = the files inside this exe, no download
        if (ProcRunning(L"steam.exe") && !LaunchOptionSet()) {
            int a = MessageBoxW(g_hwnd,
                L"PumpkinLoader sets Pumpkin Days' Steam launch option, so Play in Steam starts the game with mods.\n\n"
                L"Steam only saves that while it is closed.\n\n"
                L"Yes = close Steam for a moment and start it again (recommended)\n"
                L"No = copy the launch option, so I can paste it in Steam myself",
                L"PumpkinLoader", MB_YESNOCANCEL | MB_ICONQUESTION);
            if (a == IDCANCEL) break;
            g_mayCloseSteam = a == IDYES;
        }
        RunTask(DoInstall);
        break;
    }
    case B_UNINSTALL:
        if (MessageBoxW(g_hwnd, L"Remove PumpkinLoader from Pumpkin Days?\n\nYour mods and settings in the PumpkinLoader folder are kept."
                        L"\nThe Steam launch option is removed too (Steam closes for a moment if it is open).",
                        L"PumpkinLoader", MB_YESNO | MB_ICONQUESTION) == IDYES) {
            g_mayCloseSteam = true;
            RunTask(DoUninstall);
        }
        break;
    case B_MANAGE: GoPage(Page::Mods); break;
    case B_CONSOLE: GoPage(Page::Console); break;
    case B_LAUNCH: RunTask(DoLaunch); break;
    case B_SEND: SubmitInput(); break;
    case B_CLEAR: {
        std::lock_guard<std::mutex> lk(g_logMu);
        g_lines.clear();
        break;
    }
    case B_BACK:
        if (g_page == Page::Edit) {
            if (CfgAskDiscard()) GoPage(Page::Mods);
        } else GoPage(Page::Main);
        break;
    case B_CFG_SAVE: CfgSave(); break;
    case B_CFG_REVERT: CfgLoad(); SetStatus(L"Changes undone."); break;
    case B_CFG_FOLDER: Open(ModsDir() + L"\\" + g_cfgMod.folder); break;
    case B_CFG_TEXT:  // the raw file, for lists of groups the form can't show; Undo All reads it again
        ShellExecuteW(g_hwnd, L"open", L"notepad.exe", (L"\"" + CfgPath() + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
        SetStatus(L"Opened " + g_cfgMod.cfgFiles[g_cfgFile] + L" in Notepad. Press Undo All here to see your changes.");
        break;
    case B_TAB_ON: g_showWeb = false; g_scroll = 0; UpdateSearchBox(); break;
    case B_TAB_WEB:
        g_showWeb = true;
        g_scroll = 0;
        UpdateSearchBox();
        if (!g_webFetched) RunTask(DoFetchWeb);
        break;
    case B_F_WORKS: g_fWorks = !g_fWorks; g_webPage = 0; break;
    case B_F_NEW: g_fNew = !g_fNew; g_webPage = 0; break;
    case B_F_TYPE: g_fType = (g_fType + 1) % 4; g_webPage = 0; break;
    case B_PG_PREV: --g_webPage; break;
    case B_PG_NEXT: ++g_webPage; break;
    case B_WEB_REFRESH: RunTask(DoFetchWeb); break;
    case B_ADDMOD:
        if (PickPath(false, L"Pick a mod: its .zip file, or the mod.json inside its folder", g_addPath)) {
            g_showWeb = false;
            UpdateSearchBox();
            RunTask(DoAddMod);
        }
        break;
    case B_OPEN_MODS:
        SHCreateDirectoryExW(nullptr, ModsDir().c_str(), nullptr);
        Open(ModsDir());
        break;
    case B_FOLDER: PickGameFolder(); break;
    case B_GITHUB:
        if (kGitHubRepo[0]) Open(std::wstring(L"https://github.com/") + kGitHubRepo + L"/releases");
        else SetStatus(L"There is no GitHub page yet. It will be added when PumpkinLoader is released.");
        break;
    case B_LOG: Open(LoaderDir() + L"\\PumpkinLoader.log"); break;
    case B_ABOUT: GoPage(Page::About); break;
    case B_ABOUT_RETRY: FetchAbout(); break;
    case B_ABOUT_PROFILE: Open(std::wstring(L"https://github.com/") + kAuthorGitHub); break;
    case B_DEVDOCS:
        if (kDevDocsUrl[0]) Open(kDevDocsUrl);
        else SetStatus(L"The PumpkinLoaderDev website is not online yet. It opens here once it is.");
        break;
    case B_GAMEDIR: Open(Bin()); break;
    case B_MIN: ShowWindow(g_hwnd, SW_MINIMIZE); break;
    case B_MAX: ShowWindow(g_hwnd, IsZoomed(g_hwnd) ? SW_RESTORE : SW_MAXIMIZE); break;
    case B_EXIT:
    case B_CLOSE: PostMessageW(g_hwnd, WM_CLOSE, 0, 0); break;
    default: break;
    }
    InvalidateRect(g_hwnd, nullptr, FALSE);
}

static LRESULT CALLBACK EditProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    if (m == WM_KEYDOWN) {
        if (wp == VK_RETURN) { SubmitInput(); return 0; }
        if (wp == VK_ESCAPE) { GoPage(Page::Main); InvalidateRect(g_hwnd, nullptr, FALSE); return 0; }
        if ((wp == VK_UP || wp == VK_DOWN) && !g_history.empty()) {
            if (wp == VK_UP && g_histPos > 0) --g_histPos;
            if (wp == VK_DOWN && g_histPos < g_history.size()) ++g_histPos;
            SetWindowTextW(h, g_histPos < g_history.size() ? g_history[g_histPos].c_str() : L"");
            SendMessageW(h, EM_SETSEL, 0x7FFF, 0x7FFF);
            return 0;
        }
    }
    if (m == WM_CHAR && (wp == L'\r' || wp == 27)) return 0;  // no beep
    return CallWindowProcW(g_editProc, h, m, wp, lp);
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_NCCALCSIZE:
        if (wp) {  // no Windows frame: the whole window is ours (the thick frame stays for resizing)
            if (IsZoomed(h)) {
                auto* p = reinterpret_cast<NCCALCSIZE_PARAMS*>(lp);
                int f = GetSystemMetrics(SM_CXSIZEFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
                InflateRect(&p->rgrc[0], -f, -f);
            }
            return 0;
        }
        break;
    case WM_GETMINMAXINFO: {
        auto* mm = reinterpret_cast<MINMAXINFO*>(lp);
        float dpi = GetDpiForWindow(h) / 96.f;
        mm->ptMinTrackSize = {(LONG)(720 * dpi), (LONG)(480 * dpi)};
        return 0;
    }
    case WM_SIZE: Relayout(); return 0;
    case WM_NCHITTEST: {
        POINT pt{(short)LOWORD(lp), (short)HIWORD(lp)};
        RECT wr;
        GetWindowRect(h, &wr);
        if (!IsZoomed(h)) {  // resize from the edges
            int e = (int)(6 * GetDpiForWindow(h) / 96.f);
            bool L = pt.x < wr.left + e, R = pt.x >= wr.right - e, T = pt.y < wr.top + e, B = pt.y >= wr.bottom - e;
            if (T && L) return HTTOPLEFT;
            if (T && R) return HTTOPRIGHT;
            if (B && L) return HTBOTTOMLEFT;
            if (B && R) return HTBOTTOMRIGHT;
            if (L) return HTLEFT;
            if (R) return HTRIGHT;
            if (T) return HTTOP;
            if (B) return HTBOTTOM;
        }
        ScreenToClient(h, &pt);
        float x = pt.x / g_scale - g_ox, y = pt.y / g_scale;
        if (g_page == Page::Mods && ListRect().Contains(x, y)) return HTCLIENT;  // keep the wheel on the list
        if (g_page == Page::Console && LogRect().Contains(x, y)) return HTCLIENT;
        return HitTest(MAKELPARAM(pt.x, pt.y)) == NONE ? HTCAPTION : HTCLIENT;  // drag the window anywhere else
    }
    case WM_MOUSEMOVE: {
        int id = HitTest(lp);
        if (id != g_hover) {
            g_hover = id;
            TRACKMOUSEEVENT t{sizeof(t), TME_LEAVE, h, 0};
            TrackMouseEvent(&t);
            InvalidateRect(h, nullptr, FALSE);
        }
        SetCursor(LoadCursorW(nullptr, id != NONE && Enabled(id) ? IDC_HAND : IDC_ARROW));
        return 0;
    }
    case WM_MOUSEWHEEL:
        if (g_page == Page::Console) {
            g_conScroll -= GET_WHEEL_DELTA_WPARAM(wp) / 120.f * kLineH * 3;
            g_conScroll = (std::max)(0.f, (std::min)(g_conScroll, ConMaxScroll()));
            g_follow = g_conScroll >= ConMaxScroll() - 1;
            InvalidateRect(h, nullptr, FALSE);
        }
        if (g_page == Page::Edit) g_form.Scroll(GET_WHEEL_DELTA_WPARAM(wp));
        if (g_page == Page::Mods && g_showWeb) {
            g_webPage += GET_WHEEL_DELTA_WPARAM(wp) > 0 ? -1 : 1;
            g_webPage = (std::max)(0, (std::min)(g_webPage, WebPages() - 1));
            InvalidateRect(h, nullptr, FALSE);
        } else if (g_page == Page::Mods) {
            g_scroll -= GET_WHEEL_DELTA_WPARAM(wp) / 120.f * kRowH;
            g_scroll = (std::max)(0.f, (std::min)(g_scroll, MaxScroll()));
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) return TRUE;  // set in WM_MOUSEMOVE
        break;
    case WM_MOUSELEAVE: g_hover = NONE; g_down = NONE; InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_LBUTTONDOWN: g_down = HitTest(lp); SetCapture(h); InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_LBUTTONUP: {
        ReleaseCapture();
        int id = HitTest(lp), was = g_down;
        g_down = NONE;
        InvalidateRect(h, nullptr, FALSE);
        if (id != NONE && id == was) Click(id);
        return 0;
    }
    case WM_COMMAND:
        if ((HWND)lp == g_search && HIWORD(wp) == EN_CHANGE) {
            wchar_t buf[256] = L"";
            GetWindowTextW(g_search, buf, 256);
            g_query = buf;
            g_webPage = 0;
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        break;
    case WM_CTLCOLOREDIT:
        SetBkColor((HDC)wp, RGB(255, 250, 238));
        SetTextColor((HDC)wp, RGB(92, 44, 34));
        return (LRESULT)g_editBrush;
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) {
            if (g_page == Page::Edit) { if (CfgAskDiscard()) GoPage(Page::Mods); InvalidateRect(h, nullptr, FALSE); }
            else if (g_page != Page::Main) { GoPage(Page::Main); InvalidateRect(h, nullptr, FALSE); }
            else PostMessageW(h, WM_CLOSE, 0, 0);
        }
        return 0;
    case WM_TIMER:
        if (wp == 2) { DestroyWindow(h); return 0; }  // game closed (shell mode)
        if (g_page == Page::Edit && ++g_cfgTick % 8 == 0) {  // game started / closed -> lock / unlock the editor
            bool run = GameRunning();
            if (run != g_cfgLocked) {
                CfgSetLocked(run);
                SetStatus(run ? L"Pumpkin Days started: the settings are read only now." : L"Pumpkin Days is closed: you can change the settings.");
            }
        }
        if (g_busy) InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_APP_GAMEEXIT: {
        // Steam counts the game as running while this process (the one it started) runs, so this one
        // must end. A fresh PumpkinLoader takes this window's place on the main page (WM_PL_HANDOVER).
        SetStatus(L"Pumpkin Days closed.");
        std::wstring cmd = QuoteArg(SelfPath()) + L" /aftergame";
        if (IsGameDir(g_game)) cmd += L" /game " + QuoteArg(g_game);
        // Started by Explorer, so it is not part of the process tree Steam watches (Steam keeps
        // showing "running" while any process of that tree lives, breakaway or not).
        std::wstring args = L"/aftergame";
        if (IsGameDir(g_game)) args += L" /game " + QuoteArg(g_game);
        if (StartViaExplorer(SelfPath(), args)) {
            SetTimer(h, 2, 10000, nullptr);  // fallback: close anyway
            return 0;
        }
        STARTUPINFOW si{sizeof(si)};
        PROCESS_INFORMATION pi{};
        bool started = CreateProcessW(SelfPath().c_str(), cmd.data(), nullptr, nullptr, FALSE,
                                      CREATE_BREAKAWAY_FROM_JOB, nullptr, nullptr, &si, &pi) ||
                       CreateProcessW(SelfPath().c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi);
        if (started) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
        SetTimer(h, 2, started ? 10000 : 1500, nullptr);  // fallback: close anyway
        return 0;
    }
    case WM_APP_ABOUT:
        if (wp) {
            std::string data;
            {
                std::lock_guard<std::mutex> l(g_aboutMu);
                data.swap(g_avatarData);
            }
            if (!data.empty()) g_avatar = ImageFromMemory((const uint8_t*)data.data(), (DWORD)data.size());
        }
        if (g_page == Page::About) SetStatus(wp ? L"About the maker of PumpkinLoader." : L"GitHub could not be reached.");
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_APP_LATEST:
        if (!g_busy && IsGameDir(g_game)) {
            g_state = Detect();
            if (g_page == Page::Main) DescribeState();
        }
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_APP_REFRESH:
        if (g_gotoConsole.exchange(false) && g_page != Page::Console) GoPage(Page::Console);
        if (g_rescan.exchange(false)) {
            Rescan();
            g_scroll = (std::min)(g_scroll, MaxScroll());
        }
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        Paint(dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_CLOSE:
        if (g_shell && g_gameProc && WaitForSingleObject(g_gameProc, 0) == WAIT_TIMEOUT) {
            ShowWindow(h, SW_MINIMIZE);  // Steam counts the game as running while we run
            SetStatus(L"PumpkinLoader stays open while the game runs and goes back to its main page when you quit the game.");
            return 0;
        }
        if (g_busy && MessageBoxW(h, L"Still working. Close anyway?", L"PumpkinLoader", MB_YESNO | MB_ICONWARNING) != IDYES) return 0;
        DestroyWindow(h);
        return 0;
    case WM_DESTROY: PostQuitMessage((int)g_gameExit); return 0;
    }
    if (m == WM_PL_HANDOVER && m != 0) {
        if (g_shell && g_gameProc && WaitForSingleObject(g_gameProc, 0) == WAIT_TIMEOUT) return 0;  // never while the game runs
        ShowWindow(h, SW_HIDE);
        DestroyWindow(h);
        return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

// PumpkinLoader.exe /testvdf <in.vdf> <out.vdf> install|remove : the launch-option edit on a COPY
// of a localconfig.vdf (for testing; Steam's own files are not touched).
static int TestVdf(int argc, LPWSTR* argv) {
    if (argc < 5) return 2;
    g_game = FindGame();
    std::vector<uint8_t> raw;
    if (!ReadAll(argv[2], raw)) return 3;
    std::string t(raw.begin(), raw.end());
    VdfSpot s = FindSpot(t);
    std::string opt;
    bool install = _wcsicmp(argv[4], L"install") == 0;
    if (!NewOptions(s.options, install, opt)) return 4;
    if (s.opt) t.replace(s.optB, s.optE - s.optB, VdfQuote(opt));
    else if (s.app && install) t.insert(s.appOpen, "\n\t\t\t\t\t\t\"LaunchOptions\"\t\t" + VdfQuote(opt));
    else if (s.apps && install) t.insert(s.appsOpen, "\n\t\t\t\t\t\"618850\"\n\t\t\t\t\t{\n\t\t\t\t\t\t\"LaunchOptions\"\t\t" + VdfQuote(opt) + "\n\t\t\t\t\t}");
    std::wstring err;
    return WriteFileSafe(argv[3], (const uint8_t*)t.data(), (DWORD)t.size(), err) ? (s.opt ? 10 : s.app ? 11 : s.apps ? 12 : 13) : 5;
}

// GDI+ objects must go before GdiplusShutdown (else they crash when freed at exit).
static void Cleanup(ULONG_PTR token) {
    DeleteObject(g_editFont);
    if (g_searchFont) DeleteObject(g_searchFont);
    DeleteObject(g_editBrush);
    g_wood.reset();
    g_logo.reset();
    g_avatar.reset();
    g_uiFamily.reset();
    g_fonts.reset();
    GdiplusShutdown(token);
    CoUninitialize();
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    {
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        if (argv && argc > 1 && _wcsicmp(argv[1], L"/testvdf") == 0) {
            int rc = TestVdf(argc, argv);
            LocalFree(argv);
            return rc;
        }
        if (argv) LocalFree(argv);
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_SYSTEM_AWARE);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    GdiplusStartupInput gsi;
    ULONG_PTR token = 0;
    GdiplusStartup(&token, &gsi, nullptr);
    LoadFonts();
    g_wood = LoadImageRes(IDR_WOOD);
    g_logo = LoadImageRes(IDR_LOGO);

    HDC screen = GetDC(nullptr);
    g_scale = GetDeviceCaps(screen, LOGPIXELSX) / 96.f;
    ReleaseDC(nullptr, screen);

    HICON icon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_APP));
    if (!icon) icon = LoadIconW(nullptr, IDI_APPLICATION);
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hIcon = wc.hIconSm = icon;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kWndClass;
    RegisterClassExW(&wc);

    int w = (int)std::lround(kW * g_scale), hgt = (int)std::lround(kH * g_scale);
    RECT wa;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    g_hwnd = CreateWindowExW(WS_EX_APPWINDOW, wc.lpszClassName, L"PumpkinLoader", WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU | WS_CLIPCHILDREN,
                             wa.left + (wa.right - wa.left - w) / 2, wa.top + (wa.bottom - wa.top - hgt) / 2, w, hgt,
                             nullptr, nullptr, inst, nullptr);
    // rounded corners on Windows 11 (attribute 33 = DWMWA_WINDOW_CORNER_PREFERENCE; ignored elsewhere)
    if (HMODULE dwm = LoadLibraryW(L"dwmapi.dll")) {
        using SetAttr = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
        if (auto fn = reinterpret_cast<SetAttr>(GetProcAddress(dwm, "DwmSetWindowAttribute"))) {
            int round = 2;
            fn(g_hwnd, 33, &round, sizeof(round));
        }
    }

    // command box of the CONSOLE page
    g_editBrush = CreateSolidBrush(RGB(255, 250, 238));
    g_edit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL, 0, 0, 10, 10, g_hwnd, nullptr, inst, nullptr);
    Relayout();
    SendMessageW(g_edit, EM_SETCUEBANNER, TRUE, (LPARAM)L"Type a command (help lists them) and press Enter");
    g_editProc = (WNDPROC)SetWindowLongPtrW(g_edit, GWLP_WNDPROC, (LONG_PTR)EditProc);
    g_search = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL, 0, 0, 10, 10, g_hwnd, nullptr, inst, nullptr);
    SendMessageW(g_search, EM_SETCUEBANNER, TRUE, (LPARAM)L"Search mods...");
    g_form.Create(g_hwnd, inst);  // the mod settings form (hidden until a mod's Settings is opened)
    g_form.onChange = [] {
        if (!g_cfgDirty) { g_cfgDirty = true; InvalidateRect(g_hwnd, nullptr, FALSE); }
    };
    Relayout();
    std::thread(PipeThread).detach();

    // Started by Steam with %command%? Then start the game with the loader and show its console.
    std::wstring shellProblem;
    if (StartGameFromSteam(shellProblem)) {
        g_state = Detect();
        GoPage(Page::Console);
        SetStatus(shellProblem);  // empty = all fine: the console page then shows no status bar
        SetTimer(g_hwnd, 1, 120, nullptr);
        // LAUNCH GAME in an open PumpkinLoader window: open exactly where it is (same size, maximized
        // or not) and close it, so it looks like one window that switched to the console
        HWND prev = nullptr;
        for (HWND c = nullptr; (c = FindWindowExW(nullptr, c, kWndClass, nullptr)) != nullptr;)
            if (c != g_hwnd && IsWindowVisible(c)) { prev = c; break; }
        if (prev) {
            WINDOWPLACEMENT wp{sizeof(wp)};
            if (GetWindowPlacement(prev, &wp)) {
                if (wp.showCmd == SW_SHOWMINIMIZED || wp.showCmd == SW_MINIMIZE) wp.showCmd = SW_SHOWNORMAL;
                show = (int)wp.showCmd;
                wp.showCmd = SW_HIDE;  // place it now, show it below
                SetWindowPlacement(g_hwnd, &wp);
            }
        }
        ShowWindow(g_hwnd, show);
        if (prev) {
            SetForegroundWindow(g_hwnd);
            PostMessageW(prev, WM_PL_HANDOVER, 0, 0);
        }
        UpdateWindow(g_hwnd);
        MSG msg;
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        Cleanup(token);
        return (int)g_gameExit;
    }

    // PumpkinLoader.exe /game "<folder>" picks the folder instead of asking Steam; /mods opens MANAGE MODS
    bool startMods = false, afterGame = false;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; argv && i < argc; ++i) {
        if ((_wcsicmp(argv[i], L"/game") == 0 || _wcsicmp(argv[i], L"-game") == 0) && i + 1 < argc) g_game = NormalizeGameDir(argv[++i]);
        else if (_wcsicmp(argv[i], L"/mods") == 0 || _wcsicmp(argv[i], L"-mods") == 0) startMods = true;
        else if (_wcsicmp(argv[i], L"/console") == 0 || _wcsicmp(argv[i], L"-console") == 0) g_gotoConsole = true;
        else if (_wcsicmp(argv[i], L"/aftergame") == 0) afterGame = true;
        else if ((_wcsicmp(argv[i], L"/addmod") == 0 || _wcsicmp(argv[i], L"-addmod") == 0) && i + 1 < argc) g_addPath = argv[++i];
    }
    if (argv) LocalFree(argv);
    if (g_game.empty()) g_game = FindGame();
    if (IsGameDir(g_game)) DeleteFileW((ExePath() + L".old").c_str());  // left by an update of the running program
    g_state = Detect();
    Rescan();
    if ((startMods || !g_addPath.empty()) && IsGameDir(g_game)) GoPage(Page::Mods);
    else DescribeState();
    if (!g_addPath.empty() && IsGameDir(g_game)) RunTask(DoAddMod);  // PumpkinLoader.exe /addmod "<mod.zip>"
    CheckGitHub();
    SetTimer(g_hwnd, 1, 120, nullptr);
    HWND prev = nullptr;  // after the game: the window that held it (same place and size), closed below
    if (afterGame) {
        for (HWND c = nullptr; (c = FindWindowExW(nullptr, c, kWndClass, nullptr)) != nullptr;)
            if (c != g_hwnd && IsWindowVisible(c)) { prev = c; break; }
        WINDOWPLACEMENT wp{sizeof(wp)};
        if (prev && GetWindowPlacement(prev, &wp)) {
            if (wp.showCmd == SW_SHOWMINIMIZED || wp.showCmd == SW_MINIMIZE) wp.showCmd = SW_SHOWNORMAL;
            show = (int)wp.showCmd;
            wp.showCmd = SW_HIDE;
            SetWindowPlacement(g_hwnd, &wp);
        }
    }
    ShowWindow(g_hwnd, show);
    if (prev) {
        SetForegroundWindow(g_hwnd);
        PostMessageW(prev, WM_PL_HANDOVER, 0, 0);
    }
    UpdateWindow(g_hwnd);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    Cleanup(token);
    return 0;
}
