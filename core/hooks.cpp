#include "hooks.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "MinHook.h"
#include "engine.h"
#include "log.h"
#include "reflect.h"
#include "footsteps.h"
#include "texture.h"

namespace pl::hooks {
namespace {
using ue::UObject;

struct Callback {
    PL_HookFn pre;
    PL_HookFn post;
    void* user;
};

using NativeFn = void(__fastcall*)(UObject* self, void* stack, void* result);

struct FunctionHook {
    std::string path;
    UObject* function = nullptr;
    NativeFn original = nullptr;  // only for swapped (native) functions
    uint8_t* stub = nullptr;
    std::vector<Callback> callbacks;  // game thread only
    bool warnedNoLocals = false;
};

// One bit per object index (GUObjectArray holds at most 512 chunks x 16384 objects).
constexpr int32_t kMaxObjects = 512 * 16384;
class Bitset {
public:
    void Init() { words_ = std::make_unique<std::atomic<uint64_t>[]>(kMaxObjects / 64); }
    bool Test(int32_t i) const {
        return words_ && i >= 0 && i < kMaxObjects &&
               (words_[i >> 6].load(std::memory_order_relaxed) >> (i & 63)) & 1;
    }
    // Returns true if the bit was newly set.
    bool Set(int32_t i) {
        if (!words_ || i < 0 || i >= kMaxObjects) return false;
        const uint64_t m = 1ull << (i & 63);
        return !(words_[i >> 6].fetch_or(m, std::memory_order_relaxed) & m);
    }

private:
    std::unique_ptr<std::atomic<uint64_t>[]> words_;
};

// Read lock-free from the hot path; replaced wholesale (copy-on-write) on the game thread.
std::atomic<std::shared_ptr<const std::vector<Callback>>> g_peHooks{std::make_shared<const std::vector<Callback>>()};
std::vector<std::unique_ptr<FunctionHook>> g_funcHooks;  // owned; game thread only
std::vector<std::pair<PL_TickFn, void*>> g_ticks;          // game thread only

// Blueprint (script) function hooks, found through the ProcessInternal detour.
constexpr int kMaxScriptHooks = 4096;
std::atomic<FunctionHook*> g_scriptHooks[kMaxScriptHooks];
std::atomic<int> g_scriptHookCount{0};
Bitset g_hookedBits;

// Function tracer (PumpkinLoader.ini [Debug] TraceFunctions=...).
std::string g_traceFilter;  // lower case; empty = off. Set once before hooks go live.
Bitset g_traceSeen;

std::mutex g_pendingMutex;
std::vector<std::function<void()>> g_pending;  // queued from any thread, run on game thread

ue::ProcessEventFn g_originalPE = nullptr;
NativeFn g_originalPI = nullptr;  // UObject::ProcessInternal (runs every Blueprint function)
std::atomic<DWORD> g_gameThread{0};
ULONGLONG g_lastTick = 0;
thread_local bool t_inTick = false;

std::string Lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

void Trace(UObject* self, UObject* function, const char* how) {
    if (g_traceFilter.empty() || !function) return;
    if (!g_traceSeen.Set(function->InternalIndex)) return;  // first call of each function only
    const std::string path = ue::PathName(function);
    if (Lower(path).find(g_traceFilter) == std::string::npos) return;
    Log("[trace] %s  (%s, on %s)", path.c_str(), how, self ? ue::PathName(self).c_str() : "null");
}

// The frame of the hook callback that runs right now (nested hooks restore the outer one).
thread_local uint8_t* t_hookFrame = nullptr;
constexpr int kFrameOutParms = 0x78;  // FFrame::OutParms (FOutParmRec: Property, PropAddr, Next)

struct FrameScope {
    uint8_t* saved;
    explicit FrameScope(uint8_t* f) : saved(t_hookFrame) { t_hookFrame = f; }
    ~FrameScope() { t_hookFrame = saved; }
};

void RunHook(FunctionHook* hook, UObject* self, uint8_t* stack, void* result, NativeFn original) {
    void* params = nullptr;
    if (ue::Read<UObject*>(stack, ue::off::FrameNode) == hook->function) {
        params = ue::Read<void*>(stack, ue::off::FrameLocals);
    } else if (!hook->warnedNoLocals) {
        hook->warnedNoLocals = true;
        Log("Hook %s: parameters unavailable for this call path (hook still runs).", hook->path.c_str());
    }
    FrameScope scope(params ? stack : nullptr);
    bool skip = false;
    // Index loops: a callback may add callbacks to this same hook (vector can grow).
    for (size_t i = 0; i < hook->callbacks.size(); ++i)
        if (const Callback c = hook->callbacks[i]; c.pre && c.pre(c.user, reinterpret_cast<PL_Object*>(self), reinterpret_cast<PL_Object*>(hook->function), params))
            skip = true;
    if (!skip) original(self, stack, result);
    for (size_t i = 0; i < hook->callbacks.size(); ++i)
        if (const Callback c = hook->callbacks[i]; c.post) c.post(c.user, reinterpret_cast<PL_Object*>(self), reinterpret_cast<PL_Object*>(hook->function), params);
}

// Native functions: their Func pointer is swapped for a per-hook stub that lands here.
void __fastcall CommonThunk(UObject* self, uint8_t* stack, void* result, FunctionHook* hook) {
    RunHook(hook, self, stack, result, hook->original);
}

FunctionHook* FindScriptHook(UObject* fn) {
    if (!fn || !g_hookedBits.Test(fn->InternalIndex)) return nullptr;
    const int n = g_scriptHookCount.load(std::memory_order_acquire);
    for (int i = 0; i < n; ++i) {
        FunctionHook* h = g_scriptHooks[i].load(std::memory_order_relaxed);
        if (h && h->function == fn) return h;
    }
    return nullptr;
}

// Blueprint functions run through ProcessInternal, whichever way they were called
// (ProcessEvent, Blueprint-to-Blueprint calls, RPCs), so script hooks live here. Blueprint
// events called through ProcessEvent are the exception: see ProcessEventDetour.
void __fastcall ProcessInternalDetour(UObject* self, uint8_t* stack, void* result) {
    UObject* fn = ue::Read<UObject*>(stack, ue::off::FrameNode);
    if (fn) {
        if (!g_traceFilter.empty()) Trace(self, fn, "script");
        if (FunctionHook* h = FindScriptHook(fn)) return RunHook(h, self, stack, result, g_originalPI);
    }
    g_originalPI(self, stack, result);
}

uint8_t* MakeStub(FunctionHook* hook, void* common) {
    // mov r9, hook ; mov rax, common ; jmp rax   -> common(self, stack, result, hook)
    auto* p = static_cast<uint8_t*>(VirtualAlloc(nullptr, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!p) return nullptr;
    p[0] = 0x49; p[1] = 0xB9; memcpy(p + 2, &hook, 8);
    p[10] = 0x48; p[11] = 0xB8; memcpy(p + 12, &common, 8);
    p[20] = 0xFF; p[21] = 0xE0;
    FlushInstructionCache(GetCurrentProcess(), p, 32);
    return p;
}

bool InExe(void* p) {
    MEMORY_BASIC_INFORMATION mbi{};
    return p && VirtualQuery(p, &mbi, sizeof mbi) &&
           mbi.AllocationBase == static_cast<void*>(GetModuleHandleW(nullptr));
}

// Hooks UObject::ProcessInternal once. `pi` is the Func pointer of any Blueprint function.
bool EnsureProcessInternal(void* pi, const char* source) {
    if (g_originalPI) return true;
    static bool failed = false;
    if (failed || !InExe(pi)) return false;
    NativeFn original = nullptr;
    if (MH_CreateHook(pi, reinterpret_cast<void*>(&ProcessInternalDetour), reinterpret_cast<void**>(&original)) != MH_OK) {
        failed = true;
        Log("WARNING: could not hook ProcessInternal; Blueprint hooks fall back to pointer swap (may miss calls).");
        return false;
    }
    g_originalPI = original;  // must be set before the hook goes live
    if (MH_EnableHook(pi) != MH_OK) {
        failed = true;
        g_originalPI = nullptr;
        Log("WARNING: could not enable the ProcessInternal hook.");
        return false;
    }
    Log("ProcessInternal hooked at exe+0x%llX (from %s); Blueprint function hooks enabled",
        static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(pi) - reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr))), source);
    return true;
}

