#include "scan.h"

#include <windows.h>

#include <cstring>
#include <string>
#include <vector>

namespace pl {

Section GetSection(const char* name) {
    auto* base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    auto* sec = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        if (strncmp(reinterpret_cast<const char*>(sec->Name), name, 8) == 0)
            return {base + sec->VirtualAddress, sec->Misc.VirtualSize};
    }
    return {};
}

uint8_t* ScanUnique(const Section& s, std::string_view pattern, int* matchCount) {
    std::vector<int> bytes;  // -1 = wildcard
    for (size_t i = 0; i < pattern.size();) {
        if (pattern[i] == ' ') { ++i; continue; }
        if (pattern[i] == '?') {
            bytes.push_back(-1);
            i += (i + 1 < pattern.size() && pattern[i + 1] == '?') ? 2 : 1;
            continue;
        }
        bytes.push_back(static_cast<int>(strtoul(std::string(pattern.substr(i, 2)).c_str(), nullptr, 16)));
        i += 2;
    }
    uint8_t* found = nullptr;
    int count = 0;
    const size_t n = bytes.size();
    if (n == 0 || s.size < n) return nullptr;
    for (size_t i = 0; i + n <= s.size; ++i) {
        size_t k = 0;
        while (k < n && (bytes[k] < 0 || s.begin[i + k] == bytes[k])) ++k;
        if (k == n) {
            if (++count == 1) found = s.begin + i;
        }
    }
    if (matchCount) *matchCount = count;
    return count == 1 ? found : nullptr;
}
}  // namespace pl
