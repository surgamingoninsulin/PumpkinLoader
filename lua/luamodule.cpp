// PumpkinLoader.Lua.dll - the Lua module. Sits on top of the C++ API (PL_API) only, so the
// core never depends on it: if this DLL is missing or fails, C++ mods keep working.
//
// Each Lua mod gets its own Lua state (one broken script cannot affect another).
// Every call into Lua is protected: errors are logged, never thrown into the game.
#define SOL_ALL_SAFETIES_ON 1
#include <sol/sol.hpp>

#include <windows.h>

#include <PumpkinLoader/PumpkinLoader.h>

#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace {
const PL_API* api = nullptr;

struct LuaMod {
    std::string name;
    std::string dir;
    sol::state lua;
    void Log(const std::string& msg) const { api->Log(name.c_str(), msg.c_str()); }
};
std::vector<std::unique_ptr<LuaMod>> g_mods;

// ---------- values ----------
struct LObject {
    PL_Object* ptr = nullptr;
};

std::string ObjName(PL_Object* o, int (*fn)(PL_Object*, char*, int)) {
    char buf[1024];
    return (o && fn(o, buf, sizeof buf) > 0) ? std::string(buf) : std::string();
}

// Reads one property at base+info.offset into a Lua value (nil for unsupported types).
sol::object ReadValue(sol::state_view lua, const uint8_t* base, const PL_PropertyInfo& pi) {
    const uint8_t* p = base + pi.offset;
    const std::string t = pi.type;
    if (t == "IntProperty") return sol::make_object(lua, *reinterpret_cast<const int32_t*>(p));
    if (t == "Int64Property") return sol::make_object(lua, *reinterpret_cast<const int64_t*>(p));
    if (t == "ByteProperty") return sol::make_object(lua, static_cast<int>(*p));
    if (t == "FloatProperty") return sol::make_object(lua, *reinterpret_cast<const float*>(p));
    if (t == "DoubleProperty") return sol::make_object(lua, *reinterpret_cast<const double*>(p));
    if (t == "BoolProperty") return sol::make_object(lua, (*p & pi.boolMask) != 0);
    if (t == "StrProperty") {
        char buf[4096];
        api->ReadFString(p, buf, sizeof buf);
        return sol::make_object(lua, std::string(buf));
    }
    if (t == "NameProperty") {
        char buf[1024];
        api->ReadFName(p, buf, sizeof buf);
        return sol::make_object(lua, std::string(buf));
    }
    if (t == "ObjectProperty" || t == "ClassProperty" || t == "WeakObjectProperty") {
        PL_Object* o = *reinterpret_cast<PL_Object* const*>(p);
        return o ? sol::make_object(lua, LObject{o}) : sol::lua_nil;
    }
    return sol::lua_nil;
}

// Writes a Lua value into a property. Returns an error message, or empty on success.
std::string WriteValue(uint8_t* base, const PL_PropertyInfo& pi, const sol::object& v) {
    uint8_t* p = base + pi.offset;
    const std::string t = pi.type;
    if (t == "IntProperty" && v.is<double>()) { *reinterpret_cast<int32_t*>(p) = static_cast<int32_t>(v.as<double>()); return {}; }
    if (t == "Int64Property" && v.is<double>()) { *reinterpret_cast<int64_t*>(p) = static_cast<int64_t>(v.as<double>()); return {}; }
    if (t == "ByteProperty" && v.is<double>()) { *p = static_cast<uint8_t>(v.as<double>()); return {}; }
    if (t == "FloatProperty" && v.is<double>()) { *reinterpret_cast<float*>(p) = static_cast<float>(v.as<double>()); return {}; }
    if (t == "DoubleProperty" && v.is<double>()) { *reinterpret_cast<double*>(p) = v.as<double>(); return {}; }
    if (t == "BoolProperty" && v.is<bool>()) {
        *p = v.as<bool>() ? static_cast<uint8_t>(*p | pi.boolMask) : static_cast<uint8_t>(*p & ~pi.boolMask);
        return {};
    }
    if ((t == "ObjectProperty" || t == "ClassProperty")) {
        if (v.get_type() == sol::type::lua_nil) { *reinterpret_cast<PL_Object**>(p) = nullptr; return {}; }
        if (v.is<LObject>()) { *reinterpret_cast<PL_Object**>(p) = v.as<LObject>().ptr; return {}; }
    }
    return "cannot write a " + std::string(sol::type_name(v.lua_state(), v.get_type())) + " into " + t +
           " (supported: numbers, bools, objects)";
}

