// Offline checks, built by tests\check.bat:
//   build\check.exe "path to Polaris-Win64-Shipping.exe"   after a game update: every signature matches the exe exactly once
//   build\check.exe                                       after a menu change: random input on every page, against a stand-in for the game's menu
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#include <winhttp.h>
#include <map>
#include <set>
#define ShellExecuteA(...) (static_cast<void>(0))
#define WinHttpOpen(...) (static_cast<HINTERNET>(nullptr))
#include "../dllmain.cpp"

static std::mt19937 rng{ 1 };
static int R(int n) { return static_cast<int>(rng() % n); }
static std::set<std::string> visited; static std::map<std::string, int> acted;
static int frames = 0, windowsShown = 0, left = 0;
static bool dialogOpen = false;

static uint64_t Nothing(void*) { return 0; }
static uint64_t Yes(void*) { return 1; }
static void Show(void*, void*, bool) { ++windowsShown; visited.insert(native::g_ui.page->title); }
static void SetValue(void*, int row, int index) {
    const auto& p = *native::g_ui.page;
    if (row < 0 || row >= static_cast<int>(p.rows.size()) || index < 0 || index > 2 || native::g_ui.game.rows[row].values[index].text.empty() || native::g_ui.game.rows[row].values[index].text[0] == ' ') { printf("bad value: %s / %s\n", p.title, p.rows[row].label); exit(1); }
}
static native::GameRow* RowById(void*, uint32_t id) { return &native::g_ui.game.rows[id - 1]; }
static int FighterResult(void*) { return 1 + R(3); }
static int pickerFrames = 0, picksKept = 0;
static void PickerOpen(void*) { pickerFrames = 3; }
static bool PickerRunning(void*) { return pickerFrames-- > 0; }
static void StillOpen() { if (pickerFrames < 0) { puts("FAILED: read the costume after the picker closed"); exit(1); } ++picksKept; }
static int SlotResult(void*) { StillOpen(); return R(40); }
static int TypeResult(void*) { StillOpen(); const int t[] = { 0, 1, 10, 30, 50, 77 }; return t[R(6)]; }
static uint64_t Maybe(void*) { return R(4) == 0; }
static int Button(void*) { return R(2); }

struct Fake { void** table; void* slots[40]; Fake() { table = slots; for (auto& s : slots) s = reinterpret_cast<void*>(&Nothing); }
    template <class F> Fake& on(int at, F f) { slots[at / 8] = reinterpret_cast<void*>(f); return *this; } };
// The two flags that are easy to get backwards: slot 216 marks a row invalid (hides its value); the costume picker's third argument is the mouse.
static void Invalid(void*, int row, bool invalid) { if (invalid && !native::g_ui.page->rows[row].usable) { printf("FAILED: wrong invalid flag: %s / %s = %d\n", native::g_ui.page->title, native::g_ui.page->rows[row].label, invalid); exit(1); } }
static void CostumeSetup(void*, int, bool, bool mouse, int) { if (!mouse) { puts("FAILED: the costume picker has no mouse"); exit(1); } }
static Fake window, dialog, fighters, costumes, input, quiet; static void* player[2] = { nullptr, &quiet };

static void Press(void*, uint32_t* out, int) { *out = left-- > 0 && R(3) == 0 ? 1u << 13 : left <= 0 || R(60) == 0 ? 1u << 12 : 0; }
static void Held(void*, uint32_t* out, int) { *out = R(2) ? 1u << R(4) : 0; }

