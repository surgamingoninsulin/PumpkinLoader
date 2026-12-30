#include "api.h"

#include <cstring>
#include <string>

#include "chat.h"
#include "console.h"
#include "texture.h"
#include <windows.h>
#include "engine.h"
#include "hooks.h"
#include "log.h"
#include "reflect.h"

namespace pl {
namespace {
using ue::UObject;
UObject* U(PL_Object* o) { return reinterpret_cast<UObject*>(o); }
PL_Object* P(UObject* o) { return reinterpret_cast<PL_Object*>(o); }

int CopyOut(const std::string& s, char* buf, int len) {
    if (!buf || len <= 0) return 0;
    int n = static_cast<int>(s.size()) < len - 1 ? static_cast<int>(s.size()) : len - 1;
    memcpy(buf, s.data(), n);
    buf[n] = '\0';
    return n;
}

void ApiLog(const char* mod, const char* msg) { Log("[%s] %s", mod ? mod : "?", msg ? msg : ""); }
PL_Object* ApiFindObject(const char* path) {
    return (path && hooks::OnGameThread()) ? P(ue::FindObjectByPath(path)) : nullptr;
}
PL_Object* ApiGetClass(PL_Object* o) { return o ? P(U(o)->Class) : nullptr; }
int ApiGetName(PL_Object* o, char* b, int l) { return CopyOut(ue::ObjectName(U(o)), b, l); }
int ApiGetPathName(PL_Object* o, char* b, int l) { return CopyOut(ue::PathName(U(o)), b, l); }
int32_t ApiObjectCount() { return ue::ObjectCount(); }
PL_Object* ApiObjectAt(int32_t i) { return P(ue::ObjectAt(i)); }
PL_Object* ApiFindFunction(PL_Object* o, const char* n) { return n ? P(ue::FindFunction(U(o), n)) : nullptr; }
int ApiParamsSize(PL_Object* f) { return ue::ParamsSize(U(f)); }
int ApiParamOffset(PL_Object* f, const char* n) { return n ? ue::ParamOffset(U(f), n) : -1; }
void ApiCallFunction(PL_Object* o, PL_Object* f, void* params) {
    if (o && f && hooks::OnGameThread()) ue::g.ProcessEvent(U(o), U(f), params);
}
int ApiReadFString(const void* s, char* b, int l) {
    return CopyOut(ue::FStringToUtf8(static_cast<const ue::FString*>(s)), b, l);
}
int ApiHookFunction(const char* path, PL_HookFn pre, PL_HookFn post, void* user) {
    return path ? hooks::AddFunctionHook(path, pre, post, user) : -1;
}
int ApiHookProcessEvent(PL_HookFn pre, PL_HookFn post, void* user) { return hooks::AddProcessEventHook(pre, post, user); }
int ApiOnTick(PL_TickFn fn, void* user) { return fn ? hooks::AddTick(fn, user) : -1; }
int ApiGetPropertyInfo(PL_Object* o, const char* name, PL_PropertyInfo* out) {
    ue::PropInfo pi;
    if (!o || !name || !out || !ue::FindProperty(U(o), name, pi)) return -1;
    out->offset = pi.offset;
    out->elementSize = pi.elementSize;
    out->arrayDim = pi.arrayDim;
    out->boolMask = pi.boolMask;
    CopyOut(pi.type, out->type, sizeof out->type);
    out->property = P(pi.prop);
    return 0;
}
int ApiReadFName(const void* n, char* b, int l) {
    return n ? CopyOut(ue::NameToString(*static_cast<const ue::FName*>(n)), b, l) : 0;
}
void ApiChatPrint(const char* text) {
    if (text) chat::Print(text);
}

int ApiReplaceTexture(const char* mod, const char* target, const char* png) {
    if (!target || !png || !hooks::OnGameThread()) return -1;
    int n = MultiByteToWideChar(CP_UTF8, 0, png, -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, png, -1, w.data(), n);
    return texture::Replace(target, w, mod ? mod : "?") ? 0 : -1;
}
int ApiAddConsoleCommand(const char* mod, const char* name, const char* help, PL_CommandFn fn, void* user) {
    if (!name || !fn) return -1;
    return console::AddCommand(name, help ? help : "", mod ? mod : "?",
                               [fn, user](const std::string& args) { fn(user, args.c_str()); }) ? 0 : -1;
}

PL_Object* ApiLoadObject(const char* path) {
    if (!path || !hooks::OnGameThread()) return nullptr;
    if (UObject* o = ue::FindObjectByPath(path)) return P(o);
    if (!ue::g.StaticLoadObject) return nullptr;
    // UObject* StaticLoadObject(UClass*, UObject* outer, const TCHAR* name, const TCHAR* file,
    //                           uint32 loadFlags, UPackageMap* sandbox, bool allowReconciliation)
    using Fn = UObject*(__fastcall*)(UObject*, UObject*, const wchar_t*, const wchar_t*, uint32_t, void*, bool);
    static UObject* objectClass = ue::FindObjectByPath("/Script/CoreUObject.Object");
    if (!objectClass) objectClass = ue::FindObjectByPath("/Script/CoreUObject.Object");
    if (!objectClass) return nullptr;
    std::wstring w(path, path + strlen(path));
    constexpr uint32_t LOAD_NoWarn = 0x2, LOAD_Quiet = 0x2000;  // UE 4.10 ELoadFlags: missing assets log nothing
    UObject* o = reinterpret_cast<Fn>(ue::g.StaticLoadObject)(objectClass, nullptr, w.c_str(), nullptr,
                                                              LOAD_NoWarn | LOAD_Quiet, nullptr, true);
    Log("LoadObject %s -> %s", path, o ? "loaded" : "not found");
    return P(o);
}

const PL_API kApi = {
    sizeof(PL_API), PL_API_VERSION, ApiLog,
    ApiFindObject, ApiGetClass, ApiGetName, ApiGetPathName, ApiObjectCount, ApiObjectAt,
    ApiFindFunction, ApiParamsSize, ApiParamOffset, ApiCallFunction,
    ApiReadFString,
    ApiHookFunction, ApiHookProcessEvent, ApiOnTick,
    ApiGetPropertyInfo, ApiReadFName,
    ApiChatPrint,
    ApiReplaceTexture, ApiAddConsoleCommand,
    ApiLoadObject,
};
}  // namespace

const PL_API* GetApi() { return &kApi; }
}  // namespace pl
