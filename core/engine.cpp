#include "engine.h"

#include <windows.h>

#include "log.h"
#include "scan.h"

namespace pl::ue {
Engine g;

namespace {
struct Sig {
    const char* name;
    const char* pattern;
};
// Signatures generated from this exe; each matches exactly once in .text.
constexpr Sig kProcessEvent{"ProcessEvent", "40 55 56 57 41 54 41 55 41 56 41 57 48 81 EC F0 00 00 00"};
constexpr Sig kStaticFindObject{"StaticFindObject", "48 8B C4 57 48 83 EC 60 80 3D ?? ?? ?? ?? 00"};
constexpr Sig kStaticConstructObject{"StaticConstructObject_Internal",
                                     "4C 89 44 24 18 55 53 56 57 41 56 48 8D AC 24 60 FF FF FF"};
constexpr Sig kStaticLoadObject{"StaticLoadObject", "40 55 56 41 54 41 56 41 57 48 8D AC 24 60 FE FF FF"};
constexpr Sig kFNameToString{"FName::ToString", "40 53 48 83 EC 20 33 C0 48 8B DA 48 89 02 48 89 42 08"};
// UActorComponent::RegisterComponent (reads the owner at +0xA8, then RegisterComponentWithWorld).
constexpr Sig kRegisterComponent{"RegisterComponent",
                                 "48 89 5C 24 08 57 48 83 EC 20 48 8B 99 A8 00 00 00 48 8B F9 48 85 DB 74 28"};
// FMemory::Realloc(void*, SIZE_T, uint32 alignment): GMalloc->Realloc.
constexpr Sig kRealloc{"FMemory::Realloc",
                       "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B F1 41 8B D8 48 8B 0D ?? ?? ?? ?? 48 8B FA 48 85 C9 75 0C E8"};
constexpr Sig kGetNames{"FName::GetNames", "48 83 EC 28 48 8B 05 ?? ?? ?? ?? 48 85 C0 75 50 B9 08 04 00 00"};

uint8_t* Find(const Section& text, const Sig& s) {
    int count = 0;
    uint8_t* p = ScanUnique(text, s.pattern, &count);
    auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    if (p)
        Log("  found %-32s at exe+0x%llX", s.name, static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(p) - base));
    else
        Log("  MISSING %-30s (%d matches)", s.name, count);
    return p;
}

bool Readable(const void* p, size_t n) {
    if (!p) return false;
    MEMORY_BASIC_INFORMATION mbi;
    if (!VirtualQuery(p, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT) return false;
    if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
    auto end = static_cast<const uint8_t*>(mbi.BaseAddress) + mbi.RegionSize;
    return static_cast<const uint8_t*>(p) + n <= end;
}

FNameTable* Names() {
    // The global is checked once; after that only its value is read (it never moves).
    static bool checked = false;
    if (!checked) {
        if (!g.NameTablePtr || !Readable(g.NameTablePtr, 8)) return nullptr;
        checked = true;
    }
    return *g.NameTablePtr;
}

std::string ReadName(int32_t index) {
    FNameTable* t = Names();
    if (!t || index < 0 || index >= t->NumElements) return {};
    // The name table was validated at startup and entries are never freed, so plain null
    // checks are enough (a VirtualQuery per character made name lookups ~1000x slower).
    uint8_t** chunk = t->Chunks[index >> 14];
    if (!chunk) return {};
    uint8_t* e = chunk[index & 0x3FFF];
    if (!e) return {};
    const bool wide = (*reinterpret_cast<int32_t*>(e) & 1) != 0;
    std::string out;
    if (wide) {
        auto* w = reinterpret_cast<const wchar_t*>(e + 0x10);
        for (int i = 0; i < 1024 && w[i]; ++i) out.push_back(w[i] < 128 ? static_cast<char>(w[i]) : '?');
    } else {
        auto* a = reinterpret_cast<const char*>(e + 0x10);
        for (int i = 0; i < 1024 && a[i]; ++i) out.push_back(a[i]);
    }
    return out;
}

// Checks that a candidate address is the 4.10 FUObjectArray (object 0 = /Script/CoreUObject package).
bool LooksLikeObjectArray(FUObjectArray* a) {
    if (!Readable(a, sizeof(FUObjectArray))) return false;
    if (a->NumElements < 1000 || a->NumElements > 8 * 1024 * 1024) return false;
    if (a->NumChunks < 1 || a->NumChunks > 512) return false;
    UObject** c0 = a->Chunks[0];
    if (!Readable(c0, 8 * 4)) return false;
    for (int i = 0; i < 4; ++i) {
        UObject* o = c0[i];
        if (!Readable(o, sizeof(UObject)) || o->InternalIndex != i) return false;
    }
    return ReadName(c0[0]->Name.Index) == "/Script/CoreUObject" && ReadName(c0[1]->Name.Index) == "Object";
}
}  // namespace

bool Resolve() {
    Section text = GetSection(".text");
    if (!text.begin) {
        Log("ERROR: .text section not found");
        return false;
    }
    Log("Scanning signatures:");
    uint8_t* pe = Find(text, kProcessEvent);
    uint8_t* sfo = Find(text, kStaticFindObject);
    uint8_t* sco = Find(text, kStaticConstructObject);
    uint8_t* slo = Find(text, kStaticLoadObject);
    uint8_t* tos = Find(text, kFNameToString);
    uint8_t* gn = Find(text, kGetNames);
    g.ProcessEvent = reinterpret_cast<ProcessEventFn>(pe);
    g.StaticFindObject = reinterpret_cast<StaticFindObjectFn>(sfo);
    g.StaticConstructObject = sco;
    g.StaticLoadObject = slo;
    g.FNameToString = tos;
    g.RegisterComponent = Find(text, kRegisterComponent);  // optional: only API v5 needs it
    g.Realloc = Find(text, kRealloc);                      // optional: only API v6 needs it
    if (gn) g.NameTablePtr = reinterpret_cast<FNameTable**>(RipTarget(gn + 4, 3, 7));
    return pe && sfo && sco && slo && tos && gn;
}

bool WaitForObjects(int timeoutMs) {
    Section data = GetSection(".data");
    for (int waited = 0; waited <= timeoutMs; waited += 250) {
        if (Names()) {
            // The chunk table is inline in the global, so scan .data for a struct whose
            // first object is /Script/CoreUObject.
            for (size_t off = 0; off + sizeof(FUObjectArray) <= data.size; off += 8) {
                auto* cand = reinterpret_cast<FUObjectArray*>(data.begin + off);
                if (cand->ObjFirstGCIndex == 0 && LooksLikeObjectArray(cand)) {
                    g.Objects = cand;
                    auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
                    Log("  found %-32s at exe+0x%llX (%d objects)", "GUObjectArray",
                        static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(cand) - base), cand->NumElements);
                    return true;
                }
            }
        }
        Sleep(250);
    }
    return false;
}

