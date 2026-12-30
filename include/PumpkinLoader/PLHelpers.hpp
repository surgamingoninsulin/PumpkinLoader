// PLHelpers.hpp - header-only helpers for C++ PumpkinLoader mods (optional).
//
//   #include <PumpkinLoader/PLHelpers.hpp>
//   pl::Init(api);                       // in PL_ModInit
//   PL_Object* me = pl::LocalCharacter(); // in a tick (null in menus / loading)
//   if (float* st = pl::Field<float>(me, "Stamina")) *st = 100.0f;
//   pl::Call fn(pl::Fn("/Script/Engine.Actor:SetActorEnableCollision"));
//   fn.Set<bool>("bNewActorEnableCollision", false); fn.Run(me);
//
// Everything here must run on the game thread (PL_ModInit, hooks, OnTick, console commands).
#pragma once
#include <PumpkinLoader/PumpkinLoader.h>

#include <windows.h>

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>

namespace pl {

inline const PL_API*& Api() {
    static const PL_API* api = nullptr;
    return api;
}
inline void Init(const PL_API* api) { Api() = api; }

struct Vec3 { float x, y, z; };
struct Rot3 { float pitch, yaw, roll; };  // FRotator order

inline int32_t IndexOf(PL_Object* o) { return *reinterpret_cast<int32_t*>(reinterpret_cast<char*>(o) + 0x0C); }
inline PL_Object* OuterOf(PL_Object* o) { return *reinterpret_cast<PL_Object**>(reinterpret_cast<char*>(o) + 0x20); }

// Object lookup by path, cached (null results are retried).
inline PL_Object* Fn(const char* path) {
    static std::unordered_map<std::string, PL_Object*> cache;
    PL_Object*& slot = cache[path];
    if (!slot) slot = Api()->FindObject(path);
    return slot;
}

// Property info cached per (class, name): offsets never change for a class.
inline const PL_PropertyInfo* Prop(PL_Object* obj, const char* name) {
    static std::unordered_map<std::string, PL_PropertyInfo> cache;
    static std::unordered_map<std::string, bool> missing;
    if (!obj) return nullptr;
    char key[192];
    snprintf(key, sizeof key, "%p|%s", static_cast<void*>(Api()->GetClass(obj)), name);
    if (auto it = cache.find(key); it != cache.end()) return &it->second;
    if (missing.count(key)) return nullptr;
    PL_PropertyInfo info;
    if (Api()->GetPropertyInfo(obj, name, &info) != 0) {
        missing[key] = true;
        return nullptr;
    }
    return &(cache[key] = info);
}

// Pointer to a field of obj, or null if obj is null / has no such property.
template <class T>
T* Field(PL_Object* obj, const char* name) {
    const PL_PropertyInfo* info = Prop(obj, name);
    return info ? reinterpret_cast<T*>(reinterpret_cast<char*>(obj) + info->offset) : nullptr;
}

inline PL_Object* ObjField(PL_Object* obj, const char* name) {
    PL_Object** p = Field<PL_Object*>(obj, name);
    return p ? *p : nullptr;
}

inline bool GetBool(PL_Object* obj, const char* name, bool def = false) {
    const PL_PropertyInfo* pi = Prop(obj, name);
    if (!pi) return def;
    uint8_t mask = pi->boolMask ? pi->boolMask : 0xFF;
    return (reinterpret_cast<uint8_t*>(obj)[pi->offset] & mask) != 0;
}

inline bool SetBool(PL_Object* obj, const char* name, bool value) {
    const PL_PropertyInfo* pi = Prop(obj, name);
    if (!pi) return false;
    uint8_t* p = reinterpret_cast<uint8_t*>(obj) + pi->offset;
    uint8_t mask = pi->boolMask ? pi->boolMask : 0xFF;
    *p = value ? static_cast<uint8_t>(*p | mask) : static_cast<uint8_t>(*p & ~mask);
    return true;
}

// Calls a UFunction with named parameters.
struct Call {
    PL_Object* fn;
    alignas(8) char buf[512] = {};
    explicit Call(PL_Object* f) : fn(f) {}
    explicit operator bool() const { return fn != nullptr; }
    template <class T>
    Call& Set(const char* name, const T& v) {
        int off = fn ? Api()->GetParamOffset(fn, name) : -1;
        if (off >= 0 && off + static_cast<int>(sizeof(T)) <= static_cast<int>(sizeof buf)) memcpy(buf + off, &v, sizeof v);
        return *this;
    }
    template <class T>
    T Get(const char* name) const {
        T v{};
        int off = fn ? Api()->GetParamOffset(fn, name) : -1;
        if (off >= 0 && off + static_cast<int>(sizeof(T)) <= static_cast<int>(sizeof buf)) memcpy(&v, buf + off, sizeof v);
        return v;
    }
    Call& Run(PL_Object* obj) {
        if (fn && obj) Api()->CallFunction(obj, fn, buf);
        return *this;
    }
};

// ---- local player ----
namespace detail {
inline PL_Object*& Ctx() { static PL_Object* p = nullptr; return p; }
inline int32_t& CtxIndex() { static int32_t i = -1; return i; }
inline DWORD& NextSearch() { static DWORD t = 0; return t; }
inline PL_Object* PcClass() {
    return Fn("/Game/Blueprints/Main_Character/BP_Main_Character_PC.BP_Main_Character_PC_C");
}
inline bool CtxValid() {
    PL_Object* c = Ctx();
    return c && CtxIndex() >= 0 && Api()->ObjectAt(CtxIndex()) == c && Api()->GetClass(c) == PcClass();
}
}  // namespace detail

// The local PlayerController (null before the game world exists). Cheap after the first find.
inline PL_Object* LocalController() {
    using namespace detail;
    PL_Object* pcClass = PcClass();
    PL_Object* statics = Fn("/Script/Engine.Default__GameplayStatics");
    PL_Object* getPC = Fn("/Script/Engine.GameplayStatics:GetPlayerController");
    if (!pcClass || !statics || !getPC) return nullptr;
    if (!CtxValid()) {
        Ctx() = nullptr;
        if (GetTickCount() < NextSearch()) return nullptr;
        NextSearch() = GetTickCount() + 1000;
        const int32_t n = Api()->ObjectCount();
        for (int32_t i = 0; i < n && !Ctx(); ++i) {
            PL_Object* o = Api()->ObjectAt(i);
            if (!o || Api()->GetClass(o) != pcClass) continue;
            char name[64];
            Api()->GetName(o, name, sizeof name);
            if (strncmp(name, "Default__", 9) == 0) continue;
            Ctx() = o;
            CtxIndex() = i;
        }
        if (!Ctx()) return nullptr;
    }
    Call c(getPC);
    c.Set<PL_Object*>("WorldContextObject", Ctx()).Set<int32_t>("PlayerIndex", 0).Run(statics);
    PL_Object* pc = c.Get<PL_Object*>("ReturnValue");
    if (pc && pc != Ctx() && Api()->GetClass(pc) == pcClass) {
        Ctx() = pc;
        CtxIndex() = IndexOf(pc);
    }
    return pc;
}

// The local player's character (Main_Character_BP_C), or null in menus / while loading.
inline PL_Object* LocalCharacter() {
    PL_Object* pc = LocalController();
    if (!pc) return nullptr;
    Call c(Fn("/Script/Engine.Controller:K2_GetPawn"));
    return c.Run(pc).Get<PL_Object*>("ReturnValue");
}

// ---- input (Win32), only while the game window is in front ----
inline bool GameFocused() {
    HWND fg = GetForegroundWindow();
    if (!fg || fg == GetConsoleWindow()) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}

inline bool KeyHeld(int vk) { return vk > 0 && vk < 256 && GameFocused() && (GetAsyncKeyState(vk) & 0x8000) != 0; }

// True once per key press. Call it every tick for each key you use.
inline bool KeyPressed(int vk) {
    static bool down[256] = {};
    if (vk <= 0 || vk > 255) return false;
    bool now = KeyHeld(vk);
    bool edge = now && !down[vk];
    down[vk] = now;
    return edge;
}

// ---- ini ----
inline int IniKey(const std::string& ini, const char* section, const char* key, int def) {
    char buf[64];
    GetPrivateProfileStringA(section, key, "", buf, sizeof buf, ini.c_str());
    return buf[0] ? static_cast<int>(strtol(buf, nullptr, 0)) : def;
}
inline float IniFloat(const std::string& ini, const char* section, const char* key, float def) {
    char buf[64];
    GetPrivateProfileStringA(section, key, "", buf, sizeof buf, ini.c_str());
    return buf[0] ? static_cast<float>(atof(buf)) : def;
}

// ---- log / chat with a mod name prefix ----
inline void Logf(const char* mod, const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    Api()->Log(mod, buf);
}

}  // namespace pl
