// The few Unreal Engine 5.2 types this mod needs, as laid out in Tekken 8. Replaces a full generated SDK, so nothing here
// has to be dumped again after a game update: every property and function is still looked up by name at runtime.
#pragma once
#include <cstdint>
#include <string>

namespace SDK {
struct FName { uint32_t ComparisonIndex = 0, Number = 0; };
struct FVector { double X = 0, Y = 0, Z = 0; };
struct FRotator { double Pitch = 0, Yaw = 0, Roll = 0; };
struct FText { uint64_t Data[3] = {}; };
struct FString {                                            // borrows its text; the engine copies what it keeps
    const wchar_t* Data = nullptr; int32_t Num = 0, Max = 0;
    FString() = default;
    explicit FString(const wchar_t* s) : Data(s), Num(static_cast<int32_t>(wcslen(s)) + 1), Max(Num) {}
    std::string ToString() const {
        if (!Data || Num <= 1) return {};
        const int n = WideCharToMultiByte(CP_UTF8, 0, Data, Num - 1, nullptr, 0, nullptr, nullptr);
        std::string s(static_cast<size_t>(n), '\0');
        WideCharToMultiByte(CP_UTF8, 0, Data, Num - 1, s.data(), n, nullptr, nullptr);
        return s;
    }
};

#pragma pack(push, 1)
struct UClass;
struct UObject {
    void* VTable; int32_t Flags, Index; UClass* Class; FName Name; UObject* Outer;
    bool IsDefaultObject() const { return (Flags & 0x10) != 0; }
    bool IsA(const UClass* c) const;
};
struct UField : UObject { UField* Next; uint8_t _30[0x10]; };
struct FField { void* VTable; void* Class; void* Owner[2]; FField* Next; FName Name; uint8_t _30[8]; };
struct FProperty : FField { int32_t ArrayDim, ElementSize; uint8_t _40[0xC]; int32_t Offset; };
struct UStruct : UField { UStruct* SuperStruct; UField* Children; FField* ChildProperties; };
struct UClass : UStruct {};
struct UFunction : UStruct { uint8_t _58[0x80]; void* ExecFunction; };
#pragma pack(pop)
static_assert(sizeof(UObject) == 0x28 && sizeof(UField) == 0x40 && sizeof(UStruct) == 0x58 && sizeof(UFunction) == 0xE0);
static_assert(sizeof(FField) == 0x38 && sizeof(FProperty) == 0x50);
inline bool UObject::IsA(const UClass* c) const {
    for (const UStruct* s = Class; s; s = s->SuperStruct) if (s == c) return true;
    return false;
}

struct AActor : UObject {};
struct ASkyLight : AActor {};
struct APostProcessVolume : AActor {};
struct USkyLightComponent : UObject {};
struct UCineCameraComponent : UObject {};

struct FUObjectArray {                                      // GUObjectArray's chunked object list
    struct Item { UObject* Object; uint8_t _8[0x10]; };
    Item** Chunks; void* _8; int32_t MaxElements, NumElements, MaxChunks, NumChunks;
    int32_t Num() const { return NumElements; }
    UObject* GetByIndex(int32_t i) const {
        if (i < 0 || i >= NumElements || !Chunks[i >> 16]) return nullptr;
        return Chunks[i >> 16][i & 0xFFFF].Object;
    }
};
}