// ---------- parameter blocks (hook params, call results) ----------
struct LParams {
    PL_Object* function = nullptr;
    uint8_t* data = nullptr;
    std::shared_ptr<std::vector<uint8_t>> owner;  // set for Call() results: keeps the data alive
};

// ---------- hooks ----------
struct HookCtx {
    LuaMod* mod;
    sol::protected_function pre, post;
};

int RunHook(HookCtx* c, sol::protected_function& fn, PL_Object* self, PL_Object* function, void* params) {
    if (!fn.valid()) return 0;
    sol::protected_function_result r =
        fn(self ? sol::make_object(c->mod->lua, LObject{self}) : sol::lua_nil, LParams{function, static_cast<uint8_t*>(params)});
    if (!r.valid()) {
        sol::error e = r;
        c->mod->Log(std::string("Lua error in hook: ") + e.what());
        return 0;
    }
    return (r.return_count() > 0 && r.get<sol::object>().is<bool>() && r.get<bool>()) ? 1 : 0;
}
int PreThunk(void* u, PL_Object* s, PL_Object* f, void* p) { auto* c = static_cast<HookCtx*>(u); return RunHook(c, c->pre, s, f, p); }
int PostThunk(void* u, PL_Object* s, PL_Object* f, void* p) { auto* c = static_cast<HookCtx*>(u); return RunHook(c, c->post, s, f, p); }

struct TickCtx {
    LuaMod* mod;
    sol::protected_function fn;
};
void TickThunk(void* u, float dt) {
    auto* c = static_cast<TickCtx*>(u);
    sol::protected_function_result r = c->fn(dt);
    if (!r.valid()) {
        sol::error e = r;
        c->mod->Log(std::string("Lua error in OnTick: ") + e.what());
    }
}

struct CommandCtx {
    LuaMod* mod;
    sol::protected_function fn;
};
void CommandThunk(void* u, const char* args) {
    auto* c = static_cast<CommandCtx*>(u);
    sol::protected_function_result r = c->fn(std::string(args ? args : ""));
    if (!r.valid()) {
        sol::error e = r;
        c->mod->Log(std::string("Lua error in command: ") + e.what());
    }
}

