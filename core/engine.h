#pragma once
// Engine access for Pumpkin Days (Unreal Engine 4.10.4, build 1.0.6).
// Every offset here was verified in the live game; see PumpkinLoader_Research\engine-map.md.
#include <cstdint>
#include <string>

namespace pl::ue {

struct FName {
    int32_t Index;
    int32_t Number;
};

// UObjectBase layout in 4.10 (size 0x28).
struct UObject {
    void** VTable;          // +0x00
    int32_t ObjectFlags;    // +0x08
    int32_t InternalIndex;  // +0x0C
    UObject* Class;         // +0x10
    FName Name;             // +0x18
    UObject* Outer;         // +0x20
};
static_assert(sizeof(UObject) == 0x28);

constexpr int kProcessEventVTableOffset = 0x190;

// FUObjectArray in 4.10: plain UObject* items in 16384-sized chunks, chunk table inline.
struct FUObjectArray {
    int32_t ObjFirstGCIndex;        // +0x00
    int32_t ObjLastNonGCIndex;      // +0x04
    int32_t OpenForDisregardForGC;  // +0x08
    int32_t Pad;                    // +0x0C
    UObject** Chunks[512];          // +0x10
    int32_t NumElements;            // +0x1010
    int32_t NumChunks;              // +0x1014
};
static_assert(offsetof(FUObjectArray, NumElements) == 0x1010);

// Name table: chunk pointers, 16384 entries per chunk; entry text at +0x10, bit 0 of +0x00 = wide.
struct FNameTable {
    uint8_t** Chunks[128];  // +0x000 (each chunk is an array of FNameEntry*)
    int32_t NumElements;    // +0x400
    int32_t NumChunks;      // +0x404
};

using ProcessEventFn = void(__fastcall*)(UObject* self, UObject* function, void* params);
using StaticFindObjectFn = UObject*(__fastcall*)(UObject* cls, UObject* outer, const wchar_t* name, bool exact);

struct Engine {
    FNameTable** NameTablePtr = nullptr;  // global that holds the name table pointer
    FUObjectArray* Objects = nullptr;
    ProcessEventFn ProcessEvent = nullptr;
    StaticFindObjectFn StaticFindObject = nullptr;
    void* StaticConstructObject = nullptr;  // StaticConstructObject_Internal
    void* RegisterComponent = nullptr;      // UActorComponent::RegisterComponent (optional)
    void* StaticLoadObject = nullptr;
    void* FNameToString = nullptr;
    void* Realloc = nullptr;                // FMemory::Realloc(ptr, size, alignment) (optional: API v6)
};

extern Engine g;

// Finds functions by signature. Returns false if any required piece is missing.
bool Resolve();
// Finds GUObjectArray once the engine has created its first objects. Returns false on timeout.
bool WaitForObjects(int timeoutMs);

// Safe readers (return empty / nullptr instead of crashing on bad memory).
std::string NameToString(FName n);
std::string ObjectName(const UObject* o);
std::string ClassName(const UObject* o);
std::string PathName(const UObject* o);  // e.g. /Game/Blueprints/Furniture/Bed.Bed_C
int32_t ObjectCount();
UObject* ObjectAt(int32_t index);
}  // namespace pl::ue
