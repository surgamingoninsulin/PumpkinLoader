#include "reflect.h"

#include <windows.h>

namespace pl::ue {
namespace {
bool Readable(const void* p, size_t n) {
    if (!p) return false;
    MEMORY_BASIC_INFORMATION mbi;
    if (!VirtualQuery(p, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT) return false;
    if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
    return static_cast<const uint8_t*>(p) + n <= static_cast<const uint8_t*>(mbi.BaseAddress) + mbi.RegionSize;
}

std::wstring Widen(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}
}  // namespace

bool IsClassObject(UObject* o) {
    std::string cls = ClassName(o);
    return cls == "Class" || cls == "BlueprintGeneratedClass" || cls == "WidgetBlueprintGeneratedClass" ||
           cls == "AnimBlueprintGeneratedClass";
}

UObject* FindFunction(UObject* objOrClass, const std::string& name) {
    if (!Readable(objOrClass, sizeof(UObject))) return nullptr;
    UObject* cls = IsClassObject(objOrClass) ? objOrClass : objOrClass->Class;
    for (int depth = 0; depth < 64 && Readable(cls, 0x48); ++depth) {
        UObject* child = Read<UObject*>(cls, off::StructChildren);
        for (int i = 0; i < 100000 && Readable(child, 0x30); ++i) {
            if (ClassName(child) == "Function" && ObjectName(child) == name) return child;
            child = Read<UObject*>(child, off::FieldNext);
        }
        cls = Read<UObject*>(cls, off::StructSuper);
    }
    return nullptr;
}

bool FindProperty(UObject* start, const std::string& name, PropInfo& out) {
    if (!Readable(start, sizeof(UObject))) return false;
    std::string sc = ClassName(start);
    const bool isStructLike = sc == "Function" || sc == "ScriptStruct" || sc == "UserDefinedStruct" || IsClassObject(start);
    UObject* st = isStructLike ? start : start->Class;
    for (int depth = 0; depth < 64 && Readable(st, 0x48); ++depth) {
        UObject* p = Read<UObject*>(st, off::StructChildren);
        for (int i = 0; i < 100000 && Readable(p, 0x74); ++i) {
            std::string type = ClassName(p);
            if (type.size() > 8 && type.compare(type.size() - 8, 8, "Property") == 0 && ObjectName(p) == name) {
                out.offset = Read<int32_t>(p, off::PropOffset);
                out.elementSize = Read<int32_t>(p, off::PropElementSize);
                out.arrayDim = Read<int32_t>(p, off::PropArrayDim);
                out.type = type;
                out.prop = p;
                out.boolMask = 0xFF;
                if (type == "BoolProperty") {
                    out.offset += Read<uint8_t>(p, off::BoolByteOffset);
                    out.boolMask = Read<uint8_t>(p, off::BoolByteMask);
                }
                return true;
            }
            p = Read<UObject*>(p, off::FieldNext);
        }
        st = Read<UObject*>(st, off::StructSuper);
    }
    return false;
}

int ParamOffset(UObject* function, const std::string& name) {
    if (!Readable(function, 0xB8)) return -1;
    UObject* p = Read<UObject*>(function, off::StructChildren);
    for (int i = 0; i < 256 && Readable(p, 0x50); ++i) {
        if (ObjectName(p) == name) return Read<int32_t>(p, off::PropOffset);
        p = Read<UObject*>(p, off::FieldNext);
    }
    return -1;
}

int ParamsSize(UObject* function) {
    return Readable(function, 0xB8) ? Read<uint16_t>(function, off::FunctionParmsSize) : 0;
}

std::string FStringToUtf8(const FString* s) {
    if (!Readable(s, sizeof(FString)) || !s->Data || s->Num <= 0 || s->Num > 1 << 20) return {};
    if (!Readable(s->Data, s->Num * sizeof(wchar_t))) return {};
    int len = s->Num - 1;  // Num includes the terminator
    if (len <= 0) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, s->Data, len, nullptr, 0, nullptr, nullptr);
    std::string out(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s->Data, len, out.data(), n, nullptr, nullptr);
    return out;
}

UObject* FindObjectByPath(const std::string& path) {
    if (!g.StaticFindObject) return nullptr;
    std::wstring w = Widen(path);
    return g.StaticFindObject(nullptr, nullptr, w.c_str(), false);
}
}  // namespace pl::ue