void TryAttachFunctionHooks() {
    for (auto& h : g_funcHooks) {
        if (h->function) continue;
        UObject* fn = ue::FindObjectByPath(h->path);
        if (!fn || ue::ClassName(fn) != "Function") continue;
        const uint32_t flags = ue::Read<uint32_t>(fn, ue::off::FunctionFlags);
        if (!(flags & ue::FUNC_Native) &&
            EnsureProcessInternal(ue::Read<void*>(fn, ue::off::FunctionFunc), h->path.c_str())) {
            const int slot = g_scriptHookCount.load();
            if (slot >= kMaxScriptHooks) continue;
            h->function = fn;
            g_scriptHooks[slot].store(h.get(), std::memory_order_relaxed);
            g_scriptHookCount.store(slot + 1, std::memory_order_release);
            g_hookedBits.Set(fn->InternalIndex);
            Log("Hook attached: %s (Blueprint function)", h->path.c_str());
            continue;
        }
        h->stub = MakeStub(h.get(), reinterpret_cast<void*>(&CommonThunk));
        if (!h->stub) continue;
        auto** slot = reinterpret_cast<NativeFn*>(reinterpret_cast<uint8_t*>(fn) + ue::off::FunctionFunc);
        h->original = *slot;
        h->function = fn;
        *slot = reinterpret_cast<NativeFn>(h->stub);  // pointer-sized write: atomic on x64
        Log("Hook attached: %s (%s, pointer swap)", h->path.c_str(), (flags & ue::FUNC_Native) ? "native function" : "Blueprint function");
    }
}

