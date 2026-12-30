#pragma once
#include <cstdint>
#include <string_view>

namespace pl {
struct Section {
    uint8_t* begin = nullptr;
    size_t size = 0;
};

// Finds a section of the main game module by name (".text", ".data").
Section GetSection(const char* name);

// Pattern like "48 8B ?? 05". Returns the only match, or nullptr if none / more than one.
uint8_t* ScanUnique(const Section& s, std::string_view pattern, int* matchCount = nullptr);

// Resolves a RIP-relative operand: disp32 at insn+dispOffset, next instruction at insn+insnLen.
inline uint8_t* RipTarget(uint8_t* insn, int dispOffset, int insnLen) {
    return insn + insnLen + *reinterpret_cast<int32_t*>(insn + dispOffset);
}
}  // namespace pl
