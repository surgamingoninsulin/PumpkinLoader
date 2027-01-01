#include "datatable.h"

#include <windows.h>

#include <cstring>

#include "log.h"
#include "reflect.h"

namespace pl::datatable {
namespace {
using ue::FName;
using ue::UObject;

// UE 4.10 layouts (x64 shipping). UDataTable: RowStruct at +0x28, RowMap (TMap<FName, uint8*>) at +0x30.
constexpr int kRowStruct = 0x28;
constexpr int kRowMap = 0x30;
constexpr int kStructMinAlign = 0x44;  // UStruct::MinAlignment (next to PropertiesSize at 0x40)

// TSet<TPair<FName, uint8*>> = TSparseArray + hash.
struct SetElement {       // TSetElement<TPair<FName, uint8*>>, also the free-list link
    FName Key;            // +0x00 (free slot: PrevFreeIndex, NextFreeIndex)
    uint8_t* Value;       // +0x08
    int32_t HashNextId;   // +0x10
    int32_t HashIndex;    // +0x14
};
static_assert(sizeof(SetElement) == 24);

struct RowMapRaw {
    SetElement* Data;       // +0x00 TArray<FElementOrFreeListLink>
    int32_t Num, Max;       // +0x08
    uint32_t InlineBits[4]; // +0x10 TBitArray<TInlineAllocator<4>>
    uint32_t* HeapBits;     // +0x20
    int32_t NumBits, MaxBits;  // +0x28
    int32_t FirstFreeIndex;    // +0x30
    int32_t NumFreeIndices;    // +0x34
    int32_t InlineHash[2];     // +0x38 TInlineAllocator<1> (one id + padding)
    int32_t* HeapHash;         // +0x40
    int32_t HashSize;          // +0x48
};
static_assert(offsetof(RowMapRaw, HashSize) == 0x48);

bool Readable(const void* p, size_t n) {
    if (!p) return false;
    MEMORY_BASIC_INFORMATION mbi;
    if (!VirtualQuery(p, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT) return false;
    if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
    return static_cast<const uint8_t*>(p) + n <= static_cast<const uint8_t*>(mbi.BaseAddress) + mbi.RegionSize;
}

void* Realloc(void* p, size_t size) {
    using Fn = void*(__fastcall*)(void*, size_t, uint32_t);
    return reinterpret_cast<Fn>(ue::g.Realloc)(p, size, 0);
}

uint32_t* Bits(RowMapRaw* m) { return m->HeapBits ? m->HeapBits : m->InlineBits; }
int32_t* Hash(RowMapRaw* m) { return m->HeapHash ? m->HeapHash : m->InlineHash; }
bool Allocated(RowMapRaw* m, int i) { return (Bits(m)[i >> 5] >> (i & 31)) & 1; }
uint32_t HashOf(FName n) { return static_cast<uint32_t>(n.Index) + static_cast<uint32_t>(n.Number); }

FName MakeName(const std::string& s) {  // KismetStringLibrary::Conv_StringToName
    FName out{0, 0};
    static UObject* lib = ue::FindObjectByPath("/Script/Engine.Default__KismetStringLibrary");
    static UObject* fn = ue::FindObjectByPath("/Script/Engine.KismetStringLibrary:Conv_StringToName");
    if (!lib || !fn) return out;
    std::wstring w(s.begin(), s.end());
    struct { const wchar_t* data; int32_t num, max; } str{w.c_str(), static_cast<int32_t>(w.size() + 1),
                                                          static_cast<int32_t>(w.size() + 1)};
    alignas(8) uint8_t params[64] = {};
    const int inOff = ue::ParamOffset(fn, "InString"), outOff = ue::ParamOffset(fn, "ReturnValue");
    if (inOff < 0 || outOff < 0) return out;
    memcpy(params + inOff, &str, sizeof str);
    ue::g.ProcessEvent(lib, fn, params);
    memcpy(&out, params + outOff, sizeof out);
    return out;
}

// Checks the map looks like what we expect: every used slot sits in the bucket its key hashes to.
bool Valid(RowMapRaw* m) {
    if (!Readable(m, sizeof *m) || m->Num < 0 || m->Max < m->Num || m->NumFreeIndices < 0 || m->NumFreeIndices > m->Num)
        return false;
    if (m->HashSize <= 0 || (m->HashSize & (m->HashSize - 1)) != 0) return false;
    if (m->NumBits != m->Num || m->MaxBits < m->NumBits) return false;
    if (m->Num && !Readable(m->Data, sizeof(SetElement) * m->Num)) return false;
    if (!Readable(Bits(m), (m->MaxBits + 7) / 8) || !Readable(Hash(m), 4 * m->HashSize)) return false;
    for (int i = 0, checked = 0; i < m->Num && checked < 64; ++i) {
        if (!Allocated(m, i)) continue;
        ++checked;
        if (m->Data[i].HashIndex != static_cast<int32_t>(HashOf(m->Data[i].Key) & (m->HashSize - 1))) return false;
    }
    return true;
}

SetElement* FindRow(RowMapRaw* m, FName key) {
    int32_t id = Hash(m)[HashOf(key) & (m->HashSize - 1)];
    for (int guard = 0; id >= 0 && id < m->Num && guard < 100000; ++guard) {
        SetElement& e = m->Data[id];
        if (e.Key.Index == key.Index && e.Key.Number == key.Number) return &e;
        id = e.HashNextId;
    }
    return nullptr;
}

// Makes room for one more bit in the allocation flags.
bool GrowBits(RowMapRaw* m) {
    const int needWords = (m->NumBits + 1 + 31) / 32;
    if (needWords * 32 <= m->MaxBits) return true;
    const int newWords = needWords * 2 < 4 ? 4 : needWords * 2;
    if (!m->HeapBits && newWords <= 4) {
        m->MaxBits = 128;
        return true;
    }
    const int oldWords = m->MaxBits / 32;
    uint32_t* heap = static_cast<uint32_t*>(Realloc(m->HeapBits, newWords * 4));
    if (!heap) return false;
    if (!m->HeapBits) memcpy(heap, m->InlineBits, sizeof m->InlineBits);  // moving off the inline words
    const int keep = m->HeapBits ? oldWords : 4;
    memset(heap + keep, 0, (newWords - keep) * 4);
    m->HeapBits = heap;
    m->MaxBits = newWords * 32;
    return true;
}
}  // namespace

void* AddRow(UObject* table, const std::string& rowName) {
    if (!table || rowName.empty() || !ue::g.Realloc) return nullptr;
    if (ue::ClassName(table) != "DataTable") {
        Log("AddDataTableRow: %s is not a DataTable", ue::ObjectName(table).c_str());
        return nullptr;
    }
    auto* base = reinterpret_cast<uint8_t*>(table);
    UObject* rowStruct = *reinterpret_cast<UObject**>(base + kRowStruct);
    auto* m = reinterpret_cast<RowMapRaw*>(base + kRowMap);
    if (!Readable(rowStruct, 0x48) || !Valid(m)) {
        Log("AddDataTableRow: %s has an unexpected layout, row not added", ue::ObjectName(table).c_str());
        return nullptr;
    }
    const FName key = MakeName(rowName);
    if (key.Index == 0) return nullptr;
    if (SetElement* e = FindRow(m, key)) return e->Value;

    const int32_t size = ue::Read<int32_t>(rowStruct, ue::off::StructPropsSize);
    const int32_t align = ue::Read<int32_t>(rowStruct, kStructMinAlign);
    if (size <= 0 || size > 1 << 20) return nullptr;
    using Fn = void*(__fastcall*)(void*, size_t, uint32_t);
    auto* row = static_cast<uint8_t*>(reinterpret_cast<Fn>(ue::g.Realloc)(nullptr, size, align > 0 && align <= 64 ? align : 0));
    if (!row) return nullptr;
    memset(row, 0, size);

    int32_t index;
    if (m->NumFreeIndices > 0) {  // reuse a free slot (its Key holds Prev/NextFreeIndex)
        index = m->FirstFreeIndex;
        m->FirstFreeIndex = m->Data[index].Key.Number;
        if (--m->NumFreeIndices) m->Data[m->FirstFreeIndex].Key.Index = -1;
    } else {
        if (m->Num == m->Max) {
            const int32_t newMax = m->Max + m->Max / 4 + 16;
            auto* data = static_cast<SetElement*>(Realloc(m->Data, sizeof(SetElement) * newMax));
            if (!data) return nullptr;
            m->Data = data;
            m->Max = newMax;
        }
        if (!GrowBits(m)) return nullptr;
        index = m->Num++;
        ++m->NumBits;
    }
    Bits(m)[index >> 5] |= 1u << (index & 31);
    SetElement& e = m->Data[index];
    e.Key = key;
    e.Value = row;
    e.HashIndex = static_cast<int32_t>(HashOf(key) & (m->HashSize - 1));
    e.HashNextId = Hash(m)[e.HashIndex];
    Hash(m)[e.HashIndex] = index;
    Log("AddDataTableRow: %s + %s (%d bytes)", ue::ObjectName(table).c_str(), rowName.c_str(), size);
    return row;
}

void* ArrayAdd(void* tarray, int elementSize, int count) {
    struct Arr { uint8_t* Data; int32_t Num, Max; };
    auto* a = static_cast<Arr*>(tarray);
    if (!a || elementSize <= 0 || count <= 0 || !ue::g.Realloc || a->Num < 0 || a->Max < a->Num) return nullptr;
    if (a->Num + count > a->Max) {
        const int32_t newMax = a->Num + count + (a->Num + count) / 4 + 4;
        auto* data = static_cast<uint8_t*>(Realloc(a->Data, static_cast<size_t>(newMax) * elementSize));
        if (!data) return nullptr;
        a->Data = data;
        a->Max = newMax;
    }
    uint8_t* first = a->Data + static_cast<size_t>(a->Num) * elementSize;
    memset(first, 0, static_cast<size_t>(count) * elementSize);
    a->Num += count;
    return first;
}

bool WriteFString(void* fstring, const std::string& utf8) {
    if (!fstring || !ue::g.Realloc) return false;
    auto* s = static_cast<ue::FString*>(fstring);
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, nullptr, 0);  // includes the terminator
    if (n <= 0) return false;
    if (n == 1) {  // empty string: no allocation
        if (s->Data) Realloc(s->Data, 0);
        s->Data = nullptr;
        s->Num = s->Max = 0;
        return true;
    }
    auto* data = static_cast<wchar_t*>(Realloc(s->Data, n * sizeof(wchar_t)));
    if (!data) return false;
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, data, n);
    s->Data = data;
    s->Num = s->Max = n;
    return true;
}
}  // namespace pl::datatable
