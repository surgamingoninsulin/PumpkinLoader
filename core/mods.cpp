#include "mods.h"

#include <windows.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>
#include <vector>

#include "api.h"
#include "content.h"
#include "log.h"
#include "nlohmann/json.hpp"

namespace pl::mods {
namespace fs = std::filesystem;
namespace {
struct ModInfo {
    fs::path dir;
    bool hasContent = false;
    bool hasGameData = false;  // GameData folder: merged into the game's data tables by PumpkinLoader.exe
    std::string name, version, author, dll, lua;
    int loadOrder = 0;
    bool enabled = true;
    std::vector<std::string> deps;  // "Dependencies": names of mods this one needs ("owner/Repo" -> "Repo")
    std::string missing;            // set when a dependency is missing or disabled: the mod is not loaded
};

bool SameName(const std::string& a, const std::string& b) { return _stricmp(a.c_str(), b.c_str()) == 0; }

std::vector<ModInfo> g_mods;  // for Describe(); game thread

std::string Utf8(const fs::path& p) {
    auto u = p.u8string();
    return std::string(u.begin(), u.end());
}

bool ReadManifest(const fs::path& dir, ModInfo& out) {
    std::ifstream f(dir / "mod.json");
    if (!f) return false;
    nlohmann::json j = nlohmann::json::parse(f, nullptr, false, true);  // allow comments
    if (j.is_discarded() || !j.is_object()) {
        Log("  %s: mod.json is not valid JSON - skipped", Utf8(dir.filename()).c_str());
        return false;
    }
    out.dir = dir;
    try {  // a wrong value type (e.g. "LoadOrder": "1") must not crash the game
    out.name = j.value("Name", Utf8(dir.filename()));
    out.version = j.value("Version", "?");
    out.author = j.value("Author", "?");
    out.dll = j.value("Dll", "");
    out.lua = j.value("Lua", "");
    out.loadOrder = j.value("LoadOrder", 0);
    out.enabled = j.value("Enabled", true);
    if (j.contains("Dependencies") && j["Dependencies"].is_array())
        for (const auto& d : j["Dependencies"])
            if (d.is_string() && !d.get<std::string>().empty()) {
                std::string n = d.get<std::string>();
                out.deps.push_back(n.substr(n.find('/') == std::string::npos ? 0 : n.find('/') + 1));
            }
    } catch (const std::exception& e) {
        Log("  %s: ERROR in mod.json: %s - skipped", Utf8(dir.filename()).c_str(), e.what());
        return false;
    }
    out.hasContent = fs::exists(dir / "content.json");
    out.hasGameData = fs::is_directory(dir / "GameData");
    return true;
}

void LoadCpp(const ModInfo& m) {
    fs::path dll = m.dir / fs::path(std::u8string(m.dll.begin(), m.dll.end()));
    HMODULE h = LoadLibraryExW(dll.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!h) {
        Log("  %s: could not load %s (error %lu)", m.name.c_str(), m.dll.c_str(), GetLastError());
        return;
    }
    auto init = reinterpret_cast<PL_ModInitFn>(GetProcAddress(h, "PL_ModInit"));
    if (!init) {
        Log("  %s: %s has no PL_ModInit export", m.name.c_str(), m.dll.c_str());
        return;
    }
    int rc = init(GetApi(), Utf8(m.dir).c_str());
    Log("  %s %s by %s: C++ %s", m.name.c_str(), m.version.c_str(), m.author.c_str(),
        rc == 0 ? "loaded" : ("init failed, code " + std::to_string(rc)).c_str());
}
using LuaLoadFn = int (*)(const PL_API*, const char*, const char*, const char*);
using LuaVersionFn = const char* (*)();
LuaLoadFn g_luaLoad = nullptr;
bool g_luaTried = false;

// The Lua module is a separate DLL: if it is missing or broken, C++ mods are unaffected.
bool EnsureLua(const fs::path& loaderDir) {
    if (g_luaTried) return g_luaLoad != nullptr;
    g_luaTried = true;
    fs::path dll = loaderDir / "PumpkinLoader.Lua.dll";
    HMODULE h = LoadLibraryExW(dll.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!h) {
        Log("Lua module not available (%s, error %lu) - Lua parts of mods are skipped, C++ mods still load.",
            Utf8(dll.filename()).c_str(), GetLastError());
        return false;
    }
    g_luaLoad = reinterpret_cast<LuaLoadFn>(GetProcAddress(h, "PLLua_LoadMod"));
    auto ver = reinterpret_cast<LuaVersionFn>(GetProcAddress(h, "PLLua_Version"));
    if (!g_luaLoad) {
        Log("Lua module is invalid (no PLLua_LoadMod) - Lua skipped.");
        return false;
    }
    Log("Lua module loaded: %s", ver ? ver() : "?");
    return true;
}

void LoadLua(const ModInfo& m, const fs::path& loaderDir) {
    if (!EnsureLua(loaderDir)) return;
    int rc = g_luaLoad(GetApi(), m.name.c_str(), Utf8(m.dir).c_str(), m.lua.c_str());
    Log("  %s %s by %s: Lua %s", m.name.c_str(), m.version.c_str(), m.author.c_str(),
        rc == 0 ? "loaded" : ("failed (see error above), code " + std::to_string(rc)).c_str());
}
}  // namespace

void LoadAll(const std::wstring& loaderDir) {
    fs::path root = fs::path(loaderDir) / "Mods";
    std::vector<ModInfo> mods;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(root, ec)) {
        ModInfo m;
        if (e.is_directory() && ReadManifest(e.path(), m)) mods.push_back(std::move(m));
    }
    std::sort(mods.begin(), mods.end(), [](const ModInfo& a, const ModInfo& b) {
        return a.loadOrder != b.loadOrder ? a.loadOrder < b.loadOrder : a.name < b.name;
    });
    // Dependencies: a mod loads only when every mod it needs is installed and enabled (checked
    // again until nothing changes, so a missing dependency of a dependency counts too), and after them.
    auto find = [&](const std::string& n) -> ModInfo* {
        for (ModInfo& o : mods)
            if (SameName(o.name, n) || SameName(Utf8(o.dir.filename()), n)) return &o;
        return nullptr;
    };
    for (bool changed = true; changed;) {
        changed = false;
        for (ModInfo& m : mods) {
            if (!m.enabled || !m.missing.empty()) continue;
            for (const std::string& d : m.deps) {
                ModInfo* o = find(d);
                if (o && o->enabled && o->missing.empty()) continue;
                m.missing = d + (!o ? " is not installed" : !o->enabled ? " is disabled" : " cannot load");
                changed = true;
                break;
            }
        }
    }
    std::vector<ModInfo> ordered;
    std::vector<const ModInfo*> visiting;
    std::function<void(ModInfo&)> place = [&](ModInfo& m) {
        for (const ModInfo& o : ordered)
            if (&o == &m || SameName(o.name, m.name)) return;
        if (std::find(visiting.begin(), visiting.end(), &m) != visiting.end()) return;  // a loop: keep the order
        visiting.push_back(&m);
        for (const std::string& d : m.deps)
            if (ModInfo* o = find(d)) place(*o);
        visiting.pop_back();
        ordered.push_back(m);
    };
    for (ModInfo& m : mods) place(m);
    mods = std::move(ordered);
    Log("Loading mods (%zu found):", mods.size());
    for (const ModInfo& m : mods) {
        if (!m.enabled) {
            Log("  %s: disabled in mod.json", m.name.c_str());
            continue;
        }
        if (!m.missing.empty()) {
            Log("  %s: WARNING not loaded - it needs %s (get it in PumpkinLoader.exe > MANAGE MODS > GET MODS)",
                m.name.c_str(), m.missing.c_str());
            continue;
        }
        if (!m.dll.empty()) LoadCpp(m);
        if (!m.lua.empty()) LoadLua(m, fs::path(loaderDir));
        if (m.hasContent) content::LoadMod(m.name, m.dir.wstring());
        if (m.hasGameData)
            Log("  %s %s by %s: game data tables (GameData, applied when the game started)", m.name.c_str(),
                m.version.c_str(), m.author.c_str());
        if (m.dll.empty() && m.lua.empty() && !m.hasContent && !m.hasGameData)
            Log("  %s: no Dll, Lua or content.json - nothing to load", m.name.c_str());
    }
    g_mods = mods;
}

std::vector<std::string> Describe() {
    std::vector<std::string> out;
    if (g_mods.empty()) out.push_back("no mods installed (put them in PumpkinLoader\\Mods)");
    for (const ModInfo& m : g_mods) {
        std::string parts;
        if (!m.dll.empty()) parts += "C++ ";
        if (!m.lua.empty()) parts += "Lua ";
        if (m.hasContent) parts += "content ";
        if (m.hasGameData) parts += "game-data ";
        out.push_back(m.name + " " + m.version + " by " + m.author + "  [" + parts + "]" + (m.enabled ? "" : "  (disabled)") +
                      (m.missing.empty() ? "" : "  (not loaded: needs " + m.missing + ")"));
    }
    return out;
}
}  // namespace pl::mods