// ---------- bindings ----------
void Bind(LuaMod& m) {
    sol::state& lua = m.lua;
    LuaMod* mp = &m;

    lua.new_usertype<LObject>("UObject", sol::no_constructor,
        "IsValid", [](const LObject& o) { return o.ptr != nullptr; },
        "GetName", [](const LObject& o) { return ObjName(o.ptr, api->GetName); },
        "GetPathName", [](const LObject& o) { return ObjName(o.ptr, api->GetPathName); },
        "GetClass", [](sol::this_state s, const LObject& o) -> sol::object {
            PL_Object* c = o.ptr ? api->GetClass(o.ptr) : nullptr;
            return c ? sol::make_object(s, LObject{c}) : sol::lua_nil;
        },
        "GetClassName", [](const LObject& o) { return o.ptr ? ObjName(api->GetClass(o.ptr), api->GetName) : std::string(); },
        "Get", [](sol::this_state s, const LObject& o, const std::string& name) -> sol::object {
            PL_PropertyInfo pi{};
            if (!o.ptr || api->GetPropertyInfo(o.ptr, name.c_str(), &pi) != 0) return sol::lua_nil;
            return ReadValue(s, reinterpret_cast<const uint8_t*>(o.ptr), pi);
        },
        "Set", [mp](const LObject& o, const std::string& name, sol::object v) {
            PL_PropertyInfo pi{};
            if (!o.ptr || api->GetPropertyInfo(o.ptr, name.c_str(), &pi) != 0) { mp->Log("Set: no property '" + name + "'"); return false; }
            std::string err = WriteValue(reinterpret_cast<uint8_t*>(o.ptr), pi, v);
            if (!err.empty()) mp->Log("Set " + name + ": " + err);
            return err.empty();
        },
        // obj:Call("FunctionName", {Param = value, ...}) -> Params object; read results with :Get("ReturnValue")
        "Call", [mp](sol::this_state s, const LObject& o, const std::string& fname, sol::optional<sol::table> args) -> sol::object {
            PL_Object* fn = o.ptr ? api->FindFunction(o.ptr, fname.c_str()) : nullptr;
            if (!fn) { mp->Log("Call: no function '" + fname + "'"); return sol::lua_nil; }
            auto buf = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(api->GetParamsSize(fn)) + 16, 0);
            if (args) {
                for (auto& [k, v] : *args) {
                    if (!k.is<std::string>()) continue;
                    std::string key = k.as<std::string>();
                    PL_PropertyInfo pi{};
                    if (api->GetPropertyInfo(fn, key.c_str(), &pi) != 0) { mp->Log("Call " + fname + ": no parameter '" + key + "'"); return sol::lua_nil; }
                    std::string err = WriteValue(buf->data(), pi, v);
                    if (!err.empty()) { mp->Log("Call " + fname + " " + key + ": " + err); return sol::lua_nil; }
                }
            }
            api->CallFunction(o.ptr, fn, buf->data());
            return sol::make_object(s, LParams{fn, buf->data(), buf});
        },
        sol::meta_function::to_string, [](const LObject& o) { return "UObject(" + ObjName(o.ptr, api->GetPathName) + ")"; },
        sol::meta_function::equal_to, [](const LObject& a, const LObject& b) { return a.ptr == b.ptr; });

    lua.new_usertype<LParams>("Params", sol::no_constructor,
        "Get", [](sol::this_state s, const LParams& p, const std::string& name) -> sol::object {
            PL_PropertyInfo pi{};
            if (!p.data || api->GetPropertyInfo(p.function, name.c_str(), &pi) != 0) return sol::lua_nil;
            return ReadValue(s, p.data, pi);
        },
        "Set", [mp](const LParams& p, const std::string& name, sol::object v) {
            PL_PropertyInfo pi{};
            if (!p.data || api->GetPropertyInfo(p.function, name.c_str(), &pi) != 0) { mp->Log("Params:Set: no parameter '" + name + "'"); return false; }
            std::string err = WriteValue(p.data, pi, v);
            if (!err.empty()) mp->Log("Params:Set " + name + ": " + err);
            return err.empty();
        },
        "Available", [](const LParams& p) { return p.data != nullptr; },
        "FunctionName", [](const LParams& p) { return ObjName(p.function, api->GetName); });

    lua["ModName"] = m.name;
    lua["ModDir"] = m.dir;
    lua.set_function("print", [mp](sol::variadic_args va, sol::this_state s) {
        std::string line;
        sol::state_view L(s);
        sol::protected_function tostr = L["tostring"];
        for (auto v : va) {
            if (!line.empty()) line += "\t";
            sol::protected_function_result r = tostr(v);
            line += r.valid() ? r.get<std::string>() : "?";
        }
        mp->Log(line);
    });
    lua.set_function("FindObject", [](sol::this_state s, const std::string& path) -> sol::object {
        PL_Object* o = api->FindObject(path.c_str());
        return o ? sol::make_object(s, LObject{o}) : sol::lua_nil;
    });
    // FindObjects("ClassName", max) -> list of live objects whose class has that name.
    // Scans all objects; each distinct class name is built once (a few thousand classes, not
    // ~265k objects), so a scan takes milliseconds instead of seconds.
    lua.set_function("FindObjects", [](sol::this_state s, const std::string& cls, sol::optional<int> max) {
        sol::table t = sol::state_view(s).create_table();
        int limit = max.value_or(100), n = 0;
        std::unordered_map<PL_Object*, bool> matches;
        for (int32_t i = 0, c = api->ObjectCount(); i < c && n < limit; ++i) {
            PL_Object* o = api->ObjectAt(i);
            if (!o) continue;
            PL_Object* k = api->GetClass(o);
            auto it = matches.find(k);
            if (it == matches.end()) it = matches.emplace(k, ObjName(k, api->GetName) == cls).first;
            if (it->second) t[++n] = LObject{o};
        }
        return t;
    });
    lua.set_function("HookFunction", [mp](const std::string& path, sol::protected_function pre, sol::optional<sol::protected_function> post) {
        auto* c = new HookCtx{mp, pre, post.value_or(sol::protected_function())};  // lives as long as the game
        return api->HookFunction(path.c_str(), PreThunk, PostThunk, c) == 0;
    });
    lua.set_function("HookProcessEvent", [mp](sol::protected_function pre, sol::optional<sol::protected_function> post) {
        auto* c = new HookCtx{mp, pre, post.value_or(sol::protected_function())};
        return api->HookProcessEvent(PreThunk, PostThunk, c) == 0;
    });
    lua.set_function("OnTick", [mp](sol::protected_function fn) {
        return api->OnTick(TickThunk, new TickCtx{mp, fn}) == 0;
    });
    lua.set_function("ObjectCount", [] { return api->ObjectCount(); });
    // ReplaceTexture("/Game/.../Potato.Potato", "potato.png")  (file relative to the mod folder)
    lua.set_function("ReplaceTexture", [mp](const std::string& target, const std::string& file) {
        if (api->version < 3) { mp->Log("ReplaceTexture needs PumpkinLoader API v3"); return false; }
        const bool absolute = file.size() > 1 && (file[1] == ':' || file[0] == '\\' || file[0] == '/');
        const std::string full = absolute ? file : mp->dir + "\\" + file;
        return api->ReplaceTexture(mp->name.c_str(), target.c_str(), full.c_str()) == 0;
    });
    // AddCommand("name", "help text", function(args) ... end)  -> console command
    lua.set_function("AddCommand", [mp](const std::string& name, const std::string& help, sol::protected_function fn) {
        if (api->version < 3) { mp->Log("AddCommand needs PumpkinLoader API v3"); return false; }
        auto* ctx = new CommandCtx{mp, std::move(fn)};
        return api->AddConsoleCommand(mp->name.c_str(), name.c_str(), help.c_str(), CommandThunk, ctx) == 0;
    });
    lua.set_function("ChatPrint", [mp](sol::variadic_args va, sol::this_state s) {
        sol::state_view L(s);
        sol::protected_function tostr = L["tostring"];
        std::string line;
        for (auto v : va) {
            if (!line.empty()) line += ' ';
            sol::protected_function_result r = tostr(v);
            line += r.valid() ? r.get<std::string>() : std::string("?");
        }
        if (api->version >= 2 && api->size >= offsetof(PL_API, ChatPrint) + sizeof(void*)) api->ChatPrint(line.c_str());
        else mp->Log("ChatPrint needs PumpkinLoader API v2: " + line);
    });
}
}  // namespace

