#pragma once
// Unreal 4.10 reflection, offsets measured live in Pumpkin Days (see engine-map.md).
#include <cstdint>
#include <string>

#include "engine.h"

namespace pl::ue {
namespace off {
constexpr int FieldNext = 0x28;         // UField::Next
constexpr int StructSuper = 0x30;       // UStruct::SuperStruct
constexpr int StructChildren = 0x38;    // UStruct::Children
constexpr int StructPropsSize = 0x40;   // UStruct::PropertiesSize
constexpr int FunctionFlags = 0x88;     // UFunction::FunctionFlags
constexpr int FunctionParmsSize = 0x90; // uint16
constexpr int FunctionEventGraph = 0xA0; // UFunction::EventGraphFunction (Blueprint events: the ubergraph they jump into)
constexpr int FunctionFunc = 0xB0;      // UFunction::Func (native thunk or ProcessInternal)
constexpr int PropArrayDim = 0x30;      // UProperty::ArrayDim
constexpr int PropElementSize = 0x34;   // UProperty::ElementSize
constexpr int PropOffset = 0x4C;        // UProperty::Offset_Internal
constexpr int BoolByteOffset = 0x71;    // UBoolProperty::ByteOffset
constexpr int BoolByteMask = 0x72;      // UBoolProperty::ByteMask
constexpr int FrameNode = 0x10;         // FFrame::Node (current UFunction)
constexpr int FrameLocals = 0x28;       // FFrame::Locals (parameter block)
}  // namespace off

constexpr uint32_t FUNC_Native = 0x00000400;

struct FString {
    wchar_t* Data;
    int32_t Num;
    int32_t Max;
};

template <typename T>
T Read(const void* base, int offset) {
    return *reinterpret_cast<const T*>(static_cast<const uint8_t*>(base) + offset);
}

struct PropInfo {
    int offset = -1;
    int elementSize = 0;
    int arrayDim = 1;
    uint8_t boolMask = 0xFF;
    std::string type;
    UObject* prop = nullptr;
};
// Searches a function's parameters, or an object's / class's / struct's fields (whole chain).
bool FindProperty(UObject* objClassOrFunction, const std::string& name, PropInfo& out);

UObject* FindFunction(UObject* objOrClass, const std::string& name);
int ParamOffset(UObject* function, const std::string& name);  // -1 if absent
int ParamsSize(UObject* function);
bool IsClassObject(UObject* o);
std::string FStringToUtf8(const FString* s);
// Full-path lookup via the game's StaticFindObject. GAME THREAD ONLY.
UObject* FindObjectByPath(const std::string& path);
}  // namespace pl::ue