void GameThreadTick() {
    ULONGLONG now = GetTickCount64();
    if (now - g_lastTick < 16) return;
    float dt = g_lastTick ? (now - g_lastTick) / 1000.0f : 0.0f;
    g_lastTick = now;
    t_inTick = true;
    std::vector<std::function<void()>> work;
    {
        std::lock_guard lock(g_pendingMutex);
        work.swap(g_pending);
    }
    for (auto& w : work) w();
    static ULONGLONG lastAttach = 0;
    if (now - lastAttach >= 500) {  // pending hooks: Blueprints may load later (menus, levels)
        lastAttach = now;
        TryAttachFunctionHooks();
    }
    texture::Tick();
    footsteps::Tick();
    for (auto& [fn, user] : g_ticks) fn(user, dt);
    t_inTick = false;
}

void __fastcall ProcessEventDetour(UObject* self, UObject* function, void* params) {
    if (!g_gameThread.load(std::memory_order_relaxed)) g_gameThread = GetCurrentThreadId();
    if (!t_inTick && GetCurrentThreadId() == g_gameThread.load(std::memory_order_relaxed)) GameThreadTick();
    if (!g_traceFilter.empty()) Trace(self, function, "event");

    auto hooks = g_peHooks.load(std::memory_order_acquire);
    bool skip = false;
    for (const Callback& c : *hooks)
        if (c.pre && c.pre(c.user, reinterpret_cast<PL_Object*>(self), reinterpret_cast<PL_Object*>(function), params))
            skip = true;

    // A Blueprint event (an Interact, an OnClicked...) has an EventGraphFunction, and ProcessEvent
    // jumps straight into that ubergraph, so ProcessInternal never sees the event itself. Its
    // script hooks run here instead, with the ProcessEvent parameters.
    FunctionHook* event = nullptr;
    if (function && ue::Read<void*>(function, ue::off::FunctionEventGraph)) event = FindScriptHook(function);
    if (event && !skip) {
        FrameScope scope(nullptr);
        for (size_t i = 0; i < event->callbacks.size(); ++i)
            if (const Callback c = event->callbacks[i]; c.pre && c.pre(c.user, reinterpret_cast<PL_Object*>(self), reinterpret_cast<PL_Object*>(function), params))
                skip = true;
    }
    if (!skip) g_originalPE(self, function, params);
    if (event && !skip) {
        FrameScope scope(nullptr);
        for (size_t i = 0; i < event->callbacks.size(); ++i)
            if (const Callback c = event->callbacks[i]; c.post) c.post(c.user, reinterpret_cast<PL_Object*>(self), reinterpret_cast<PL_Object*>(function), params);
    }
    for (const Callback& c : *hooks)
        if (c.post) c.post(c.user, reinterpret_cast<PL_Object*>(self), reinterpret_cast<PL_Object*>(function), params);
}