int wmain(int argc, wchar_t** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc > 1) {
        const ULONGLONG t0 = GetTickCount64();
        const std::string bad = ResolveSignatures(argv[1], 0x140000000);
        for (const auto& s : Signatures()) printf("%-20s %llx%s\n", s.key, static_cast<unsigned long long>(s.address), s.hits == 1 ? "" : "  <- WRONG");
        printf("signatures: %s%s (%llu ms)\n", bad.empty() ? "OK" : "FAILED ", bad.c_str(), GetTickCount64() - t0);
        return bad.empty() ? 0 : 1;
    }
    wchar_t dir[MAX_PATH]; GetFullPathNameW(L"build\\check\\", MAX_PATH, dir, nullptr); g_dataDirW = dir; g_presetsDirW = g_dataDirW + L"Presets\\"; g_backupsDirW = g_dataDirW + L"Backups\\"; g_iniPathW = g_dataDirW + L"check.ini";
    EnsureDirRecursive(g_presetsDirW);
    for (int i = 1; i < 4; ++i) { FighterEntry f{}; f.id = i; f.code = "f" + std::to_string(i); f.label = "Fighter " + std::to_string(i); g_roster.push_back(f); }
    g_rosterScanned = true; g_controlsLockedBoot = false; g_cfg.fighterId = 1;
    g_pathASlotIndex.ready = true; g_pathASlotIndex.customFilled[1][2] = g_pathASlotIndex.customFilled[2][0] = g_pathASlotIndex.sharedFilled[4] = true; g_pathASlotIndex.sharedOwner[4] = 1;

    using namespace native;
    window.on(48, &::Show).on(104, &SetValue).on(216, &Invalid).on(160, &RowById);
    dialog.on(200, &Yes).on(168, &::Button);
    fighters.on(72, &Maybe).on(88, &FighterResult);
    costumes.on(16, &Yes).on(24, &CostumeSetup).on(56, &PickerOpen).on(40, &PickerRunning).on(80, &Maybe).on(88, &TypeResult).on(96, &SlotResult);
    input.on(32, &Press).on(40, &Held);
    static void* in = &input, * none = nullptr, * snd = player;
    g_input = &in; g_sound = &snd; g_guide = &none; g_help = &none; g_tables = &none;
    WaitFrames = [](void*, int n) { frames += n; if (g_rebindMode && R(20) == 0) { const int m = g_rebindMode; SetShortcut(m, { 'A' + R(26), R(8) }); SetRebindMode(0); } };
    IsDecide = [](const uint32_t* p) { return (*p >> 13 & 1) != 0; };
    IsCancel = [](const uint32_t* p) { return (*p >> 12 & 1) != 0; };
    MoveRows = [](const uint32_t* r, int* c, int n, const uint8_t*, const uint32_t*) -> uint32_t { if (*r & 1) *c = (*c + n - 1) % n; if (*r & 2) *c = (*c + 1) % n; return 0; };
    TableGet = [](void*, int) -> uint8_t* { return nullptr; };
    WindowNew = []() -> void* { return &window; }; DialogNew = [](int) -> void* { return &dialog; };
    FighterPickerNew = []() -> void* { return &fighters; }; CostumePickerNew = []() -> void* { return &costumes; };
    g_ui.window = &window;
    for (int i = 0; i < 60; ++i) {
        left = 400;
        Run(menu::MainPage);
        const Config c = g_cfg;
        if (!(c.randomizeCameraMask & 0x7F) || c.randomizeFavoriteWeight < 1 || c.randomizeFavoriteWeight > 5 || c.autoCycleIntervalMin < 0.5f || c.autoCycleIntervalMin > 30 ||
            c.selectedCamera < 0 || c.selectedCamera > 6 || c.fighterId < 1 || c.fighterId > 3 || c.costumeCategory < 0 || c.costumeCategory > 2 || g_ui.page) { printf("menu: FAILED, bad settings after run %d\n", i); return 1; }
        for (const auto& [k, p] : c.camProfiles) if (std::fabs(p.camHeight) > 150 || p.aperture < 0 || p.aperture > 22 || std::fabs(p.sceneBrightness) > 5.001f) { printf("menu: FAILED, %s out of range\n", k.c_str()); return 1; }
    }
    // what was set must survive saving and loading
    std::erase_if(g_cfg.camProfiles, [](const auto& p) { return IsDefaultCameraProfile(p.second); });   // untouched ones are not written
    SaveConfigToDiskNow(); const Config before = g_cfg; g_cfg = Config{}; LoadConfigFromDisk();
    if (g_cfg.favoriteOutfits != before.favoriteOutfits || g_cfg.camProfiles.size() != before.camProfiles.size() || g_cfg.nextCharBind.vk != before.nextCharBind.vk || g_cfg.randomizeCameraMask != before.randomizeCameraMask) {
        printf("settings: FAILED to save and load: favorites %zu/%zu, profiles %zu/%zu, key %d/%d, angles %x/%x\n", g_cfg.favoriteOutfits.size(), before.favoriteOutfits.size(), g_cfg.camProfiles.size(),
            before.camProfiles.size(), g_cfg.nextCharBind.vk, before.nextCharBind.vk, g_cfg.randomizeCameraMask, before.randomizeCameraMask); return 1;
    }
    printf("pages seen (%zu):", visited.size()); for (auto& v : visited) printf(" [%s]", v.c_str());
    printf("\nOK: %d frames, %d pages shown, %zu camera profiles\n", frames, windowsShown, before.camProfiles.size());
    ExitProcess(visited.size() == 11 && picksKept ? 0 : 1);
}