std::string NameToString(FName n) {
    std::string s = ReadName(n.Index);
    if (!s.empty() && n.Number > 0) s += "_" + std::to_string(n.Number - 1);
    return s;
}

std::string ObjectName(const UObject* o) {
    return Readable(o, sizeof(UObject)) ? NameToString(o->Name) : std::string();
}

std::string ClassName(const UObject* o) {
    return Readable(o, sizeof(UObject)) ? ObjectName(o->Class) : std::string();
}

std::string PathName(const UObject* o) {
    if (!Readable(o, sizeof(UObject))) return {};
    // Unreal path rule: Package.Object, and ':' before a sub-object whose outer is not a package
    // but whose outer's outer is (Package.Object:SubObject).
    std::string path = ObjectName(o);
    const UObject* parent = o->Outer;
    for (int depth = 0; depth < 32 && Readable(parent, sizeof(UObject)); ++depth) {
        const bool parentIsTopLevelObject = Readable(parent->Outer, sizeof(UObject)) && parent->Outer->Outer == nullptr;
        path = ObjectName(parent) + (parentIsTopLevelObject ? ":" : ".") + path;
        parent = parent->Outer;
    }
    return path;
}

int32_t ObjectCount() { return g.Objects ? g.Objects->NumElements : 0; }

UObject* ObjectAt(int32_t index) {
    if (!g.Objects || index < 0 || index >= g.Objects->NumElements) return nullptr;
    // GUObjectArray was validated at startup; chunks are allocated as the array grows and
    // freed slots are set to null, so no per-object VirtualQuery is needed (it cost ~0.8 s
    // per full scan of ~265k objects).
    UObject** chunk = g.Objects->Chunks[index >> 14];
    return chunk ? chunk[index & 0x3FFF] : nullptr;
}
}  // namespace pl::ue