// UFunction::Func of every non-native function is UObject::ProcessInternal (the UFunction
// constructor default). Delegate signatures exist from startup, so a majority vote over all
// non-native functions finds it without a byte signature.
void* FindProcessInternal() {
    UObject* functionClass = nullptr;
    std::unordered_map<void*, int> votes;
    const int32_t n = ue::ObjectCount();
    for (int32_t i = 0; i < n; ++i) {
        UObject* o = ue::ObjectAt(i);
        if (!o || !o->Class) continue;
        if (!functionClass) {
            if (ue::ClassName(o) != "Function") continue;
            functionClass = o->Class;
        }
        if (o->Class != functionClass) continue;
        if (ue::Read<uint32_t>(o, ue::off::FunctionFlags) & ue::FUNC_Native) continue;
        if (void* f = ue::Read<void*>(o, ue::off::FunctionFunc)) ++votes[f];
    }
    void* best = nullptr;
    int bestVotes = 0, total = 0;
    for (auto& [f, v] : votes) {
        total += v;
        if (v > bestVotes) best = f, bestVotes = v;
    }
    if (!best || bestVotes * 2 < total) return nullptr;
    return best;
}
}  // namespace

void SetTraceFilter(const std::string& filter) {
    g_traceFilter = Lower(filter);
    if (!g_traceFilter.empty()) {
        g_traceSeen.Init();
        Log("Function trace on: logging the first call of every function whose path contains \"%s\"", filter.c_str());
    }
}

bool Install() {
    g_hookedBits.Init();
    if (MH_Initialize() != MH_OK) {
        Log("ERROR: MinHook init failed");
        return false;
    }
    void* target = reinterpret_cast<void*>(ue::g.ProcessEvent);
    if (MH_CreateHook(target, reinterpret_cast<void*>(&ProcessEventDetour), reinterpret_cast<void**>(&g_originalPE)) != MH_OK ||
        MH_EnableHook(target) != MH_OK) {
        Log("ERROR: could not hook ProcessEvent");
        return false;
    }
    Log("ProcessEvent hooked");

    if (void* pi = FindProcessInternal()) EnsureProcessInternal(pi, "startup scan");
    else Log("ProcessInternal: no Blueprint functions loaded yet; it is hooked when the first Blueprint hook attaches.");
    return true;
}

void RunOnGameThread(std::function<void()> fn) {
    std::lock_guard lock(g_pendingMutex);
    g_pending.push_back(std::move(fn));
}

bool OnGameThread() { return GetCurrentThreadId() == g_gameThread.load(); }

int AddProcessEventHook(PL_HookFn pre, PL_HookFn post, void* user) {
    auto cur = g_peHooks.load();
    auto next = std::make_shared<std::vector<Callback>>(*cur);
    next->push_back({pre, post, user});
    g_peHooks.store(std::shared_ptr<const std::vector<Callback>>(std::move(next)), std::memory_order_release);
    return 0;
}

void* HookParam(const char* name) {
    uint8_t* frame = t_hookFrame;
    if (!frame || !name) return nullptr;
    UObject* fn = ue::Read<UObject*>(frame, ue::off::FrameNode);
    ue::PropInfo pi;
    if (!fn || !ue::FindProperty(fn, name, pi)) return nullptr;
    struct OutRec { UObject* prop; uint8_t* addr; OutRec* next; };
    int guard = 0;
    for (auto* r = ue::Read<OutRec*>(frame, kFrameOutParms); r && guard < 64; r = r->next, ++guard)
        if (r->prop == pi.prop) return r->addr;
    uint8_t* locals = ue::Read<uint8_t*>(frame, ue::off::FrameLocals);
    return locals ? locals + pi.offset : nullptr;
}

int AddFunctionHook(const std::string& path, PL_HookFn pre, PL_HookFn post, void* user) {
    if (!OnGameThread()) return -1;
    for (auto& h : g_funcHooks) {
        if (h->path == path) {
            h->callbacks.push_back({pre, post, user});
            return 0;
        }
    }
    auto h = std::make_unique<FunctionHook>();
    h->path = path;
    h->callbacks.push_back({pre, post, user});
    g_funcHooks.push_back(std::move(h));
    TryAttachFunctionHooks();
    return 0;
}

int AddTick(PL_TickFn fn, void* user) {
    if (!OnGameThread()) return -1;
    g_ticks.emplace_back(fn, user);
    return 0;
}
}  // namespace pl::hooks
