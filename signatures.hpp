// Where the game's own menu code is. Found by pattern at startup, never by address, so game updates keep working.
// Tokens: hex byte, ??, [f] = the function starts here, [r4] = 32-bit relative address of the target.
#pragma once
#include <windows.h>
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <execution>
#include <functional>
#include <string>
#include <vector>

struct Signature { const char* key; const char* pattern; uint64_t address = 0; int hits = 0; };

inline std::vector<Signature>& Signatures() {
    static std::vector<Signature> all = {
        // fibers, text and dialogs
        {"process_event", "[f] 40 55 56 57 41 54 41 55 41 56 41 57 48 81 EC 10 01 00 00"},
        {"text_find", "[f] 48 89 5C 24 08 55 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 30 FE FF FF 48 81 EC D0 02 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 85 C8 01 00 00 49 8B F1"},
        {"fiber_wait", "[f] 40 53 48 83 EC 20 48 8B D9 48 8B 49 20 89 51 18"},
        {"dialog_new", "[f] 40 53 48 83 EC 20 8B D9 B9 48 01 00 00"},
        // input
        {"is_decide", "[f] 40 53 48 83 EC 20 48 8B D9 48 8B 0D ?? ?? ?? ?? 48 85 C9 74 29 E8 ?? ?? ?? ?? 8B 0B 85 C0 75 0F C1 E9 0D"},
        {"is_cancel", "[f] 40 53 48 83 EC 20 48 8B D9 48 8B 0D ?? ?? ?? ?? 48 85 C9 74 29 E8 ?? ?? ?? ?? 8B 0B 85 C0 75 0F C1 E9 0C"},
        {"move_rows", "[f] 48 89 5C 24 08 57 48 83 EC 50 48 8B 84 24 80 00 00 00 32 DB 45 32 D2"},
        {"input", "48 8B 0D [r4] 48 8D 54 24 78 44 8B C0"},
        // sound, button guide, help line, data tables
        {"sound", "48 8B 0D [r4] 48 8B 5C 24 30 48 85 C9 74 13"},
        {"guide", "48 8B 0D [r4] 45 33 C9 45 8B C5"},
        {"help", "48 8B 0D [r4] 45 33 C0 33 D2 48 8B 01"},
        {"tables", "48 8B 0D [r4] 8B EA BA 02 00 00 00"},
        {"table_get", "[f] 48 89 5C 24 08 48 89 74 24 18 89 54 24 10 57 48 83 EC 30 8B FA"},
        // the Options list, its pages and the pickers
        {"options_build", "[f] 48 89 5C 24 10 48 89 74 24 18 48 89 7C 24 20 55 41 54 41 55 41 56 41 57 48 8D AC 24 10 FF FF FF 48 81 EC F0 01 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 85 E0 00 00 00 4C 8B F9"},
        {"options_run", "[f] 48 89 5C 24 08 57 48 83 EC 20 48 8B 41 10 48 8B FA 48 8B D9 80 78 34 00"},
        {"options_init", "[f] 48 89 5C 24 18 48 89 74 24 20 48 89 4C 24 08 57 48 83 EC 20 48 8B F9 33 F6 89 71 08"},
        {"page_find", "[f] 4C 8B 41 38 44 8B D2 48 8B 49 40 48 B8 39 8E E3 38 8E E3 38 0E"},
        {"window_new", "E8 [r4] 48 8B D8 48 89 84 24 10 01 00 00"},
        {"fighter_picker_new", "E8 [r4] 48 8B D8 48 89 44 24 50 48 8B 00"},
        {"costume_picker_new", "E8 [r4] 90 48 8B 8B B8 00 00 00 48 89 83 B8 00 00 00"},
    };
    return all;
}

// Searches the exe file itself, not the running code, so hooks of other mods cannot hide anything.
// Returns the keys that do not match exactly once. `path` and `loaded` are only for the offline check.
inline std::string ResolveSignatures(const wchar_t* path = nullptr, uint64_t loaded = 0) {
    wchar_t self[MAX_PATH]{};
    if (!path) { GetModuleFileNameW(nullptr, self, MAX_PATH); path = self; loaded = reinterpret_cast<uint64_t>(GetModuleHandleW(nullptr)); }
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    HANDLE map = file == INVALID_HANDLE_VALUE ? nullptr : CreateFileMappingW(file, nullptr, PAGE_READONLY | SEC_IMAGE, 0, 0, nullptr);
    const uint64_t base = map ? reinterpret_cast<uint64_t>(MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0)) : 0;
    if (map) CloseHandle(map);
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    if (!base) return "the game file cannot be read";
    std::vector<std::pair<const uint8_t*, const uint8_t*>> code;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
    auto* sec = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec)
        if (sec->Characteristics & IMAGE_SCN_MEM_EXECUTE) {
            auto* b = reinterpret_cast<const uint8_t*>(base + sec->VirtualAddress);
            code.push_back({ b, b + sec->Misc.VirtualSize });
        }
    auto& all = Signatures();
    std::for_each(std::execution::par, all.begin(), all.end(), [&](Signature& sig) {
        std::vector<int> pat; size_t at = 0; bool relative = false; sig.hits = 0;
        for (const char* c = sig.pattern; *c;) {
            const size_t n = strcspn(c, " ");
            if (*c == '[') { at = pat.size(); relative = c[1] == 'r'; if (relative) pat.insert(pat.end(), 4, -1); }
            else pat.push_back(*c == '?' ? -1 : static_cast<int>(strtoul(c, nullptr, 16)));
            c += n; while (*c == ' ') ++c;
        }
        size_t a = 0, len = 0;                              // longest run of fixed bytes
        for (size_t i = 0, s = 0; i <= pat.size(); ++i)
            if (i == pat.size() || pat[i] < 0) { if (i - s > len) { a = s; len = i - s; } s = i + 1; }
        const std::vector<uint8_t> anchor(pat.begin() + a, pat.begin() + a + len);
        const std::boyer_moore_horspool_searcher find(anchor.begin(), anchor.end());
        for (auto [b, e] : code) for (auto p = std::search(b, e, find); p != e; p = std::search(p + 1, e, find)) {
            const uint8_t* s = p - a;
            if (s < b || s + pat.size() > e) continue;
            size_t k = 0; while (k < pat.size() && (pat[k] < 0 || s[k] == pat[k])) ++k;
            if (k < pat.size()) continue;
            ++sig.hits;
            sig.address = reinterpret_cast<uint64_t>(s) + at;
            if (relative) sig.address += 4 + *reinterpret_cast<const int32_t*>(s + at);
            sig.address += loaded - base;
        }
    });
    UnmapViewOfFile(reinterpret_cast<void*>(base));
    std::string bad;
    for (auto& s : all) if (s.hits != 1) bad += std::string(s.key) + " (" + std::to_string(s.hits) + ") ";
    return bad;
}
inline uint64_t AddressOf(const char* key) {
    for (auto& s : Signatures()) if (!strcmp(s.key, key)) return s.address;
    return 0;
}