extern "C" __declspec(dllexport) int PLLua_LoadMod(const PL_API* a, const char* modName, const char* modDir, const char* luaFile) {
    api = a;
    auto m = std::make_unique<LuaMod>();
    m->name = modName;
    m->dir = modDir;
    try {
        m->lua.open_libraries(sol::lib::base, sol::lib::package, sol::lib::string, sol::lib::table, sol::lib::math,
                              sol::lib::utf8, sol::lib::os, sol::lib::io, sol::lib::coroutine);
        // require() finds modules inside the mod folder
        m->lua["package"]["path"] = std::string(modDir) + "\\?.lua;" + std::string(modDir) + "\\?\\init.lua";
        Bind(*m);
        std::string file = std::string(modDir) + "\\" + luaFile;
        sol::protected_function_result r = m->lua.safe_script_file(file, sol::script_pass_on_error);
        if (!r.valid()) {
            sol::error e = r;
            m->Log(std::string("Lua error while loading ") + luaFile + ": " + e.what());
            return 2;
        }
    } catch (const std::exception& e) {
        m->Log(std::string("Lua module exception: ") + e.what());
        return 3;
    }
    g_mods.push_back(std::move(m));
    return 0;
}

extern "C" __declspec(dllexport) const char* PLLua_Version() { return LUA_RELEASE " via sol2 3.3.0"; }
