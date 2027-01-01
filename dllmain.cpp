#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <shellapi.h>
#include <winhttp.h>
#include <wincodec.h>
#include <intrin.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <mutex>
#include <random>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "MinHook.h"
#include "imgui.h"
#include "imgui_impl_dx12.h"
#include "imgui_impl_win32.h"

#pragma warning(push)
#pragma warning(disable : 4005 4309 4369)
#include "SDK/Basic.hpp"
#include "SDK/CoreUObject_classes.hpp"
#include "SDK/Engine_classes.hpp"
#include "SDK/Polaris_classes.hpp"
#pragma warning(pop)

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")
#pragma intrinsic(_ReturnAddress)

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

// ------------------------- Mod Metadata -------------------------

static constexpr const char* kModDisplayName = "Tekken 8 Custom Title Screen";
static constexpr const char* kModVersion = "1.0.0"; // Update this for each release
static constexpr bool           kIsTestBuild = false;   // Set to true for internal test builds, false for public release
static constexpr bool           kEnableLogging = true;    // Always-on lightweight log file (decoupled from kIsTestBuild)
static constexpr const char* kDefaultUpdateApiUrl = "https://api.github.com/repos/corkgp/TK8-CustomTitleScreen-ASI/releases/latest";
static constexpr const char* kDefaultReleasePageUrl = "https://github.com/corkgp/TK8-CustomTitleScreen-ASI/releases/latest";
static constexpr const char* kReleaseAssetName = "TekkenCustomTitleScreen.asi";
static constexpr const char* kBackupPrefix = "TekkenCustomTitleScreen";
static constexpr const char* kAuthorName = "corkgp";
static constexpr const char* kAuthorUrl = "https://corkgp.carrd.co/";
static constexpr const wchar_t* kIniFileName = L"TekkenCustomTitleScreen.ini";
static constexpr const wchar_t* kLogFileName = L"TekkenCustomTitleScreen.log";

static constexpr int            kNumCameras = 7; // 00 (Title) + 01..06 (Main Menu cameras)
static constexpr float          kPi = 3.14159265358979323846f;

// UI & hotkey display order matching Tekken 8's Main Menu tabs:
// Title Screen (0), Favorites (1), Story (2), Offline (3), Online (5), Customization (6), Replay (4)
static constexpr int kCameraDisplayOrder[kNumCameras] = { 0, 1, 2, 3, 5, 6, 4 };

static constexpr const char* kCameraPublicLabels[kNumCameras] = {
    "Title Screen",
    "Menu Favorites",
    "Menu Story",
    "Menu Offline",
    "Menu Replay",
    "Menu Online",
    "Menu Customization"
};

static constexpr const char* kCameraTestLabels[kNumCameras] = {
    "00 - Title Screen",
    "01 - Menu Favorites",
    "02 - Menu Story",
    "03 - Menu Offline",
    "04 - Menu Replay",
    "05 - Menu Online",
    "06 - Menu Customization"
};

static inline const char* GetCameraDisplayLabel(int seqNo) {
    const int ci = std::clamp(seqNo, 0, kNumCameras - 1);
    return kIsTestBuild ? kCameraTestLabels[ci] : kCameraPublicLabels[ci];
}

static inline int GetNextCameraInDisplayOrder(int currentSeqNo) {
    for (int i = 0; i < kNumCameras; ++i) {
        if (kCameraDisplayOrder[i] == currentSeqNo) {
            return kCameraDisplayOrder[(i + 1) % kNumCameras];
        }
    }
    return kCameraDisplayOrder[0];
}

// ------------------------- Lightweight Event Logger -------------------------

static HMODULE      g_module = nullptr;
static std::wstring g_modulePathW;
static std::wstring g_iniPathW;
static std::wstring g_logPathW;
static std::wstring g_dataDirW;
static std::wstring g_presetsDirW;
static std::wstring g_backupsDirW;
static std::wstring g_overlayIniPathW;
static std::mutex   g_logMutex;
static std::mutex   g_diskWriteMutex;
static auto         g_bootTime = std::chrono::steady_clock::now();

static void DebugLog(const char* fmt, ...) {
    if constexpr (!kEnableLogging) return;
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_logPathW.empty()) return;

    FILE* f = nullptr;
    if (_wfopen_s(&f, g_logPathW.c_str(), L"a") != 0 || !f) return;

    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - g_bootTime).count();
    std::fprintf(f, "[%7lld ms] ", static_cast<long long>(ms));

    va_list args;
    va_start(args, fmt);
    std::vfprintf(f, fmt, args);
    va_end(args);

    std::fputc('\n', f);
    std::fclose(f);
}

static void ResetDebugLogFile() {
    if constexpr (!kEnableLogging) return;
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_logPathW.empty()) return;
    FILE* f = nullptr;
    if (_wfopen_s(&f, g_logPathW.c_str(), L"w") == 0 && f) {
        std::fprintf(f, "=== %s v%s Log ===\n", kModDisplayName, kModVersion);
        std::fclose(f);
    }
}

// ------------------------- Keybinds, Configuration & Auto-INI -------------------------

enum KeyModFlags : int {
    MOD_NONE = 0,
    MOD_LCTRL = 1 << 0,
    MOD_RCTRL = 1 << 1,
    MOD_LSHIFT = 1 << 2,
    MOD_RSHIFT = 1 << 3,
    MOD_LALT = 1 << 4,
    MOD_RALT = 1 << 5
};

struct KeyBind {
    int vk = 0;
    int mods = MOD_NONE;
};

enum class BadgeAnchor : int {
    BottomLeft = 0,
    BottomRight = 1,
    TopLeft = 2,
    TopRight = 3,
    Custom = 4
};

enum class StatusToastAnchor : int {
    SameAsStartupBadge = 0,
    BottomLeft = 1,
    BottomRight = 2,
    TopLeft = 3,
    TopRight = 4,
    Custom = 5
};

enum class ScopeMode : int {
    StartScreenOnly = 0, // Custom character/costume on Press Start only
    FollowMainMenuSettings = 1  // Follow Options > Screen Settings > Main Menu Character Display Settings
};

static constexpr int            kMaxPresets = 4;  // 4 Preset costumes (0..3)
static constexpr int            kMaxCustomSlots = 10; // 10 per-character custom slots (0..9)
static constexpr int            kMaxSharedSlots = 30; // 30 shared customization slots (10..39)

enum class CostumeCategory : int {
    Preset = 0, // 4 Presets: customizeslot_id = -1, costumetype_id = 0..3
    CustomSlot = 1, // 10 Per-character custom slots: customizeslot_id = 0..9
    SharedSlot = 2  // 30 Shared customization slots: customizeslot_id = 10..39
};

struct CameraLightingProfile {
    float camHeight = 0.0f;   // Z offset
    float camRotation = 0.0f;   // Orbit yaw degrees around character/look-at
    float camDistance = 0.0f;   // Radial offset along camera forward vector
    float camHorizontal = 0.0f;   // Right-vector offset
    float aperture = 0.0f;   // f-stop (0.0 = Vanilla; > 0.0 overrides f-stop up to 22.0)

    float lightRotation = 0.0f;   // Orbit yaw degrees around character
    float lightHeight = 0.0f;   // Z offset on active point lights
    float lightDistance = 0.0f;   // Radial offset on active point lights
    float sceneBrightness = 0.0f;   // Additive AutoExposureBias delta
    float skyLightIntensity = 30.0f;  // Vanilla SkyLight_1 default is 30.0
    float smokeOffset = 0.0f;   // Z offset on PolarisNiagaraActor_1 (NS_EF_ENV_Cust_Smoke)
};

struct CharacterSlotMemory {
    int costumeCategory = -1; // -1 = not yet set -> defaults to Preset 1 - Default 01
    int presetCostumeType = 0; // 0..3 (Presets 1..4)
    int customSlotIndex = -1; // -1 = default to first available populated slot
    int sharedSlotIndex = -1; // -1 = default to first available populated slot
};

struct Config {
    int  scopeMode = static_cast<int>(ScopeMode::FollowMainMenuSettings);
    int  fighterId = -1; // -1 = auto-initialize on fresh install from Main Menu Character Display (or vanilla default fighter)
    int  costumeCategory = static_cast<int>(CostumeCategory::Preset);
    int  presetCostumeType = 0; // 0..3 (Default 01..04)
    int  customSlotIndex = 0; // 0..9 (Custom Slots 01..10)
    int  sharedSlotIndex = 0; // 0..29 (Shared Slots 01..30 -> customizeslot_id = 10 + index)
    int  selectedCamera = 0; // 0..6 (00 Title + 01..06 Main Menu cameras)
    bool preventIdleTimeout = true;
    bool hideTitleUI = false; // Hide Title Screen UI
    bool blockTitleInputs = false; // Block Title Screen "Press Any Button" inputs
    bool ignoreUnfocusedInputs = true;  // Ignore Title Screen inputs while Tekken 8 is in the background

    // Character dropdown sorting
    int  charSortMode = 0;     // 0=All Alpha, 1=Base Alpha + DLC Order (Eddy ID 33+), 2=Codename (test), 3=Fighter ID (test)
    bool charSortDesc = false; // false=Asc, true=Desc

    // Randomize & Auto-Cycle (with Blacklist / Whitelist, Favorites weighting, Camera randomization, and Slideshow)
    bool randomizeOnBoot = false;
    int  randomizeListMode = 0; // 0 = Blacklist (exclude checked), 1 = Whitelist (only checked)
    bool randomizeIncludePresets = true;
    bool randomizeIncludeCustom = true;
    bool randomizeIncludeShared = true;
    bool randomizeFavoritesOnly = false;
    int  randomizeFavoriteWeight = 1;    // 1..5 (1 = equal weight, 2..5 = favorited items weighted Nx)
    bool randomizeCameraAngle = false;
    uint32_t randomizeCameraMask = 0x7Fu; // Bitmask of allowed cameras 0..6 (all 7 enabled by default)
    bool  autoCycleEnabled = false;
    float autoCycleIntervalMin = 0.5f; // 0.5 .. 30.0 minutes
    int   autoCycleMode = 0;    // 0 = Random, 1 = Next Outfit, 2 = Next Character
    std::unordered_set<int32_t>     randomizeCharList;   // Fighter IDs
    std::unordered_set<std::string> randomizeOutfitList; // "<fighterId>_<P1..4|C1..10|S1..30>"
    std::unordered_set<int32_t>     favoriteFighters;    // Starred Fighter IDs (pinned to top + weighted)
    std::unordered_set<std::string> favoriteOutfits;     // Starred "<fighterId>_<P1..4|C1..10|S1..30>"

    std::unordered_map<int32_t, CharacterSlotMemory> charSlotMemory; // Per-fighter last selected Custom/Shared slots
    std::unordered_map<std::string, CameraLightingProfile> camProfiles; // Keyed by "<fighterId>_<slotTag>_<00..06>" (e.g. "30_S26_00")

    // Shortcuts (Open Menu is always enabled; all other hotkeys have enable toggles, enabled by default)
    bool    keybindsConfigured = false;
    KeyBind menuBind = { VK_F2, MOD_NONE };
    KeyBind cycleCameraBind = { VK_F2, MOD_LSHIFT };
    KeyBind toggleIdleBind = { VK_F2, MOD_LCTRL };
    KeyBind toggleHideUIBind = { VK_F2, MOD_LCTRL | MOD_LSHIFT };
    KeyBind rollRandomBind = { VK_F2, MOD_LALT | MOD_LSHIFT };
    KeyBind prevCharBind = { 0, MOD_NONE }; // Unbound by default
    KeyBind nextCharBind = { 0, MOD_NONE }; // Unbound by default
    KeyBind prevOutfitBind = { 0, MOD_NONE }; // Unbound by default
    KeyBind nextOutfitBind = { 0, MOD_NONE }; // Unbound by default
    bool    enableCycleCameraBind = true;
    bool    enableToggleIdleBind = true;
    bool    enableToggleHideUIBind = true;
    bool    enableRollRandomBind = true;
    bool    enablePrevCharBind = true;
    bool    enableNextCharBind = true;
    bool    enablePrevOutfitBind = true;
    bool    enableNextOutfitBind = true;

    // Notifications (Startup Confirmation Badge & Status Toast, co-operating with other TK8 ASI mods)
    bool showStartupBadge = true;
    int  startupBadgeSeconds = 5;
    int  badgeAnchor = static_cast<int>(BadgeAnchor::BottomLeft);
    int  badgeCustomX = -1;
    int  badgeCustomY = -1;
    bool showStatusToast = true;
    int  statusToastSeconds = 3;
    int  statusToastAnchor = static_cast<int>(StatusToastAnchor::SameAsStartupBadge);
    int  toastCustomX = -1;
    int  toastCustomY = -1;

    // Auto-updater (GitHub Releases)
    bool        checkForUpdatesOnLaunch = true;
    bool        keepOldBackups = true;
    std::string customUpdateUrl;
};

static std::mutex g_cfgMutex;
static Config     g_cfg;

// Live Main Menu Character Display state read directly from the read-only "global" save buffer (Title Screen)
// or live Options system memory (Main Menu) — zero INI cache needed.
struct MainMenuDisplayInfo {
    bool    known = false;
    bool    usesCustom = false; // false = Options set to Default (current patch/DLC character)
    int32_t fighterId = -1;
    int32_t slot = -1;
    int32_t costumeType = 0;
};
static std::mutex          g_mainMenuDispMutex;
static MainMenuDisplayInfo g_mainMenuDisp;

static MainMenuDisplayInfo GetMainMenuDisplayInfoCopy() {
    std::lock_guard<std::mutex> lock(g_mainMenuDispMutex);
    return g_mainMenuDisp;
}

static std::atomic<bool> g_running{ true };
static std::atomic<bool> g_shuttingDown{ false };
static std::atomic<bool> g_menuOpen{ false };
static std::atomic<bool> g_firstTimeSetupOpen{ false };
static std::atomic<int>  g_rebindMode{ 0 }; // 0=None, 2=Menu, 3=CycleCamera, 4=ToggleIdle, 5=ToggleHideUI, 6=RollRandom, 7=PrevChar, 8=NextChar, 9=PrevOutfit, 10=NextOutfit
static std::atomic<int32_t> g_activeTitleFighterIdFast{ -1 };
static std::atomic<int32_t> g_activeTitleSlotFast{ -1 };
static std::atomic<int32_t> g_activeTitleCostumeTypeFast{ -1 };
static std::atomic<bool> g_onTitleScreen{ false };
static std::atomic<bool> g_transitioningToMainMenu{ false };
static std::atomic<bool> g_hasEnteredMainMenuEver{ false };
static std::atomic<bool> g_pendingFirstMainMenuCamBypass{ false };
static std::atomic<bool> g_hideTitleUIFast{ false };
static std::atomic<bool> g_blockTitleInputsFast{ false };
static std::atomic<bool> g_ignoreUnfocusedInputsFast{ true };
static std::atomic<HWND> g_gameHwndFast{ nullptr };
static std::atomic<bool> g_pendingApplyHideTitleUI{ false };
static std::atomic<bool> g_pendingRollRandom{ false };
static std::atomic<int>  g_pendingStepChar{ 0 };
static std::atomic<int>  g_pendingStepOutfit{ 0 };
static std::atomic<uint64_t> g_autoCycleLastActionMs{ 0 };
static std::atomic<bool> g_showStartupBadgeFast{ true };
static std::atomic<uintptr_t> g_gameImgBaseFast{ 0 };
static std::atomic<uintptr_t> g_gameImgEndFast{ 0 };

static bool IsDefaultCameraProfile(const CameraLightingProfile& p) {
    return std::fabs(p.camHeight) < 0.001f &&
        std::fabs(p.camRotation) < 0.001f &&
        std::fabs(p.camDistance) < 0.001f &&
        std::fabs(p.camHorizontal) < 0.001f &&
        std::fabs(p.aperture) < 0.001f &&
        std::fabs(p.lightRotation) < 0.001f &&
        std::fabs(p.lightHeight) < 0.001f &&
        std::fabs(p.lightDistance) < 0.001f &&
        std::fabs(p.sceneBrightness) < 0.001f &&
        std::fabs(p.skyLightIntensity - 30.0f) < 0.001f &&
        std::fabs(p.smokeOffset) < 0.001f;
}

static int32_t GetActiveProfileFighterId(const Config& cfg) {
    if (cfg.scopeMode == static_cast<int>(ScopeMode::FollowMainMenuSettings)) {
        const int32_t loadedFid = g_activeTitleFighterIdFast.load(std::memory_order_relaxed);
        if (loadedFid >= 0) return loadedFid;
        const MainMenuDisplayInfo mm = GetMainMenuDisplayInfoCopy();
        if (mm.known && mm.usesCustom && mm.fighterId >= 0) return mm.fighterId;
    }
    return (cfg.fighterId >= 0) ? cfg.fighterId : 8;
}

static std::string GetActiveOutfitSlotTag(const Config& cfg) {
    if (cfg.scopeMode == static_cast<int>(ScopeMode::FollowMainMenuSettings)) {
        int32_t slot = g_activeTitleSlotFast.load(std::memory_order_relaxed);
        int32_t type = g_activeTitleCostumeTypeFast.load(std::memory_order_relaxed);
        if (type < 0) {
            const MainMenuDisplayInfo mm = GetMainMenuDisplayInfoCopy();
            if (mm.known && mm.usesCustom) {
                slot = mm.slot;
                type = mm.costumeType;
            }
        }
        if (type == 50 && slot >= 0) {
            if (slot < 10) return "C" + std::to_string(slot + 1);
            if (slot < 40) return "S" + std::to_string(slot - 10 + 1);
        }
        if (type == 1)  return "P2";
        if (type == 10) return "P3";
        if (type == 20 || type == 30 || type == 11) return "P4";
        return "P1";
    }
    if (cfg.costumeCategory == 1) {
        return "C" + std::to_string(std::clamp(cfg.customSlotIndex, 0, 9) + 1);
    }
    if (cfg.costumeCategory == 2) {
        return "S" + std::to_string(std::clamp(cfg.sharedSlotIndex, 0, 29) + 1);
    }
    return "P" + std::to_string(std::clamp(cfg.presetCostumeType, 0, 3) + 1);
}

static std::string FormatTwoDigitSlotLabel(const char* prefix, int oneBasedNum) {
    char buf[48]{};
    std::snprintf(buf, sizeof(buf), "%s %02d", prefix, oneBasedNum);
    return buf;
}

static std::string GetOutfitSlotFriendlyName(const std::string& slotTag) {
    if (slotTag.size() >= 2) {
        const char kind = slotTag[0];
        const int numVal = std::atoi(slotTag.substr(1).c_str());
        if (numVal > 0) {
            if (kind == 'P') return FormatTwoDigitSlotLabel("Default", numVal);
            if (kind == 'C') return FormatTwoDigitSlotLabel("Custom Slot", numVal);
            if (kind == 'S') return FormatTwoDigitSlotLabel("Shared Slot", numVal);
        }
    }
    return slotTag.empty() ? "Default 01" : slotTag;
}

static std::atomic<int>  g_activeCam00Variant{ 0 };
static std::atomic<bool> g_activeCam00HasVariants{ false };

static std::string FormatCameraProfileLabel(int camIdx, int cam00Variant, bool hasVariants) {
    std::string base = GetCameraDisplayLabel(camIdx);
    if (camIdx == 0 && (hasVariants || cam00Variant > 0)) {
        base += " (Variant " + std::to_string(cam00Variant + 1) + ")";
    }
    return base;
}

static std::string MakeCamProfileKey(int32_t fighterId, const std::string& slotTag, int camIdx, int cam00Variant = 0) {
    const int ci = std::clamp(camIdx, 0, kNumCameras - 1);
    char buf[80]{};
    if (ci == 0 && cam00Variant > 0) {
        std::snprintf(buf, sizeof(buf), "%d_%s_%02d_v%d",
            fighterId, slotTag.empty() ? "P1" : slotTag.c_str(), ci, cam00Variant);
    }
    else {
        std::snprintf(buf, sizeof(buf), "%d_%s_%02d",
            fighterId, slotTag.empty() ? "P1" : slotTag.c_str(), ci);
    }
    return buf;
}

static CameraLightingProfile GetCameraProfileCopy(const Config& cfg, int32_t fighterId, const std::string& slotTag, int camIdx, int cam00Variant = 0) {
    const std::string key = MakeCamProfileKey(fighterId, slotTag, camIdx, cam00Variant);
    auto it = cfg.camProfiles.find(key);
    if (it != cfg.camProfiles.end()) {
        return it->second;
    }
    return CameraLightingProfile{};
}

static CameraLightingProfile& GetOrCreateCameraProfile(Config& cfg, int32_t fighterId, const std::string& slotTag, int camIdx, int cam00Variant = 0) {
    const std::string key = MakeCamProfileKey(fighterId, slotTag, camIdx, cam00Variant);
    return cfg.camProfiles[key];
}
static std::atomic<bool> g_imguiWantTextInput{ false };
static std::atomic<HWND> g_unrealHwnd{ nullptr };
static std::atomic<DWORD> g_gameThreadId{ 0 };

// Deferred GameThread actions triggered from UI / SaveWatcher
static std::atomic<bool> g_pendingRefreshCharacter{ false };
static std::atomic<bool> g_pendingApplyCamera{ false };
static std::atomic<bool> g_pendingProbeSlots{ true };
static std::atomic<bool> g_pendingSaveWatcherRefresh{ false };
static std::atomic<bool> g_pendingConfigSave{ false };
static HANDLE            g_configSaveEvent = nullptr;
static HANDLE            g_saveWatcherStopEvent = nullptr;

// Readiness & Title Screen model/lighting swap lock (prevents mid-load overlapping SwitchSubLevel calls)
static std::atomic<bool> g_controlsLockedBoot{ true };
static std::atomic<bool> g_controlsLockedSwap{ false };
static ULONGLONG         g_bootLockFirstTickMs = 0;
static ULONGLONG         g_swapLockStartMs = 0;
static ULONGLONG         g_lightingSettleUntilMs = 0;

static inline bool IsControlsLocked() {
    return g_controlsLockedBoot.load(std::memory_order_acquire) ||
        g_controlsLockedSwap.load(std::memory_order_acquire);
}

// Toast / Badge UI state
static std::mutex        g_toastMutex;
static std::string       g_toastText;
static std::atomic<uint64_t> g_statusToastSeq{ 0 };
static uint64_t          g_lastHandledToastSeq = 0;
static bool              g_toastActive = false;
static ULONGLONG         g_toastStartTick = 0;
static ULONGLONG         g_badgeStartTick = 0;
static bool              g_badgeExpired = false;
static bool              g_wasMenuOpen = false;
static bool              g_wasSetupOpen = false;
static bool              g_wasUpdatePopupOpen = false;
static bool              g_applyBadgeCustomPosOnce = true;
static bool              g_badgePosDirty = false;
static bool              g_applyToastCustomPosOnce = true;
static bool              g_toastPosDirty = false;
static std::string       g_pendingShellUrl;

static std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

static std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

static void SyncFastAtomicsLocked(const Config& c) {
    g_showStartupBadgeFast.store(c.showStartupBadge, std::memory_order_relaxed);
    g_hideTitleUIFast.store(c.hideTitleUI, std::memory_order_relaxed);
    g_blockTitleInputsFast.store(c.blockTitleInputs, std::memory_order_relaxed);
    g_ignoreUnfocusedInputsFast.store(c.ignoreUnfocusedInputs, std::memory_order_relaxed);
}

static void PushStatusToast(const std::string& msg) {
    {
        std::lock_guard<std::mutex> lock(g_toastMutex);
        g_toastText = msg;
    }
    g_statusToastSeq.fetch_add(1, std::memory_order_release);
}

static uint64_t    g_activeSteamId64 = 0;
static std::string g_activeSteamName;

static uint64_t DetectActiveSteamId64() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam\\ActiveProcess", 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return 0;
    }
    DWORD activeUser = 0;
    DWORD cb = sizeof(activeUser);
    DWORD type = 0;
    const LONG rc = RegQueryValueExW(hKey, L"ActiveUser", nullptr, &type, reinterpret_cast<LPBYTE>(&activeUser), &cb);
    RegCloseKey(hKey);
    if (rc == ERROR_SUCCESS && type == REG_DWORD && activeUser != 0) {
        return 76561197960265728ull + static_cast<uint64_t>(activeUser);
    }
    return 0;
}

static std::string DetectActiveSteamPersonaName() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return {};
    }
    static const wchar_t* kKeys[] = { L"LastGameNameUsed", L"AutoLoginUser" };
    std::string out;
    for (const wchar_t* valName : kKeys) {
        wchar_t buf[128]{};
        DWORD cb = sizeof(buf) - sizeof(wchar_t);
        DWORD type = 0;
        if (RegQueryValueExW(hKey, valName, nullptr, &type, reinterpret_cast<LPBYTE>(buf), &cb) == ERROR_SUCCESS &&
            type == REG_SZ && buf[0] != L'\0')
        {
            out = WideToUtf8(buf);
            if (!out.empty()) break;
        }
    }
    RegCloseKey(hKey);
    return out;
}

static void InitFilePaths() {
    std::wstring dir;
    wchar_t modPath[MAX_PATH]{};
    if (GetModuleFileNameW(g_module, modPath, MAX_PATH) > 0) {
        g_modulePathW.assign(modPath);
        dir.assign(modPath);
        const size_t slash = dir.find_last_of(L"\\/");
        if (slash != std::wstring::npos) dir.resize(slash + 1);
        else dir.clear();
    }

    g_logPathW = dir + kLogFileName;
    g_dataDirW = dir + L"TekkenCustomTitleScreen\\";
    g_presetsDirW = g_dataDirW + L"Presets\\";
    g_backupsDirW = g_dataDirW + L"Backups\\";
    g_overlayIniPathW = g_dataDirW + L"overlay.ini";
    const std::wstring legacyIni = dir + kIniFileName;

    g_activeSteamId64 = DetectActiveSteamId64();
    g_activeSteamName = DetectActiveSteamPersonaName();
    if (g_activeSteamId64 != 0) {
        wchar_t profileIniName[128]{};
        std::swprintf(profileIniName, std::size(profileIniName), L"TekkenCustomTitleScreen_%llu.ini",
            static_cast<unsigned long long>(g_activeSteamId64));
        g_iniPathW = dir + profileIniName;
    }
    else {
        g_iniPathW = legacyIni;
    }
}

static float ReadIniFloat(const wchar_t* sec, const wchar_t* key, float defVal, const wchar_t* path) {
    wchar_t buf[64]{};
    GetPrivateProfileStringW(sec, key, L"", buf, 64, path);
    if (buf[0] == L'\0') return defVal;
    wchar_t* endPtr = nullptr;
    const float v = std::wcstof(buf, &endPtr);
    if (endPtr == buf || !std::isfinite(v)) return defVal;
    return v;
}

static void WriteIniInt(const wchar_t* sec, const wchar_t* key, int val, const wchar_t* path) {
    wchar_t buf[32]{};
    std::swprintf(buf, 32, L"%d", val);
    WritePrivateProfileStringW(sec, key, buf, path);
}

static void WriteIniFloat(const wchar_t* sec, const wchar_t* key, float val, const wchar_t* path) {
    wchar_t buf[48]{};
    std::swprintf(buf, 48, L"%.3f", val);
    WritePrivateProfileStringW(sec, key, buf, path);
}

static bool EnsureDirRecursive(const std::wstring& rawPath) {
    if (rawPath.empty()) return false;
    std::wstring path = rawPath;
    for (wchar_t& ch : path) {
        if (ch == L'/') ch = L'\\';
    }
    while (!path.empty() && path.back() == L'\\') {
        path.pop_back();
    }
    if (path.empty()) return false;

    DWORD attr = GetFileAttributesW(path.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES) {
        return (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
    }

    std::wstring cur;
    cur.reserve(path.size());
    for (size_t i = 0; i < path.size(); ++i) {
        cur.push_back(path[i]);
        const bool atSep = (path[i] == L'\\');
        const bool atEnd = (i + 1 == path.size());
        if (!atSep && !atEnd) continue;

        std::wstring check = cur;
        if (!check.empty() && check.back() == L'\\') check.pop_back();
        if (check.empty() || (check.size() == 2 && check[1] == L':')) continue;
        if (check.size() >= 2 && check[0] == L'\\' && check[1] == L'\\' &&
            check.find(L'\\', 2) == std::wstring::npos) continue;

        DWORD cAttr = GetFileAttributesW(check.c_str());
        if (cAttr == INVALID_FILE_ATTRIBUTES) {
            if (!CreateDirectoryW(check.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
                return false;
            }
        }
        else if ((cAttr & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            return false;
        }
    }
    return true;
}

struct OverlayState {
    bool  showOnLaunch = true;
    bool  hasSavedPos = false;
    float posX = 0.0f;
    float posY = 0.0f;
};

static std::mutex        g_overlayStateMutex;
static OverlayState      g_overlayState;
static std::atomic<bool> g_overlayAutoShowConsumed{ false };

static OverlayState GetOverlayStateCopy() {
    std::lock_guard<std::mutex> lock(g_overlayStateMutex);
    return g_overlayState;
}

static void SaveOverlayIni(const OverlayState& st) {
    if (g_overlayIniPathW.empty()) return;
    std::lock_guard<std::mutex> diskLock(g_diskWriteMutex);
    EnsureDirRecursive(g_dataDirW);
    const wchar_t* p = g_overlayIniPathW.c_str();
    WriteIniInt(L"Overlay", L"ShowOnLaunch", st.showOnLaunch ? 1 : 0, p);
    WriteIniInt(L"Overlay", L"HasSavedPos", st.hasSavedPos ? 1 : 0, p);
    WriteIniFloat(L"Overlay", L"PosX", st.posX, p);
    WriteIniFloat(L"Overlay", L"PosY", st.posY, p);
}

static void LoadOverlayIni() {
    if (g_overlayIniPathW.empty()) return;
    const wchar_t* p = g_overlayIniPathW.c_str();
    if (GetFileAttributesW(p) == INVALID_FILE_ATTRIBUTES) return;

    OverlayState st;
    st.showOnLaunch = GetPrivateProfileIntW(L"Overlay", L"ShowOnLaunch", 1, p) != 0;
    st.hasSavedPos = GetPrivateProfileIntW(L"Overlay", L"HasSavedPos", 0, p) != 0;
    st.posX = ReadIniFloat(L"Overlay", L"PosX", 0.0f, p);
    st.posY = ReadIniFloat(L"Overlay", L"PosY", 0.0f, p);
    {
        std::lock_guard<std::mutex> lock(g_overlayStateMutex);
        g_overlayState = st;
    }
}

static void SaveConfigToDiskNow() {
    Config snap;
    {
        std::lock_guard<std::mutex> lock(g_cfgMutex);
        snap = g_cfg;
    }
    std::lock_guard<std::mutex> diskLock(g_diskWriteMutex);
    const wchar_t* p = g_iniPathW.c_str();
    WriteIniInt(L"Settings", L"ScopeMode", snap.scopeMode, p);
    WriteIniInt(L"Settings", L"FighterId", snap.fighterId, p);
    WriteIniInt(L"Settings", L"CostumeCategory", snap.costumeCategory, p);
    WriteIniInt(L"Settings", L"PresetCostumeType", snap.presetCostumeType, p);
    WriteIniInt(L"Settings", L"CustomSlotIndex", snap.customSlotIndex, p);
    WriteIniInt(L"Settings", L"SharedSlotIndex", snap.sharedSlotIndex, p);
    WriteIniInt(L"Settings", L"SelectedCamera", snap.selectedCamera, p);
    WriteIniInt(L"Settings", L"PreventIdleTimeout", snap.preventIdleTimeout ? 1 : 0, p);
    WriteIniInt(L"Settings", L"HideTitleUI", snap.hideTitleUI ? 1 : 0, p);
    WriteIniInt(L"Settings", L"BlockTitleInputs", snap.blockTitleInputs ? 1 : 0, p);
    WriteIniInt(L"Settings", L"IgnoreUnfocusedInputs", snap.ignoreUnfocusedInputs ? 1 : 0, p);
    WriteIniInt(L"Settings", L"CharSortMode", snap.charSortMode, p);
    WriteIniInt(L"Settings", L"CharSortDesc", snap.charSortDesc ? 1 : 0, p);

    WriteIniInt(L"Settings", L"ConfigSchemaVersion", 8, p);
    WriteIniInt(L"Settings", L"KeybindsConfigured", snap.keybindsConfigured ? 1 : 0, p);
    WriteIniInt(L"Settings", L"MenuKey", snap.menuBind.vk, p);
    WriteIniInt(L"Settings", L"MenuMods", snap.menuBind.mods, p);
    WriteIniInt(L"Settings", L"CycleCameraKey", snap.cycleCameraBind.vk, p);
    WriteIniInt(L"Settings", L"CycleCameraMods", snap.cycleCameraBind.mods, p);
    WriteIniInt(L"Settings", L"EnableCycleCameraKeybind", snap.enableCycleCameraBind ? 1 : 0, p);
    WriteIniInt(L"Settings", L"ToggleIdleKey", snap.toggleIdleBind.vk, p);
    WriteIniInt(L"Settings", L"ToggleIdleMods", snap.toggleIdleBind.mods, p);
    WriteIniInt(L"Settings", L"EnableToggleIdleKeybind", snap.enableToggleIdleBind ? 1 : 0, p);
    WriteIniInt(L"Settings", L"ToggleHideUIKey", snap.toggleHideUIBind.vk, p);
    WriteIniInt(L"Settings", L"ToggleHideUIMods", snap.toggleHideUIBind.mods, p);
    WriteIniInt(L"Settings", L"EnableToggleHideUIKeybind", snap.enableToggleHideUIBind ? 1 : 0, p);
    WriteIniInt(L"Settings", L"RollRandomKey", snap.rollRandomBind.vk, p);
    WriteIniInt(L"Settings", L"RollRandomMods", snap.rollRandomBind.mods, p);
    WriteIniInt(L"Settings", L"EnableRollRandomKeybind", snap.enableRollRandomBind ? 1 : 0, p);
    WriteIniInt(L"Settings", L"PrevCharKey", snap.prevCharBind.vk, p);
    WriteIniInt(L"Settings", L"PrevCharMods", snap.prevCharBind.mods, p);
    WriteIniInt(L"Settings", L"EnablePrevCharKeybind", snap.enablePrevCharBind ? 1 : 0, p);
    WriteIniInt(L"Settings", L"NextCharKey", snap.nextCharBind.vk, p);
    WriteIniInt(L"Settings", L"NextCharMods", snap.nextCharBind.mods, p);
    WriteIniInt(L"Settings", L"EnableNextCharKeybind", snap.enableNextCharBind ? 1 : 0, p);
    WriteIniInt(L"Settings", L"PrevOutfitKey", snap.prevOutfitBind.vk, p);
    WriteIniInt(L"Settings", L"PrevOutfitMods", snap.prevOutfitBind.mods, p);
    WriteIniInt(L"Settings", L"EnablePrevOutfitKeybind", snap.enablePrevOutfitBind ? 1 : 0, p);
    WriteIniInt(L"Settings", L"NextOutfitKey", snap.nextOutfitBind.vk, p);
    WriteIniInt(L"Settings", L"NextOutfitMods", snap.nextOutfitBind.mods, p);
    WriteIniInt(L"Settings", L"EnableNextOutfitKeybind", snap.enableNextOutfitBind ? 1 : 0, p);

    WriteIniInt(L"Settings", L"CheckForUpdatesOnLaunch", snap.checkForUpdatesOnLaunch ? 1 : 0, p);
    WriteIniInt(L"Settings", L"KeepOldBackups", snap.keepOldBackups ? 1 : 0, p);

    WriteIniInt(L"Randomize", L"Enabled", snap.randomizeOnBoot ? 1 : 0, p);
    WriteIniInt(L"Randomize", L"ListMode", snap.randomizeListMode, p);
    WriteIniInt(L"Randomize", L"IncludePresets", snap.randomizeIncludePresets ? 1 : 0, p);
    WriteIniInt(L"Randomize", L"IncludeCustom", snap.randomizeIncludeCustom ? 1 : 0, p);
    WriteIniInt(L"Randomize", L"IncludeShared", snap.randomizeIncludeShared ? 1 : 0, p);
    WriteIniInt(L"Randomize", L"FavoritesOnly", snap.randomizeFavoritesOnly ? 1 : 0, p);
    WriteIniInt(L"Randomize", L"FavoriteWeight", std::clamp(snap.randomizeFavoriteWeight, 1, 5), p);
    WriteIniInt(L"Randomize", L"RandomizeCamera", snap.randomizeCameraAngle ? 1 : 0, p);
    WriteIniInt(L"Randomize", L"CameraMask", static_cast<int>(snap.randomizeCameraMask & 0x7Fu), p);
    WriteIniInt(L"Randomize", L"AutoCycleEnabled", snap.autoCycleEnabled ? 1 : 0, p);
    WriteIniFloat(L"Randomize", L"AutoCycleIntervalMin", std::clamp(snap.autoCycleIntervalMin, 0.5f, 30.0f), p);
    WriteIniInt(L"Randomize", L"AutoCycleMode", std::clamp(snap.autoCycleMode, 0, 2), p);
    {
        auto writeIntSet = [&](const wchar_t* sec, const wchar_t* key, const std::unordered_set<int32_t>& s) {
            std::vector<int32_t> sorted(s.begin(), s.end());
            std::sort(sorted.begin(), sorted.end());
            std::wstring out;
            for (int32_t v : sorted) {
                if (!out.empty()) out += L",";
                out += std::to_wstring(v);
            }
            WritePrivateProfileStringW(sec, key, out.c_str(), p);
            };
        auto writeStrSet = [&](const wchar_t* sec, const wchar_t* key, const std::unordered_set<std::string>& s) {
            std::vector<std::string> sorted(s.begin(), s.end());
            std::sort(sorted.begin(), sorted.end());
            std::wstring out;
            for (const auto& ok : sorted) {
                if (!out.empty()) out += L",";
                out += Utf8ToWide(ok);
            }
            WritePrivateProfileStringW(sec, key, out.c_str(), p);
            };
        writeIntSet(L"Randomize", L"Characters", snap.randomizeCharList);
        writeStrSet(L"Randomize", L"Outfits", snap.randomizeOutfitList);
        writeIntSet(L"Favorites", L"Characters", snap.favoriteFighters);
        writeStrSet(L"Favorites", L"Outfits", snap.favoriteOutfits);
    }

    WriteIniInt(L"Overlay", L"ShowStartupBadge", snap.showStartupBadge ? 1 : 0, p);
    WriteIniInt(L"Overlay", L"StartupBadgeSeconds", std::clamp(snap.startupBadgeSeconds, 1, 15), p);
    WriteIniInt(L"Overlay", L"BadgeAnchor", snap.badgeAnchor, p);
    WriteIniInt(L"Overlay", L"BadgePosX", snap.badgeCustomX, p);
    WriteIniInt(L"Overlay", L"BadgePosY", snap.badgeCustomY, p);
    WriteIniInt(L"Overlay", L"ShowStatusToast", snap.showStatusToast ? 1 : 0, p);
    WriteIniInt(L"Overlay", L"StatusToastSeconds", std::clamp(snap.statusToastSeconds, 1, 15), p);
    WriteIniInt(L"Overlay", L"StatusToastAnchor", snap.statusToastAnchor, p);
    WriteIniInt(L"Overlay", L"StatusToastPosX", snap.toastCustomX, p);
    WriteIniInt(L"Overlay", L"StatusToastPosY", snap.toastCustomY, p);

    for (const auto& kv : snap.camProfiles) {
        if (kv.first.empty()) continue;
        const std::wstring sec = L"CamProfile_" + Utf8ToWide(kv.first);
        const auto& cp = kv.second;
        if (!IsDefaultCameraProfile(cp)) {
            WriteIniFloat(sec.c_str(), L"CamHeight", cp.camHeight, p);
            WriteIniFloat(sec.c_str(), L"CamRotation", cp.camRotation, p);
            WriteIniFloat(sec.c_str(), L"CamDistance", cp.camDistance, p);
            WriteIniFloat(sec.c_str(), L"CamHorizontal", cp.camHorizontal, p);
            WriteIniFloat(sec.c_str(), L"Aperture", cp.aperture, p);
            WriteIniFloat(sec.c_str(), L"LightRotation", cp.lightRotation, p);
            WriteIniFloat(sec.c_str(), L"LightHeight", cp.lightHeight, p);
            WriteIniFloat(sec.c_str(), L"LightDistance", cp.lightDistance, p);
            WriteIniFloat(sec.c_str(), L"SceneBrightness", cp.sceneBrightness, p);
            WriteIniFloat(sec.c_str(), L"SkyLightIntensity", cp.skyLightIntensity, p);
            WriteIniFloat(sec.c_str(), L"SmokeOffset", cp.smokeOffset, p);
        }
        else {
            WritePrivateProfileStringW(sec.c_str(), nullptr, nullptr, p);
        }
    }

    for (const auto& kv : snap.charSlotMemory) {
        if (kv.first < 0 || kv.first >= 60) continue;
        wchar_t key[48]{};
        if (kv.second.costumeCategory >= 0 && kv.second.costumeCategory <= 2) {
            std::swprintf(key, 48, L"Cat_%d", kv.first);
            WriteIniInt(L"CharacterSlots", key, kv.second.costumeCategory, p);
        }
        if (kv.second.presetCostumeType >= 0 && kv.second.presetCostumeType < kMaxPresets) {
            std::swprintf(key, 48, L"Preset_%d", kv.first);
            WriteIniInt(L"CharacterSlots", key, kv.second.presetCostumeType, p);
        }
        if (kv.second.customSlotIndex >= 0 && kv.second.customSlotIndex < kMaxCustomSlots) {
            std::swprintf(key, 48, L"Custom_%d", kv.first);
            WriteIniInt(L"CharacterSlots", key, kv.second.customSlotIndex, p);
        }
        if (kv.second.sharedSlotIndex >= 0 && kv.second.sharedSlotIndex < kMaxSharedSlots) {
            std::swprintf(key, 48, L"Shared_%d", kv.first);
            WriteIniInt(L"CharacterSlots", key, kv.second.sharedSlotIndex, p);
        }
    }
}

static void RequestConfigSave() {
    g_pendingConfigSave.store(true, std::memory_order_release);
    if (g_configSaveEvent) SetEvent(g_configSaveEvent);
}

static void FlushPendingConfigSync() {
    if (!g_pendingConfigSave.exchange(false, std::memory_order_acq_rel)) return;
    SaveConfigToDiskNow();
}

static DWORD WINAPI ConfigWriterThread(LPVOID) {
    while (g_running.load(std::memory_order_acquire)) {
        WaitForSingleObject(g_configSaveEvent, 1000);
        if (!g_running.load(std::memory_order_acquire)) break;
        if (g_pendingConfigSave.exchange(false, std::memory_order_acq_rel)) {
            Sleep(150); // Coalesce rapid slider drags
            g_pendingConfigSave.store(false, std::memory_order_relaxed);
            SaveConfigToDiskNow();
        }
        ResetEvent(g_configSaveEvent);
    }
    if (g_pendingConfigSave.exchange(false, std::memory_order_acq_rel)) {
        SaveConfigToDiskNow();
    }
    return 0;
}

static void LoadConfigFromDisk() {
    const wchar_t* p = g_iniPathW.c_str();
    const bool fileExists = (GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES);

    {
        std::lock_guard<std::mutex> lock(g_cfgMutex);
        g_cfg.scopeMode = std::clamp<int>(GetPrivateProfileIntW(L"Settings", L"ScopeMode", static_cast<int>(ScopeMode::FollowMainMenuSettings), p), 0, 1);
        g_cfg.fighterId = static_cast<int>(GetPrivateProfileIntW(L"Settings", L"FighterId", -1, p));
        g_cfg.costumeCategory = std::clamp<int>(GetPrivateProfileIntW(L"Settings", L"CostumeCategory", 0, p), 0, 2);
        g_cfg.presetCostumeType = std::clamp<int>(GetPrivateProfileIntW(L"Settings", L"PresetCostumeType", 0, p), 0, kMaxPresets - 1);
        g_cfg.customSlotIndex = std::clamp<int>(GetPrivateProfileIntW(L"Settings", L"CustomSlotIndex", 0, p), 0, kMaxCustomSlots - 1);
        g_cfg.sharedSlotIndex = std::clamp<int>(GetPrivateProfileIntW(L"Settings", L"SharedSlotIndex", 0, p), 0, kMaxSharedSlots - 1);
        g_cfg.selectedCamera = std::clamp<int>(GetPrivateProfileIntW(L"Settings", L"SelectedCamera", 0, p), 0, kNumCameras - 1);
        g_cfg.preventIdleTimeout = GetPrivateProfileIntW(L"Settings", L"PreventIdleTimeout", 1, p) != 0;
        g_cfg.hideTitleUI = GetPrivateProfileIntW(L"Settings", L"HideTitleUI", 0, p) != 0;
        g_cfg.blockTitleInputs = GetPrivateProfileIntW(L"Settings", L"BlockTitleInputs", 0, p) != 0;
        g_cfg.ignoreUnfocusedInputs = GetPrivateProfileIntW(L"Settings", L"IgnoreUnfocusedInputs", 1, p) != 0;
        const int maxSortMode = kIsTestBuild ? 3 : 1;
        g_cfg.charSortMode = std::clamp<int>(GetPrivateProfileIntW(L"Settings", L"CharSortMode", 0, p), 0, maxSortMode);
        g_cfg.charSortDesc = GetPrivateProfileIntW(L"Settings", L"CharSortDesc", 0, p) != 0;

        const int schemaVer = static_cast<int>(GetPrivateProfileIntW(L"Settings", L"ConfigSchemaVersion", 1, p));
        g_cfg.keybindsConfigured = fileExists && (GetPrivateProfileIntW(L"Settings", L"KeybindsConfigured", 0, p) != 0);
        const int savedMenuKey = static_cast<int>(GetPrivateProfileIntW(L"Settings", L"MenuKey", -1, p));
        const int savedMenuMods = static_cast<int>(GetPrivateProfileIntW(L"Settings", L"MenuMods", MOD_NONE, p));
        if (schemaVer < 2 && savedMenuKey == VK_F2 && savedMenuMods == MOD_LCTRL) {
            g_cfg.menuBind.vk = VK_F2;
            g_cfg.menuBind.mods = MOD_NONE;
        }
        else {
            g_cfg.menuBind.vk = (savedMenuKey > 0) ? savedMenuKey : VK_F2;
            g_cfg.menuBind.mods = (savedMenuKey > 0) ? savedMenuMods : MOD_NONE;
        }

        const int savedCycleKey = static_cast<int>(GetPrivateProfileIntW(L"Settings", L"CycleCameraKey", -1, p));
        const int savedCycleMods = static_cast<int>(GetPrivateProfileIntW(L"Settings", L"CycleCameraMods", MOD_LSHIFT, p));
        g_cfg.cycleCameraBind.vk = (schemaVer >= 3 && savedCycleKey >= 0) ? savedCycleKey : VK_F2;
        g_cfg.cycleCameraBind.mods = (schemaVer >= 3 && savedCycleKey >= 0) ? savedCycleMods : MOD_LSHIFT;

        const int savedIdleKey = static_cast<int>(GetPrivateProfileIntW(L"Settings", L"ToggleIdleKey", -1, p));
        const int savedIdleMods = static_cast<int>(GetPrivateProfileIntW(L"Settings", L"ToggleIdleMods", MOD_LCTRL, p));
        g_cfg.toggleIdleBind.vk = (schemaVer >= 3 && savedIdleKey >= 0) ? savedIdleKey : VK_F2;
        g_cfg.toggleIdleBind.mods = (schemaVer >= 3 && savedIdleKey >= 0) ? savedIdleMods : MOD_LCTRL;

        const int savedHideKey = static_cast<int>(GetPrivateProfileIntW(L"Settings", L"ToggleHideUIKey", -1, p));
        const int savedHideMods = static_cast<int>(GetPrivateProfileIntW(L"Settings", L"ToggleHideUIMods", MOD_LCTRL | MOD_LSHIFT, p));
        if (schemaVer < 5 && savedHideKey == VK_F2 && savedHideMods == MOD_LALT) {
            g_cfg.toggleHideUIBind.vk = VK_F2;
            g_cfg.toggleHideUIBind.mods = MOD_LCTRL | MOD_LSHIFT;
        }
        else {
            g_cfg.toggleHideUIBind.vk = (schemaVer >= 4 && savedHideKey >= 0) ? savedHideKey : VK_F2;
            g_cfg.toggleHideUIBind.mods = (schemaVer >= 4 && savedHideKey >= 0) ? savedHideMods : (MOD_LCTRL | MOD_LSHIFT);
        }

        const int savedRandKey = static_cast<int>(GetPrivateProfileIntW(L"Settings", L"RollRandomKey", -1, p));
        const int savedRandMods = static_cast<int>(GetPrivateProfileIntW(L"Settings", L"RollRandomMods", MOD_LALT | MOD_LSHIFT, p));
        g_cfg.rollRandomBind.vk = (schemaVer >= 6 && savedRandKey >= 0) ? savedRandKey : VK_F2;
        g_cfg.rollRandomBind.mods = (schemaVer >= 6 && savedRandKey >= 0) ? savedRandMods : (MOD_LALT | MOD_LSHIFT);

        g_cfg.prevCharBind.vk = std::max<int>(0, static_cast<int>(GetPrivateProfileIntW(L"Settings", L"PrevCharKey", 0, p)));
        g_cfg.prevCharBind.mods = static_cast<int>(GetPrivateProfileIntW(L"Settings", L"PrevCharMods", MOD_NONE, p));
        g_cfg.nextCharBind.vk = std::max<int>(0, static_cast<int>(GetPrivateProfileIntW(L"Settings", L"NextCharKey", 0, p)));
        g_cfg.nextCharBind.mods = static_cast<int>(GetPrivateProfileIntW(L"Settings", L"NextCharMods", MOD_NONE, p));
        g_cfg.prevOutfitBind.vk = std::max<int>(0, static_cast<int>(GetPrivateProfileIntW(L"Settings", L"PrevOutfitKey", 0, p)));
        g_cfg.prevOutfitBind.mods = static_cast<int>(GetPrivateProfileIntW(L"Settings", L"PrevOutfitMods", MOD_NONE, p));
        g_cfg.nextOutfitBind.vk = std::max<int>(0, static_cast<int>(GetPrivateProfileIntW(L"Settings", L"NextOutfitKey", 0, p)));
        g_cfg.nextOutfitBind.mods = static_cast<int>(GetPrivateProfileIntW(L"Settings", L"NextOutfitMods", MOD_NONE, p));

        g_cfg.enableCycleCameraBind = GetPrivateProfileIntW(L"Settings", L"EnableCycleCameraKeybind", 1, p) != 0;
        g_cfg.enableToggleIdleBind = GetPrivateProfileIntW(L"Settings", L"EnableToggleIdleKeybind", 1, p) != 0;
        g_cfg.enableToggleHideUIBind = GetPrivateProfileIntW(L"Settings", L"EnableToggleHideUIKeybind", 1, p) != 0;
        g_cfg.enableRollRandomBind = GetPrivateProfileIntW(L"Settings", L"EnableRollRandomKeybind", 1, p) != 0;
        g_cfg.enablePrevCharBind = GetPrivateProfileIntW(L"Settings", L"EnablePrevCharKeybind", 1, p) != 0;
        g_cfg.enableNextCharBind = GetPrivateProfileIntW(L"Settings", L"EnableNextCharKeybind", 1, p) != 0;
        g_cfg.enablePrevOutfitBind = GetPrivateProfileIntW(L"Settings", L"EnablePrevOutfitKeybind", 1, p) != 0;
        g_cfg.enableNextOutfitBind = GetPrivateProfileIntW(L"Settings", L"EnableNextOutfitKeybind", 1, p) != 0;

        g_cfg.checkForUpdatesOnLaunch = GetPrivateProfileIntW(L"Settings", L"CheckForUpdatesOnLaunch", 1, p) != 0;
        g_cfg.keepOldBackups = GetPrivateProfileIntW(L"Settings", L"KeepOldBackups", 1, p) != 0;
        {
            wchar_t customUrlBuf[512]{};
            GetPrivateProfileStringW(L"Updates", L"UpdateUrl", L"", customUrlBuf, 512, p);
            g_cfg.customUpdateUrl = WideToUtf8(customUrlBuf);
        }

        g_cfg.randomizeOnBoot = GetPrivateProfileIntW(L"Randomize", L"Enabled", 0, p) != 0;
        g_cfg.randomizeListMode = std::clamp<int>(GetPrivateProfileIntW(L"Randomize", L"ListMode", 0, p), 0, 1);
        g_cfg.randomizeIncludePresets = GetPrivateProfileIntW(L"Randomize", L"IncludePresets", 1, p) != 0;
        g_cfg.randomizeIncludeCustom = GetPrivateProfileIntW(L"Randomize", L"IncludeCustom", 1, p) != 0;
        g_cfg.randomizeIncludeShared = GetPrivateProfileIntW(L"Randomize", L"IncludeShared", 1, p) != 0;
        g_cfg.randomizeFavoritesOnly = GetPrivateProfileIntW(L"Randomize", L"FavoritesOnly", 0, p) != 0;
        g_cfg.randomizeFavoriteWeight = std::clamp<int>(GetPrivateProfileIntW(L"Randomize", L"FavoriteWeight", 1, p), 1, 5);
        g_cfg.randomizeCameraAngle = GetPrivateProfileIntW(L"Randomize", L"RandomizeCamera", 0, p) != 0;
        g_cfg.randomizeCameraMask = static_cast<uint32_t>(GetPrivateProfileIntW(L"Randomize", L"CameraMask", 0x7F, p)) & 0x7Fu;
        if (g_cfg.randomizeCameraMask == 0) g_cfg.randomizeCameraMask = 0x7Fu;
        g_cfg.autoCycleEnabled = GetPrivateProfileIntW(L"Randomize", L"AutoCycleEnabled", 0, p) != 0;
        g_cfg.autoCycleIntervalMin = std::clamp(ReadIniFloat(L"Randomize", L"AutoCycleIntervalMin", 0.5f, p), 0.5f, 30.0f);
        g_cfg.autoCycleMode = std::clamp<int>(GetPrivateProfileIntW(L"Randomize", L"AutoCycleMode", 0, p), 0, 2);

        g_cfg.randomizeCharList.clear();
        g_cfg.randomizeOutfitList.clear();
        g_cfg.favoriteFighters.clear();
        g_cfg.favoriteOutfits.clear();
        {
            auto readIntSet = [&](const wchar_t* sec, const wchar_t* key, std::unordered_set<int32_t>& dst) {
                wchar_t buf[1024]{};
                GetPrivateProfileStringW(sec, key, L"", buf, 1024, p);
                const wchar_t* cur = buf;
                while (cur && *cur) {
                    while (*cur == L',' || *cur == L' ') ++cur;
                    if (!*cur) break;
                    wchar_t* endPtr = nullptr;
                    const long v = std::wcstol(cur, &endPtr, 10);
                    if (endPtr == cur) break;
                    cur = endPtr;
                    if (v >= 0 && v < 128) dst.insert(static_cast<int32_t>(v));
                }
                };
            auto readStrSet = [&](const wchar_t* sec, const wchar_t* key, std::unordered_set<std::string>& dst) {
                std::vector<wchar_t> buf(16384, L'\0');
                GetPrivateProfileStringW(sec, key, L"", buf.data(), static_cast<DWORD>(buf.size()), p);
                const std::string utf8 = WideToUtf8(buf.data());
                size_t pos = 0;
                while (pos < utf8.size()) {
                    size_t comma = utf8.find(',', pos);
                    if (comma == std::string::npos) comma = utf8.size();
                    std::string tok = utf8.substr(pos, comma - pos);
                    while (!tok.empty() && tok.front() == ' ') tok.erase(tok.begin());
                    while (!tok.empty() && tok.back() == ' ') tok.pop_back();
                    if (!tok.empty()) dst.insert(tok);
                    pos = comma + 1;
                }
                };
            readIntSet(L"Randomize", L"Characters", g_cfg.randomizeCharList);
            readStrSet(L"Randomize", L"Outfits", g_cfg.randomizeOutfitList);
            readIntSet(L"Favorites", L"Characters", g_cfg.favoriteFighters);
            readStrSet(L"Favorites", L"Outfits", g_cfg.favoriteOutfits);
        }

        g_cfg.showStartupBadge = GetPrivateProfileIntW(L"Overlay", L"ShowStartupBadge", 1, p) != 0;
        g_cfg.startupBadgeSeconds = std::clamp<int>(static_cast<int>(GetPrivateProfileIntW(L"Overlay", L"StartupBadgeSeconds", 5, p)), 1, 15);
        g_cfg.badgeAnchor = std::clamp<int>(GetPrivateProfileIntW(L"Overlay", L"BadgeAnchor", 0, p), 0, 4);
        g_cfg.badgeCustomX = static_cast<int>(GetPrivateProfileIntW(L"Overlay", L"BadgePosX", -1, p));
        g_cfg.badgeCustomY = static_cast<int>(GetPrivateProfileIntW(L"Overlay", L"BadgePosY", -1, p));
        g_cfg.showStatusToast = GetPrivateProfileIntW(L"Overlay", L"ShowStatusToast", 1, p) != 0;
        g_cfg.statusToastSeconds = std::clamp<int>(static_cast<int>(GetPrivateProfileIntW(L"Overlay", L"StatusToastSeconds", 3, p)), 1, 15);
        g_cfg.statusToastAnchor = std::clamp<int>(GetPrivateProfileIntW(L"Overlay", L"StatusToastAnchor", 0, p), 0, 5);
        g_cfg.toastCustomX = static_cast<int>(GetPrivateProfileIntW(L"Overlay", L"StatusToastPosX", -1, p));
        g_cfg.toastCustomY = static_cast<int>(GetPrivateProfileIntW(L"Overlay", L"StatusToastPosY", -1, p));

        g_cfg.camProfiles.clear();
        if (fileExists) {
            std::vector<wchar_t> secBuf(65536, L'\0');
            DWORD len = GetPrivateProfileSectionNamesW(secBuf.data(), static_cast<DWORD>(secBuf.size()), p);
            if (len >= secBuf.size() - 2) {
                secBuf.assign(262144, L'\0');
                len = GetPrivateProfileSectionNamesW(secBuf.data(), static_cast<DWORD>(secBuf.size()), p);
            }
            const wchar_t* secPtr = secBuf.data();
            static constexpr const wchar_t* kPrefix = L"CamProfile_";
            const size_t prefixLen = std::wcslen(kPrefix);
            while (secPtr && *secPtr) {
                const size_t secLen = std::wcslen(secPtr);
                if (secLen > prefixLen && std::wcsncmp(secPtr, kPrefix, prefixLen) == 0) {
                    const std::string key = WideToUtf8(secPtr + prefixLen);
                    CameraLightingProfile cp{};
                    cp.camHeight = ReadIniFloat(secPtr, L"CamHeight", 0.0f, p);
                    cp.camRotation = ReadIniFloat(secPtr, L"CamRotation", 0.0f, p);
                    cp.camDistance = ReadIniFloat(secPtr, L"CamDistance", 0.0f, p);
                    cp.camHorizontal = ReadIniFloat(secPtr, L"CamHorizontal", 0.0f, p);
                    cp.aperture = std::clamp(ReadIniFloat(secPtr, L"Aperture", 0.0f, p), 0.0f, 22.0f);
                    cp.lightRotation = ReadIniFloat(secPtr, L"LightRotation", 0.0f, p);
                    cp.lightHeight = ReadIniFloat(secPtr, L"LightHeight", 0.0f, p);
                    cp.lightDistance = ReadIniFloat(secPtr, L"LightDistance", 0.0f, p);
                    cp.sceneBrightness = std::clamp(ReadIniFloat(secPtr, L"SceneBrightness", 0.0f, p), -6.0f, 6.0f);
                    cp.skyLightIntensity = std::clamp(ReadIniFloat(secPtr, L"SkyLightIntensity", 30.0f, p), 0.0f, 150.0f);
                    cp.smokeOffset = ReadIniFloat(secPtr, L"SmokeOffset", 0.0f, p);
                    if (!IsDefaultCameraProfile(cp)) {
                        g_cfg.camProfiles[key] = cp;
                    }
                }
                secPtr += secLen + 1;
            }
        }

        g_cfg.charSlotMemory.clear();
        for (int f = 0; f < 60; ++f) {
            wchar_t keyCat[48]{}, keyP[48]{}, keyC[48]{}, keyS[48]{};
            std::swprintf(keyCat, 48, L"Cat_%d", f);
            std::swprintf(keyP, 48, L"Preset_%d", f);
            std::swprintf(keyC, 48, L"Custom_%d", f);
            std::swprintf(keyS, 48, L"Shared_%d", f);
            const int catVal = static_cast<int>(GetPrivateProfileIntW(L"CharacterSlots", keyCat, -1, p));
            const int pVal = static_cast<int>(GetPrivateProfileIntW(L"CharacterSlots", keyP, -1, p));
            const int cVal = static_cast<int>(GetPrivateProfileIntW(L"CharacterSlots", keyC, -1, p));
            const int sVal = static_cast<int>(GetPrivateProfileIntW(L"CharacterSlots", keyS, -1, p));
            if ((catVal >= 0 && catVal <= 2) || (pVal >= 0 && pVal < kMaxPresets) ||
                (cVal >= 0 && cVal < kMaxCustomSlots) || (sVal >= 0 && sVal < kMaxSharedSlots))
            {
                CharacterSlotMemory mem{};
                if (catVal >= 0 && catVal <= 2)          mem.costumeCategory = catVal;
                if (pVal >= 0 && pVal < kMaxPresets)     mem.presetCostumeType = pVal;
                if (cVal >= 0 && cVal < kMaxCustomSlots) mem.customSlotIndex = cVal;
                if (sVal >= 0 && sVal < kMaxSharedSlots) mem.sharedSlotIndex = sVal;
                g_cfg.charSlotMemory[f] = mem;
            }
        }

        SyncFastAtomicsLocked(g_cfg);
        if (!g_cfg.keybindsConfigured) {
            g_firstTimeSetupOpen.store(true, std::memory_order_release);
        }
    }

    if (!fileExists) {
        SaveConfigToDiskNow();
    }
}

// ------------------------- Readable .txt Preset Import / Export -------------------------

struct PresetTxtEntry {
    std::string relPath;      // Relative to g_dataDirW (e.g. "Presets\\Alisa\\Cam 00 - Title Screen\\Alisa_P1_Cam00.txt")
    std::string displayLabel; // Friendly dropdown label
    bool        hasMetadata = false;
    int32_t     fighterId = -1;
    int         camIdx = -1;
    int         camVariant = 0;
};

struct BackupSnapshotEntry {
    std::string folderName;   // e.g. "2026-12-31_02-15-00"
    std::string displayLabel; // e.g. "2026-12-31_02-15-00 (14 presets)"
    int         presetCount = 0;
};

static std::vector<PresetTxtEntry>      g_presetTxtFiles;
static std::string                      g_selectedPresetRelPath;
static std::vector<BackupSnapshotEntry> g_backupSnapshots;
static std::string                      g_selectedBackupFolder;
static bool                             g_presetTxtScanned = false;
static HANDLE                           g_presetsNotifyHandle = nullptr;
static ULONGLONG                        g_presetsRefreshDueMs = 0;

static void ClosePresetsFolderWatcher() {
    if (g_presetsNotifyHandle && g_presetsNotifyHandle != INVALID_HANDLE_VALUE) {
        FindCloseChangeNotification(g_presetsNotifyHandle);
    }
    g_presetsNotifyHandle = nullptr;
    g_presetsRefreshDueMs = 0;
}

static std::string SanitizeFilenameToken(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (unsigned char c : raw) {
        if (std::isalnum(c) || c == '_' || c == '-') out.push_back(static_cast<char>(c));
        else if (c == ' ') out.push_back('_');
    }
    if (out.empty()) out = "Preset";
    return out;
}

static std::string SanitizeFolderName(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (unsigned char c : raw) {
        if (c < 0x20 || c == '<' || c == '>' || c == ':' || c == '"' ||
            c == '/' || c == '\\' || c == '|' || c == '?' || c == '*')
        {
            continue;
        }
        out.push_back(static_cast<char>(c));
    }
    while (!out.empty() && (out.back() == ' ' || out.back() == '.')) {
        out.pop_back();
    }
    size_t lead = 0;
    while (lead < out.size() && out[lead] == ' ') ++lead;
    if (lead > 0) out.erase(0, lead);
    if (out.empty()) out = "Preset";
    return out;
}

static bool IsCameraProfileModified(const CameraLightingProfile& prof) {
    const CameraLightingProfile def{};
    constexpr float kEps = 1e-4f;
    return std::fabs(prof.camHeight - def.camHeight) > kEps ||
        std::fabs(prof.camRotation - def.camRotation) > kEps ||
        std::fabs(prof.camDistance - def.camDistance) > kEps ||
        std::fabs(prof.camHorizontal - def.camHorizontal) > kEps ||
        std::fabs(prof.aperture - def.aperture) > kEps ||
        std::fabs(prof.lightRotation - def.lightRotation) > kEps ||
        std::fabs(prof.lightHeight - def.lightHeight) > kEps ||
        std::fabs(prof.lightDistance - def.lightDistance) > kEps ||
        std::fabs(prof.sceneBrightness - def.sceneBrightness) > kEps ||
        std::fabs(prof.skyLightIntensity - def.skyLightIntensity) > kEps ||
        std::fabs(prof.smokeOffset - def.smokeOffset) > kEps;
}

static bool ParseCamProfileKey(const std::string& key, int32_t& outFighterId, std::string& outSlotTag,
    int& outCamIdx, int& outCam00Variant) {
    // Expected: "<fighterId>_<slotTag>_<camIdx:02d>" or "<fighterId>_<slotTag>_00_v<variant>"
    const size_t u1 = key.find('_');
    if (u1 == std::string::npos || u1 == 0) return false;
    const size_t u2 = key.find('_', u1 + 1);
    if (u2 == std::string::npos || u2 <= u1 + 1) return false;

    const std::string fidStr = key.substr(0, u1);
    const std::string slotStr = key.substr(u1 + 1, u2 - u1 - 1);
    const std::string tail = key.substr(u2 + 1);

    char* endPtr = nullptr;
    const long fid = std::strtol(fidStr.c_str(), &endPtr, 10);
    if (endPtr == fidStr.c_str() || *endPtr != '\0' || fid < 0) return false;

    int camIdx = -1;
    int camVar = 0;
    const size_t uv = tail.find("_v");
    if (uv != std::string::npos) {
        const std::string cStr = tail.substr(0, uv);
        const std::string vStr = tail.substr(uv + 2);
        char* cEnd = nullptr;
        char* vEnd = nullptr;
        camIdx = static_cast<int>(std::strtol(cStr.c_str(), &cEnd, 10));
        camVar = static_cast<int>(std::strtol(vStr.c_str(), &vEnd, 10));
        if (cEnd == cStr.c_str() || *cEnd != '\0' || vEnd == vStr.c_str() || *vEnd != '\0') return false;
    }
    else {
        char* cEnd = nullptr;
        camIdx = static_cast<int>(std::strtol(tail.c_str(), &cEnd, 10));
        if (cEnd == tail.c_str() || *cEnd != '\0') return false;
    }
    if (camIdx < 0 || camIdx >= kNumCameras || camVar < 0) return false;

    outFighterId = static_cast<int32_t>(fid);
    outSlotTag = slotStr;
    outCamIdx = camIdx;
    outCam00Variant = (camIdx == 0) ? camVar : 0;
    return true;
}

static std::string ExtractShortFighterName(const std::string& fighterLabel) {
    std::string shortFighter = fighterLabel;
    const size_t paren = shortFighter.find(" (");
    if (paren != std::string::npos) shortFighter.resize(paren);
    return shortFighter;
}

static std::string BuildPresetRelativePath(const std::string& baseFolder, const std::string& fighterLabel,
    const std::string& slotTag, int camIdx,
    int cam00Variant, bool hasVariants,
    std::string& outFileNameOnly) {
    const int ci = std::clamp(camIdx, 0, kNumCameras - 1);
    const std::string shortFighter = ExtractShortFighterName(fighterLabel);
    const std::string charDir = SanitizeFolderName(shortFighter);
    const std::string camDir = SanitizeFolderName(GetCameraDisplayLabel(ci));

    char camTok[24]{};
    if (ci == 0 && (hasVariants || cam00Variant > 0)) {
        std::snprintf(camTok, sizeof(camTok), "Cam%02d_V%d", ci, cam00Variant + 1);
    }
    else {
        std::snprintf(camTok, sizeof(camTok), "Cam%02d", ci);
    }

    char nameBuf[192]{};
    std::snprintf(nameBuf, sizeof(nameBuf), "%s_%s_%s.txt",
        SanitizeFilenameToken(shortFighter).c_str(),
        SanitizeFilenameToken(slotTag).c_str(),
        camTok);
    outFileNameOnly = nameBuf;

    return baseFolder + "\\" + charDir + "\\" + camDir + "\\" + outFileNameOnly;
}

static void ReadPresetEntryMetadata(const std::wstring& fullPath, PresetTxtEntry& entry) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, fullPath.c_str(), L"r") != 0 || !f) return;

    auto trim = [](std::string s) {
        size_t a = 0;
        while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
        size_t b = s.size();
        while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
        return s.substr(a, b - a);
        };
    auto toLower = [](std::string s) {
        for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
        };

    bool sawFighter = false;
    bool sawCamera = false;
    char lineBuf[512]{};
    while (std::fgets(lineBuf, sizeof(lineBuf), f)) {
        std::string line = trim(lineBuf);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;

        const std::string key = toLower(trim(line.substr(0, eq)));
        std::string val = trim(line.substr(eq + 1));
        const size_t cmt = val.find_first_of("#;");
        if (cmt != std::string::npos) val = trim(val.substr(0, cmt));
        if (val.empty()) continue;

        if (key == "fighterid") {
            entry.fighterId = static_cast<int32_t>(std::strtol(val.c_str(), nullptr, 10));
            sawFighter = true;
        }
        else if (key == "camera") {
            entry.camIdx = static_cast<int>(std::strtol(val.c_str(), nullptr, 10));
            sawCamera = true;
        }
        else if (key == "cameravariant") {
            entry.camVariant = (std::max)(0, static_cast<int>(std::strtol(val.c_str(), nullptr, 10)));
        }
        if (sawFighter && sawCamera && key == "cameravariant") break;
    }
    std::fclose(f);
    entry.hasMetadata = sawFighter && sawCamera;
}

static void ScanPresetDirRecursive(const std::wstring& absDir, const std::string& relPrefix,
    int depthLeft, std::vector<PresetTxtEntry>& outList) {
    if (depthLeft < 0 || absDir.empty()) return;
    DWORD dirAttr = GetFileAttributesW(absDir.c_str());
    if (dirAttr == INVALID_FILE_ATTRIBUTES || (dirAttr & FILE_ATTRIBUTE_DIRECTORY) == 0) return;

    const std::wstring pattern = absDir + L"\\*";
    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) return;

    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        const std::string nameUtf8 = WideToUtf8(fd.cFileName);
        const std::wstring childAbs = absDir + L"\\" + fd.cFileName;
        const std::string childRel = relPrefix.empty() ? nameUtf8 : (relPrefix + "\\" + nameUtf8);

        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (depthLeft > 0) {
                ScanPresetDirRecursive(childAbs, childRel, depthLeft - 1, outList);
            }
        }
        else if (depthLeft == 0) {
            // Only collect .txt files inside Character\Camera\ subfolders
            if (nameUtf8.size() > 4) {
                std::string ext = nameUtf8.substr(nameUtf8.size() - 4);
                for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                if (ext == ".txt") {
                    PresetTxtEntry entry;
                    entry.relPath = childRel;
                    entry.displayLabel = nameUtf8;
                    ReadPresetEntryMetadata(childAbs, entry);
                    outList.push_back(std::move(entry));
                }
            }
        }
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);
}

static int CountTxtFilesRecursive(const std::wstring& absDir, int depthLeft) {
    if (depthLeft < 0 || absDir.empty()) return 0;
    DWORD dirAttr = GetFileAttributesW(absDir.c_str());
    if (dirAttr == INVALID_FILE_ATTRIBUTES || (dirAttr & FILE_ATTRIBUTE_DIRECTORY) == 0) return 0;

    int count = 0;
    const std::wstring pattern = absDir + L"\\*";
    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) return 0;

    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (depthLeft > 0) {
                count += CountTxtFilesRecursive(absDir + L"\\" + fd.cFileName, depthLeft - 1);
            }
        }
        else if (depthLeft == 0) {
            const std::string nameUtf8 = WideToUtf8(fd.cFileName);
            if (nameUtf8.size() > 4) {
                std::string ext = nameUtf8.substr(nameUtf8.size() - 4);
                for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                if (ext == ".txt") ++count;
            }
        }
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);
    return count;
}

static void RefreshPresetTxtFileList() {
    g_presetTxtFiles.clear();
    g_backupSnapshots.clear();
    if (!g_dataDirW.empty()) {
        std::wstring presetsNoTrail = g_presetsDirW;
        while (!presetsNoTrail.empty() && (presetsNoTrail.back() == L'\\' || presetsNoTrail.back() == L'/')) presetsNoTrail.pop_back();
        ScanPresetDirRecursive(presetsNoTrail, "Presets", 2, g_presetTxtFiles);

        std::wstring backupsNoTrail = g_backupsDirW;
        while (!backupsNoTrail.empty() && (backupsNoTrail.back() == L'\\' || backupsNoTrail.back() == L'/')) backupsNoTrail.pop_back();
        DWORD bAttr = GetFileAttributesW(backupsNoTrail.c_str());
        if (bAttr != INVALID_FILE_ATTRIBUTES && (bAttr & FILE_ATTRIBUTE_DIRECTORY)) {
            WIN32_FIND_DATAW fd{};
            HANDLE hFind = FindFirstFileW((backupsNoTrail + L"\\*").c_str(), &fd);
            if (hFind != INVALID_HANDLE_VALUE) {
                do {
                    if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
                    if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                    const std::wstring snapAbs = backupsNoTrail + L"\\" + fd.cFileName;
                    const int cnt = CountTxtFilesRecursive(snapAbs, 2);
                    if (cnt > 0) {
                        BackupSnapshotEntry b;
                        b.folderName = WideToUtf8(fd.cFileName);
                        b.presetCount = cnt;
                        b.displayLabel = b.folderName + " (" + std::to_string(cnt) + (cnt == 1 ? " preset)" : " presets)");
                        g_backupSnapshots.push_back(std::move(b));
                    }
                } while (FindNextFileW(hFind, &fd));
                FindClose(hFind);
            }
        }
    }
    std::sort(g_presetTxtFiles.begin(), g_presetTxtFiles.end(), [](const PresetTxtEntry& a, const PresetTxtEntry& b) {
        return a.relPath < b.relPath;
        });
    std::sort(g_backupSnapshots.begin(), g_backupSnapshots.end(), [](const BackupSnapshotEntry& a, const BackupSnapshotEntry& b) {
        return a.folderName > b.folderName; // Newest timestamp first
        });
    g_presetTxtScanned = true;
}

static void PollPresetsFolderAutoRefresh() {
    if (g_dataDirW.empty()) return;
    if (!g_presetsNotifyHandle) {
        DWORD attr = GetFileAttributesW(g_dataDirW.c_str());
        if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
            std::wstring watchDir = g_dataDirW;
            while (!watchDir.empty() && (watchDir.back() == L'\\' || watchDir.back() == L'/')) watchDir.pop_back();
            HANDLE h = FindFirstChangeNotificationW(
                watchDir.c_str(),
                TRUE,
                FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE
            );
            if (h != INVALID_HANDLE_VALUE) {
                g_presetsNotifyHandle = h;
            }
        }
        return;
    }

    const DWORD waitRes = WaitForSingleObject(g_presetsNotifyHandle, 0);
    if (waitRes == WAIT_OBJECT_0) {
        FindNextChangeNotification(g_presetsNotifyHandle);
        g_presetsRefreshDueMs = GetTickCount64() + 150ull;
    }

    if (g_presetsRefreshDueMs != 0 && GetTickCount64() >= g_presetsRefreshDueMs) {
        g_presetsRefreshDueMs = 0;
        RefreshPresetTxtFileList();
    }
}

static bool PresetFileExists(const std::string& relPath) {
    if (g_dataDirW.empty() || relPath.empty()) return false;
    const std::wstring fullPath = g_dataDirW + Utf8ToWide(relPath);
    const DWORD attr = GetFileAttributesW(fullPath.c_str());
    return (attr != INVALID_FILE_ATTRIBUTES) && ((attr & FILE_ATTRIBUTE_DIRECTORY) == 0);
}

static bool WriteCameraProfileTxtToPath(const std::wstring& fullPath, int32_t fighterId,
    const std::string& fighterLabel, const std::string& slotTag,
    int camIdx, const CameraLightingProfile& prof,
    int cam00Variant = 0, bool hasVariants = false) {
    const size_t slash = fullPath.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return false;
    if (!EnsureDirRecursive(fullPath.substr(0, slash))) return false;

    FILE* f = nullptr;
    if (_wfopen_s(&f, fullPath.c_str(), L"w") != 0 || !f) return false;

    const int ci = std::clamp(camIdx, 0, kNumCameras - 1);
    const std::string camLabel = FormatCameraProfileLabel(ci, cam00Variant, hasVariants);
    std::fprintf(f, "# %s - Camera & Lighting Preset\n", kModDisplayName);
    std::fprintf(f, "# Character: %s | Outfit: %s | Camera: %s\n",
        fighterLabel.c_str(), GetOutfitSlotFriendlyName(slotTag).c_str(), camLabel.c_str());
    std::fprintf(f, "# Edit any value below in a text editor and import it in-game.\n\n");

    std::fprintf(f, "# Compatibility Metadata (OutfitSlot is used for Backup Restore; not locked on single Import)\n");
    std::fprintf(f, "FighterId = %d\n", static_cast<int>(fighterId));
    std::fprintf(f, "Camera = %d\n", ci);
    std::fprintf(f, "CameraVariant = %d  # 0 = Single / Variant 1, 1 = Variant 2, etc.\n", (ci == 0) ? cam00Variant : 0);
    std::fprintf(f, "OutfitSlot = %s\n\n", slotTag.c_str());

    std::fprintf(f, "# Camera Settings\n");
    std::fprintf(f, "CameraHeight = %.1f\n", prof.camHeight);
    std::fprintf(f, "CameraRotation = %.1f\n", prof.camRotation);
    std::fprintf(f, "CameraDistance = %.1f\n", prof.camDistance);
    std::fprintf(f, "CameraHorizontal = %.1f\n", prof.camHorizontal);
    std::fprintf(f, "Aperture = %.1f  # 0.0 = Vanilla\n\n", prof.aperture);

    std::fprintf(f, "# Lighting & Scene Settings\n");
    std::fprintf(f, "LightRotation = %.1f\n", prof.lightRotation);
    std::fprintf(f, "LightHeight = %.1f\n", prof.lightHeight);
    std::fprintf(f, "LightDistance = %.1f\n", prof.lightDistance);
    std::fprintf(f, "SceneBrightness = %.2f\n", prof.sceneBrightness);
    std::fprintf(f, "SkyLightIntensity = %.1f  # 30.0 = Vanilla\n", prof.skyLightIntensity);
    std::fprintf(f, "SmokeOffset = %.1f\n", prof.smokeOffset);

    std::fclose(f);
    return true;
}

static bool ExportCameraProfileToTxt(int32_t fighterId, const std::string& fighterLabel, const std::string& slotTag,
    int camIdx, const CameraLightingProfile& prof, std::string& outFileName,
    int cam00Variant = 0, bool hasVariants = false) {
    if (g_dataDirW.empty()) return false;
    std::string fileNameOnly;
    const std::string relPath = BuildPresetRelativePath("Presets", fighterLabel, slotTag, camIdx, cam00Variant, hasVariants, fileNameOnly);
    const std::wstring fullPath = g_dataDirW + Utf8ToWide(relPath);
    if (!WriteCameraProfileTxtToPath(fullPath, fighterId, fighterLabel, slotTag, camIdx, prof, cam00Variant, hasVariants)) {
        return false;
    }
    outFileName = fileNameOnly;
    g_selectedPresetRelPath = relPath;
    RefreshPresetTxtFileList();
    return true;
}

static std::string GetFighterLabelById(int32_t id);

static int ExportAllModifiedCameraProfilesToBackup(const Config& cfgSnap) {
    if (g_dataDirW.empty()) return -1;

    SYSTEMTIME st{};
    GetLocalTime(&st);
    char tsBuf[64]{};
    std::snprintf(tsBuf, sizeof(tsBuf), "%04u-%02u-%02u_%02u-%02u-%02u",
        static_cast<unsigned>(st.wYear), static_cast<unsigned>(st.wMonth), static_cast<unsigned>(st.wDay),
        static_cast<unsigned>(st.wHour), static_cast<unsigned>(st.wMinute), static_cast<unsigned>(st.wSecond));

    // Pre-check which fighters have >1 Cam 00 variant saved so filenames include _V1/_V2 consistently
    std::unordered_map<std::string, bool> multiVariantMap;
    for (const auto& kv : cfgSnap.camProfiles) {
        int32_t fid = -1;
        std::string slotTag;
        int camIdx = -1;
        int camVar = 0;
        if (ParseCamProfileKey(kv.first, fid, slotTag, camIdx, camVar) && camIdx == 0 && camVar > 0) {
            multiVariantMap[std::to_string(fid) + "_" + slotTag] = true;
        }
    }

    int exportedCount = 0;
    const std::string baseFolder = std::string("Backups\\") + tsBuf;
    for (const auto& kv : cfgSnap.camProfiles) {
        if (!IsCameraProfileModified(kv.second)) continue;
        int32_t fid = -1;
        std::string slotTag;
        int camIdx = -1;
        int camVar = 0;
        if (!ParseCamProfileKey(kv.first, fid, slotTag, camIdx, camVar)) continue;

        const std::string fighterLabel = GetFighterLabelById(fid);
        const bool hasVars = (camIdx == 0) && (multiVariantMap.count(std::to_string(fid) + "_" + slotTag) > 0);
        std::string fileNameOnly;
        const std::string relPath = BuildPresetRelativePath(baseFolder, fighterLabel, slotTag, camIdx, camVar, hasVars, fileNameOnly);
        const std::wstring fullPath = g_dataDirW + Utf8ToWide(relPath);
        if (WriteCameraProfileTxtToPath(fullPath, fid, fighterLabel, slotTag, camIdx, kv.second, camVar, hasVars)) {
            ++exportedCount;
        }
    }
    if (exportedCount > 0) {
        g_selectedBackupFolder = tsBuf;
        RefreshPresetTxtFileList();
    }
    return exportedCount;
}

static bool ImportCameraProfileFromTxt(const std::string& relPath, CameraLightingProfile& outProf,
    bool* outHasMeta = nullptr, int32_t* outFighterId = nullptr,
    int* outCamIdx = nullptr, int* outCamVariant = nullptr,
    std::string* outSlotTag = nullptr) {
    if (g_dataDirW.empty() || relPath.empty()) return false;
    const std::wstring fullPath = g_dataDirW + Utf8ToWide(relPath);
    FILE* f = nullptr;
    if (_wfopen_s(&f, fullPath.c_str(), L"r") != 0 || !f) return false;

    auto trim = [](std::string s) {
        size_t a = 0;
        while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
        size_t b = s.size();
        while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
        return s.substr(a, b - a);
        };
    auto toLower = [](std::string s) {
        for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
        };

    CameraLightingProfile parsed{};
    int matchedKeys = 0;
    bool sawFighter = false;
    bool sawCamera = false;
    int32_t parsedFighterId = -1;
    int parsedCamIdx = -1;
    int parsedCamVar = 0;
    std::string parsedSlotTag;

    char lineBuf[512]{};
    while (std::fgets(lineBuf, sizeof(lineBuf), f)) {
        std::string line = trim(lineBuf);
        if (line.empty()) continue;
        // Also accept "# OutfitSlot = ..." from earlier exports when restoring backups
        if (line[0] == '#' || line[0] == ';') {
            std::string cmtBody = trim(line.substr(1));
            const size_t ceq = cmtBody.find('=');
            if (cmtBody.size() > 10 && ceq != std::string::npos && toLower(trim(cmtBody.substr(0, ceq))) == "outfitslot" && parsedSlotTag.empty()) {
                parsedSlotTag = trim(cmtBody.substr(ceq + 1));
            }
            continue;
        }
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;

        const std::string key = toLower(trim(line.substr(0, eq)));
        std::string val = trim(line.substr(eq + 1));
        const size_t cmt = val.find_first_of("#;");
        if (cmt != std::string::npos) val = trim(val.substr(0, cmt));
        if (val.empty()) continue;

        if (key == "fighterid") { parsedFighterId = static_cast<int32_t>(std::strtol(val.c_str(), nullptr, 10)); sawFighter = true; continue; }
        else if (key == "camera") { parsedCamIdx = static_cast<int>(std::strtol(val.c_str(), nullptr, 10)); sawCamera = true; continue; }
        else if (key == "cameravariant") { parsedCamVar = (std::max)(0, static_cast<int>(std::strtol(val.c_str(), nullptr, 10))); continue; }
        else if (key == "outfitslot") { parsedSlotTag = val; continue; }

        const float fv = std::strtof(val.c_str(), nullptr);
        if (key == "cameraheight" || key == "camheight") { parsed.camHeight = std::clamp(fv, -150.0f, 150.0f); ++matchedKeys; }
        else if (key == "camerarotation" || key == "camrotation") { parsed.camRotation = std::clamp(fv, -180.0f, 180.0f); ++matchedKeys; }
        else if (key == "cameradistance" || key == "camdistance") { parsed.camDistance = std::clamp(fv, -200.0f, 200.0f); ++matchedKeys; }
        else if (key == "camerahorizontal" || key == "camhorizontal") { parsed.camHorizontal = std::clamp(fv, -150.0f, 150.0f); ++matchedKeys; }
        else if (key == "aperture") { parsed.aperture = std::clamp(fv, 0.0f, 22.0f); ++matchedKeys; }
        else if (key == "lightrotation") { parsed.lightRotation = std::clamp(fv, -180.0f, 180.0f); ++matchedKeys; }
        else if (key == "lightheight") { parsed.lightHeight = std::clamp(fv, -150.0f, 150.0f); ++matchedKeys; }
        else if (key == "lightdistance") { parsed.lightDistance = std::clamp(fv, -200.0f, 200.0f); ++matchedKeys; }
        else if (key == "scenebrightness") { parsed.sceneBrightness = std::clamp(fv, -5.0f, 5.0f); ++matchedKeys; }
        else if (key == "skylightintensity") { parsed.skyLightIntensity = std::clamp(fv, 0.0f, 150.0f); ++matchedKeys; }
        else if (key == "smokeoffset") { parsed.smokeOffset = std::clamp(fv, -300.0f, 300.0f); ++matchedKeys; }
    }
    std::fclose(f);
    if (matchedKeys <= 0) return false;
    outProf = parsed;
    if (outHasMeta)    *outHasMeta = sawFighter && sawCamera;
    if (outFighterId)  *outFighterId = parsedFighterId;
    if (outCamIdx)     *outCamIdx = parsedCamIdx;
    if (outCamVariant) *outCamVariant = parsedCamVar;
    if (outSlotTag)    *outSlotTag = parsedSlotTag;
    return true;
}

static int RestoreBackupSnapshot(const std::string& folderName, Config& cfgSnap) {
    if (g_dataDirW.empty() || folderName.empty()) return -1;
    std::wstring snapAbs = g_backupsDirW + Utf8ToWide(folderName);
    while (!snapAbs.empty() && (snapAbs.back() == L'\\' || snapAbs.back() == L'/')) snapAbs.pop_back();

    std::vector<PresetTxtEntry> files;
    ScanPresetDirRecursive(snapAbs, std::string("Backups\\") + folderName, 2, files);
    if (files.empty()) return 0;

    int restoredCount = 0;
    for (const auto& entry : files) {
        CameraLightingProfile prof{};
        bool hasMeta = false;
        int32_t fid = -1;
        int camIdx = -1;
        int camVar = 0;
        std::string slotTag;
        if (!ImportCameraProfileFromTxt(entry.relPath, prof, &hasMeta, &fid, &camIdx, &camVar, &slotTag)) continue;
        if (!hasMeta || fid < 0 || camIdx < 0 || camIdx >= kNumCameras) continue;
        if (slotTag.empty()) slotTag = "P1";
        GetOrCreateCameraProfile(cfgSnap, fid, slotTag, camIdx, (camIdx == 0) ? camVar : 0) = prof;
        ++restoredCount;
    }
    return restoredCount;
}

// ------------------------- Cross-ASI Slot & Mutex Coordination -------------------------

static HANDLE     g_badgeSlotHandle = nullptr;
static int        g_badgeSlotIndex = -1;
static int        g_badgeSlotCorner = -1;
static HANDLE     g_toastSlotHandle = nullptr;
static int        g_toastSlotIndex = -1;
static int        g_toastSlotCorner = -1;
static HANDLE     g_setupSlotHandle = nullptr;
static int        g_setupSlotIndex = -1;
static HANDLE     g_updateSlotHandle = nullptr;
static int        g_updateSlotIndex = -1;
static std::mutex g_rebindLockMutex;
static HANDLE     g_rebindLockHandle = nullptr;

static HANDLE OpenHookInitMutex() {
    wchar_t name[96]{};
    std::swprintf(name, 96, L"Local\\TK8_ASI_HookInitMutex_%lu", GetCurrentProcessId());
    return CreateMutexW(nullptr, FALSE, name);
}

static void ReleaseSlotHandle(HANDLE& h, int& idx, int& corner) {
    if (h) {
        CloseHandle(h);
        h = nullptr;
    }
    idx = -1;
    corner = -1;
}

static int AcquireSlotHandle(int corner, HANDLE& h, int& idx, int& cachedCorner) {
    if (h && cachedCorner == corner && idx >= 0) return idx;
    ReleaseSlotHandle(h, idx, cachedCorner);
    const DWORD pid = GetCurrentProcessId();
    for (int i = 0; i < 16; ++i) {
        wchar_t evName[128]{};
        std::swprintf(evName, 128, L"Local\\TK8_ASI_BadgeSlot_%lu_%d_%d", pid, corner, i);
        SetLastError(0);
        HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, evName);
        if (ev) {
            if (GetLastError() != ERROR_ALREADY_EXISTS) {
                h = ev;
                idx = i;
                cachedCorner = corner;
                return i;
            }
            CloseHandle(ev);
        }
    }
    idx = 0;
    cachedCorner = corner;
    return 0;
}

static void ReleaseNamedSlot(HANDLE& h, int& idx) {
    if (h) {
        CloseHandle(h);
        h = nullptr;
    }
    idx = -1;
}

static int AcquireNamedSlot(const wchar_t* prefix, HANDLE& h, int& idx) {
    if (h && idx >= 0) return idx;
    const DWORD pid = GetCurrentProcessId();
    for (int i = 0; i < 16; ++i) {
        wchar_t evName[128]{};
        std::swprintf(evName, 128, L"Local\\TK8_ASI_%ls_%lu_%d", prefix, pid, i);
        SetLastError(0);
        HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, evName);
        if (ev) {
            if (GetLastError() != ERROR_ALREADY_EXISTS) {
                h = ev;
                idx = i;
                return i;
            }
            CloseHandle(ev);
        }
    }
    idx = 0;
    return 0;
}

static void ReleaseBadgeSlot() { ReleaseSlotHandle(g_badgeSlotHandle, g_badgeSlotIndex, g_badgeSlotCorner); }
static int  AcquireBadgeSlot(int corner) { return AcquireSlotHandle(corner, g_badgeSlotHandle, g_badgeSlotIndex, g_badgeSlotCorner); }
static void ReleaseToastSlot() { ReleaseSlotHandle(g_toastSlotHandle, g_toastSlotIndex, g_toastSlotCorner); }
static int  AcquireToastSlot(int corner) { return AcquireSlotHandle(corner, g_toastSlotHandle, g_toastSlotIndex, g_toastSlotCorner); }
static void ReleaseSetupSlot() { ReleaseNamedSlot(g_setupSlotHandle, g_setupSlotIndex); }
static int  AcquireSetupSlot() { return AcquireNamedSlot(L"SetupSlot", g_setupSlotHandle, g_setupSlotIndex); }
static void ReleaseUpdateSlot() { ReleaseNamedSlot(g_updateSlotHandle, g_updateSlotIndex); }
static int  AcquireUpdateSlot() { return AcquireNamedSlot(L"UpdateSlot", g_updateSlotHandle, g_updateSlotIndex); }

// ------------------------- Event-Driven Save Folder Watcher -------------------------
// Sleeps at 0% CPU via FindFirstChangeNotificationW on %LOCALAPPDATA%\TEKKEN 8\Saved\SaveGames\
// and signals the GameThread only when Tekken 8 actually writes a save file (debounced 250ms).

static HANDLE g_saveWatcherThread = nullptr;

static DWORD WINAPI SaveFolderWatcherThread(LPVOID) {
    wchar_t localAppData[MAX_PATH]{};
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        DebugLog("[SaveWatcher] LOCALAPPDATA not found; save watcher disabled.");
        return 0;
    }

    std::wstring saveDir = std::wstring(localAppData) + L"\\TEKKEN 8\\Saved\\SaveGames";
    HANDLE hNotif = INVALID_HANDLE_VALUE;
    // Wait gracefully if SaveGames directory doesn't exist yet on a brand-new install.
    for (int tries = 0; tries < 30; ++tries) {
        if (g_saveWatcherStopEvent && WaitForSingleObject(g_saveWatcherStopEvent, 0) == WAIT_OBJECT_0) {
            return 0;
        }
        hNotif = FindFirstChangeNotificationW(
            saveDir.c_str(),
            TRUE, // watch SteamID subdirectories
            FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_SIZE
        );
        if (hNotif != INVALID_HANDLE_VALUE) break;
        if (g_saveWatcherStopEvent && WaitForSingleObject(g_saveWatcherStopEvent, 2000) == WAIT_OBJECT_0) {
            return 0;
        }
    }
    if (hNotif == INVALID_HANDLE_VALUE) {
        DebugLog("[SaveWatcher] FindFirstChangeNotificationW failed for SaveGames (err=%lu).", GetLastError());
        return 0;
    }

    DebugLog("[SaveWatcher] Watching SaveGames directory for live save writes (0%% idle CPU).");
    HANDLE handles[2] = { g_saveWatcherStopEvent, hNotif };
    while (true) {
        const DWORD waitRes = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
        if (waitRes == WAIT_OBJECT_0 || waitRes == WAIT_FAILED) {
            break;
        }
        if (waitRes == WAIT_OBJECT_0 + 1) {
            // Drain rapid burst writes from Tekken 8 saving multiple files with a 250ms debounce.
            if (!FindNextChangeNotification(hNotif)) break;
            while (true) {
                const DWORD debRes = WaitForMultipleObjects(2, handles, FALSE, 250);
                if (debRes == WAIT_OBJECT_0 || debRes == WAIT_FAILED) {
                    FindCloseChangeNotification(hNotif);
                    return 0;
                }
                if (debRes == WAIT_OBJECT_0 + 1) {
                    if (!FindNextChangeNotification(hNotif)) {
                        FindCloseChangeNotification(hNotif);
                        return 0;
                    }
                    continue;
                }
                // WAIT_TIMEOUT: 250ms quiet period after the last write burst.
                break;
            }
            g_pendingSaveWatcherRefresh.store(true, std::memory_order_release);
            DebugLog("[SaveWatcher] SaveGames write detected -> queued live slot/option refresh.");
        }
    }

    FindCloseChangeNotification(hNotif);
    return 0;
}

static void StartSaveFolderWatcher() {
    if (g_saveWatcherThread) return;
    if (!g_saveWatcherStopEvent) {
        g_saveWatcherStopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    }
    if (g_saveWatcherStopEvent) {
        g_saveWatcherThread = CreateThread(nullptr, 0, SaveFolderWatcherThread, nullptr, 0, nullptr);
    }
}

static void SetRebindMode(int mode) {
    std::lock_guard<std::mutex> lock(g_rebindLockMutex);
    if (mode != 0) {
        if (!g_rebindLockHandle) {
            wchar_t evName[96]{};
            std::swprintf(evName, 96, L"Local\\TK8_ASI_Rebinding_%lu", GetCurrentProcessId());
            SetLastError(0);
            HANDLE h = CreateEventW(nullptr, TRUE, FALSE, evName);
            if (h) {
                if (GetLastError() == ERROR_ALREADY_EXISTS) {
                    CloseHandle(h);
                    return;
                }
                g_rebindLockHandle = h;
            }
        }
        g_rebindMode.store(mode, std::memory_order_release);
    }
    else {
        g_rebindMode.store(0, std::memory_order_release);
        if (g_rebindLockHandle) {
            CloseHandle(g_rebindLockHandle);
            g_rebindLockHandle = nullptr;
        }
    }
}

static bool IsAnotherModRebinding() {
    {
        std::lock_guard<std::mutex> lock(g_rebindLockMutex);
        if (g_rebindLockHandle) return false;
    }
    wchar_t evName[96]{};
    std::swprintf(evName, 96, L"Local\\TK8_ASI_Rebinding_%lu", GetCurrentProcessId());
    HANDLE h = OpenEventW(SYNCHRONIZE, FALSE, evName);
    if (h) {
        CloseHandle(h);
        return true;
    }
    return false;
}

// ------------------------- In-Game GitHub Releases Update Checker -------------------------

enum class UpdateState : int {
    Idle = 0,
    Checking = 1,
    UpToDate = 2,
    Available = 3,
    Downloading = 4,
    Installed = 5,
    Error = 6
};

struct UpdateInfo {
    UpdateState state = UpdateState::Idle;
    std::string latestVersion;
    std::string changelog;
    std::string downloadUrl;
    std::string releasePageUrl;
    std::string statusMessage;
    std::string backupAsiName;
    std::string backupIniName;
    uint64_t    bytesDownloaded = 0;
    uint64_t    totalBytes = 0;
};

static std::mutex             g_updateMutex;
static UpdateInfo             g_updateInfo;
static std::atomic<bool>      g_updatePopupOpen{ false };
static std::atomic<bool>      g_updateWorkerRunning{ false };
static std::atomic<bool>      g_updateInstalledInSession{ false };
static std::atomic<uint64_t>  g_updateInfoVersion{ 1 };

static std::string ToLowerAscii(std::string s) {
    for (char& c : s) {
        if (static_cast<unsigned char>(c) < 0x80) {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
    }
    return s;
}

static std::string TrimWhitespace(const char* s) {
    if (!s) return {};
    const char* start = s;
    while (*start == ' ' || *start == '\t' || *start == '\r' || *start == '\n') ++start;
    const char* end = start + std::strlen(start);
    while (end > start && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n')) --end;
    return std::string(start, static_cast<size_t>(end - start));
}

static bool IsHttpOrHttpsUrl(const std::string& url, bool allowHttp = true) {
    if (url.size() < 8) return false;
    for (unsigned char c : url) {
        if (c <= 0x20 || c == 0x7F) return false;
    }
    const std::string lower = ToLowerAscii(url.substr(0, 8));
    size_t hostStart = 0;
    if (lower.rfind("https://", 0) == 0) hostStart = 8;
    else if (allowHttp && lower.rfind("http://", 0) == 0) hostStart = 7;
    else return false;
    return url.size() > hostStart && url[hostStart] != '/';
}

static std::wstring GetParentDirW(const std::wstring& fullPath) {
    const size_t slash = fullPath.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return L"";
    return fullPath.substr(0, slash + 1);
}

static std::string NormalizeVersionTag(const std::string& raw) {
    std::string s = TrimWhitespace(raw.c_str());
    if (!s.empty() && (s[0] == 'v' || s[0] == 'V')) s.erase(s.begin());
    return s;
}

static bool ParseSemVer(const std::string& raw, int outParts[3], bool* outHasPrerelease = nullptr) {
    outParts[0] = outParts[1] = outParts[2] = 0;
    if (outHasPrerelease) *outHasPrerelease = false;
    const std::string s = NormalizeVersionTag(raw);
    if (s.empty()) return false;

    int part = 0;
    bool hasDigitsInPart = false;
    bool anyDigits = false;
    for (size_t i = 0; i < s.size() && part < 3; ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (std::isdigit(c)) {
            if (outParts[part] > 100000000) return false;
            outParts[part] = outParts[part] * 10 + static_cast<int>(c - '0');
            hasDigitsInPart = true;
            anyDigits = true;
        }
        else if (c == '.') {
            if (!hasDigitsInPart) return false;
            ++part;
            hasDigitsInPart = false;
        }
        else if (c == '-') {
            if (outHasPrerelease) *outHasPrerelease = true;
            break;
        }
        else {
            break;
        }
    }
    return anyDigits && hasDigitsInPart;
}

static bool IsRemoteVersionNewer(const std::string& remoteVer, const std::string& localVer) {
    int r[3]{}, l[3]{};
    bool rPre = false, lPre = false;
    if (!ParseSemVer(remoteVer, r, &rPre) || !ParseSemVer(localVer, l, &lPre)) return false;
    for (int i = 0; i < 3; ++i) {
        if (r[i] != l[i]) return r[i] > l[i];
    }
    return lPre && !rPre;
}

static bool ParseHex4(const std::string& s, size_t pos, size_t end, uint32_t& outVal) {
    if (pos + 4 > end) return false;
    uint32_t code = 0;
    for (int k = 0; k < 4; ++k) {
        const char hc = s[pos + static_cast<size_t>(k)];
        code <<= 4;
        if (hc >= '0' && hc <= '9') code |= static_cast<uint32_t>(hc - '0');
        else if (hc >= 'a' && hc <= 'f') code |= static_cast<uint32_t>(10 + hc - 'a');
        else if (hc >= 'A' && hc <= 'F') code |= static_cast<uint32_t>(10 + hc - 'A');
        else return false;
    }
    outVal = code;
    return true;
}

static void AppendUtf8Codepoint(std::string& out, uint32_t cp) {
    if (cp < 0x80u) {
        out.push_back(static_cast<char>(cp));
    }
    else if (cp < 0x800u) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
    else if (cp < 0x10000u) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
    else if (cp <= 0x10FFFFu) {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

static bool ExtractJsonStringAt(const std::string& json, size_t startPos, size_t endPos, std::string& outVal, size_t* outEndPos = nullptr) {
    const size_t limit = (endPos < json.size()) ? endPos : json.size();
    if (startPos >= limit || json[startPos] != '"') return false;
    std::string res;
    size_t i = startPos + 1;
    while (i < limit) {
        const char c = json[i++];
        if (c == '"') {
            outVal = std::move(res);
            if (outEndPos) *outEndPos = i;
            return true;
        }
        if (c == '\\' && i < limit) {
            const char esc = json[i++];
            switch (esc) {
            case '"':  res.push_back('"'); break;
            case '\\': res.push_back('\\'); break;
            case '/':  res.push_back('/'); break;
            case 'b':  res.push_back('\b'); break;
            case 'f':  res.push_back('\f'); break;
            case 'n':  res.push_back('\n'); break;
            case 'r':  break;
            case 't':  res.push_back('\t'); break;
            case 'u': {
                uint32_t code = 0;
                if (ParseHex4(json, i, limit, code)) {
                    i += 4;
                    if (code >= 0xD800u && code <= 0xDBFFu &&
                        i + 6 <= limit && json[i] == '\\' && json[i + 1] == 'u') {
                        uint32_t low = 0;
                        if (ParseHex4(json, i + 2, limit, low) && low >= 0xDC00u && low <= 0xDFFFu) {
                            i += 6;
                            code = 0x10000u + (((code - 0xD800u) << 10) | (low - 0xDC00u));
                        }
                    }
                    if (code < 0xD800u || code > 0xDFFFu) {
                        AppendUtf8Codepoint(res, code);
                    }
                }
                break;
            }
            default:
                res.push_back(esc);
                break;
            }
        }
        else if (c != '\r') {
            res.push_back(c);
        }
    }
    return false;
}

static size_t SkipJsonWhitespace(const std::string& json, size_t pos, size_t end) {
    while (pos < end && std::isspace(static_cast<unsigned char>(json[pos]))) ++pos;
    return pos;
}

static size_t SkipJsonString(const std::string& json, size_t pos, size_t end) {
    if (pos >= end || json[pos] != '"') return pos;
    ++pos;
    while (pos < end) {
        const char c = json[pos++];
        if (c == '\\') {
            if (pos < end) ++pos;
        }
        else if (c == '"') {
            return pos;
        }
    }
    return end;
}

static size_t SkipJsonValue(const std::string& json, size_t pos, size_t end) {
    pos = SkipJsonWhitespace(json, pos, end);
    if (pos >= end) return end;
    const char c = json[pos];
    if (c == '"') return SkipJsonString(json, pos, end);
    if (c == '{' || c == '[') {
        int depth = 0;
        while (pos < end) {
            const char ch = json[pos];
            if (ch == '"') { pos = SkipJsonString(json, pos, end); continue; }
            if (ch == '{' || ch == '[') ++depth;
            else if (ch == '}' || ch == ']') {
                --depth;
                ++pos;
                if (depth == 0) return pos;
                continue;
            }
            ++pos;
        }
        return end;
    }
    while (pos < end && json[pos] != ',' && json[pos] != '}' && json[pos] != ']' &&
        !std::isspace(static_cast<unsigned char>(json[pos]))) {
        ++pos;
    }
    return pos;
}

static bool FindJsonObjectFieldValue(
    const std::string& json, size_t objStart, size_t objEnd, const char* targetKey,
    size_t& outValStart, size_t& outValEnd
) {
    size_t p = SkipJsonWhitespace(json, objStart, objEnd);
    if (p >= objEnd || json[p] != '{') return false;
    ++p;
    while (p < objEnd) {
        p = SkipJsonWhitespace(json, p, objEnd);
        if (p >= objEnd || json[p] == '}') return false;
        if (json[p] != '"') return false;

        std::string key;
        size_t afterKey = 0;
        if (!ExtractJsonStringAt(json, p, objEnd, key, &afterKey)) return false;

        p = SkipJsonWhitespace(json, afterKey, objEnd);
        if (p >= objEnd || json[p] != ':') return false;
        p = SkipJsonWhitespace(json, p + 1, objEnd);

        const size_t valStart = p;
        const size_t valEnd = SkipJsonValue(json, valStart, objEnd);
        if (key == targetKey) {
            outValStart = valStart;
            outValEnd = valEnd;
            return true;
        }
        p = SkipJsonWhitespace(json, valEnd, objEnd);
        if (p < objEnd && json[p] == ',') ++p;
    }
    return false;
}

static bool ExtractJsonObjectFieldString(
    const std::string& json, size_t objStart, size_t objEnd, const char* key, std::string& outVal
) {
    size_t valStart = 0, valEnd = 0;
    if (!FindJsonObjectFieldValue(json, objStart, objEnd, key, valStart, valEnd)) return false;
    if (valStart >= valEnd || json[valStart] != '"') return false;
    return ExtractJsonStringAt(json, valStart, valEnd, outVal);
}

static std::string ExtractReleaseAssetDownloadUrl(const std::string& json) {
    size_t assetsStart = 0, assetsEnd = 0;
    if (!FindJsonObjectFieldValue(json, 0, json.size(), "assets", assetsStart, assetsEnd)) return {};
    if (assetsStart >= assetsEnd || json[assetsStart] != '[') return {};

    const std::string wantedLower = ToLowerAscii(kReleaseAssetName);
    std::string fallbackAsiUrl;
    size_t p = assetsStart + 1;
    while (p < assetsEnd) {
        p = SkipJsonWhitespace(json, p, assetsEnd);
        if (p >= assetsEnd || json[p] == ']') break;
        const size_t itemStart = p;
        const size_t itemEnd = SkipJsonValue(json, itemStart, assetsEnd);
        if (itemStart < itemEnd && json[itemStart] == '{') {
            std::string assetName, dlUrl;
            if (ExtractJsonObjectFieldString(json, itemStart, itemEnd, "name", assetName) &&
                ExtractJsonObjectFieldString(json, itemStart, itemEnd, "browser_download_url", dlUrl) &&
                IsHttpOrHttpsUrl(dlUrl, kIsTestBuild)) {
                const std::string nameLower = ToLowerAscii(assetName);
                if (nameLower == wantedLower) return dlUrl;
                if (fallbackAsiUrl.empty() && nameLower.size() >= 4 &&
                    nameLower.compare(nameLower.size() - 4, 4, ".asi") == 0) {
                    fallbackAsiUrl = dlUrl;
                }
            }
        }
        p = SkipJsonWhitespace(json, itemEnd, assetsEnd);
        if (p < assetsEnd && json[p] == ',') ++p;
    }
    return fallbackAsiUrl;
}

static void SetUpdateErrorState(bool isManual, const std::string& err) {
    {
        std::lock_guard<std::mutex> lock(g_updateMutex);
        if (isManual) {
            g_updateInfo.state = UpdateState::Error;
            g_updateInfo.statusMessage = err;
        }
        else {
            g_updateInfo.state = UpdateState::Idle;
            g_updateInfo.statusMessage.clear();
        }
        g_updateInfoVersion.fetch_add(1, std::memory_order_release);
    }
    g_updateWorkerRunning.store(false, std::memory_order_release);
}

static bool WinHttpRequestToMemoryOrFile(
    const std::string& urlUtf8, std::string* outBody, const std::wstring* outFilePath,
    bool trackDownloadProgress, std::string& outError
) {
    if (!IsHttpOrHttpsUrl(urlUtf8, kIsTestBuild)) {
        outError = "Unsupported or invalid update URL scheme.";
        return false;
    }
    const std::wstring urlW = Utf8ToWide(urlUtf8);
    if (urlW.empty()) {
        outError = "Invalid URL.";
        return false;
    }

    URL_COMPONENTSW uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t hostBuf[256]{};
    wchar_t pathBuf[2048]{};
    wchar_t extraBuf[2048]{};
    uc.lpszHostName = hostBuf;
    uc.dwHostNameLength = static_cast<DWORD>(std::size(hostBuf));
    uc.lpszUrlPath = pathBuf;
    uc.dwUrlPathLength = static_cast<DWORD>(std::size(pathBuf));
    uc.lpszExtraInfo = extraBuf;
    uc.dwExtraInfoLength = static_cast<DWORD>(std::size(extraBuf));

    if (!WinHttpCrackUrl(urlW.c_str(), static_cast<DWORD>(urlW.size()), 0, &uc)) {
        outError = "Failed to parse update URL.";
        return false;
    }
    if (uc.nScheme != INTERNET_SCHEME_HTTPS && !(kIsTestBuild && uc.nScheme == INTERNET_SCHEME_HTTP)) {
        outError = "Unsupported URL scheme.";
        return false;
    }

    const bool isHttps = (uc.nScheme == INTERNET_SCHEME_HTTPS);
    const std::wstring host(uc.lpszHostName, uc.dwHostNameLength);
    std::wstring path(uc.lpszUrlPath, uc.dwUrlPathLength);
    if (path.empty()) path = L"/";
    if (uc.dwExtraInfoLength > 0) path.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);

    const std::wstring userAgent = L"TK8-CustomTitleScreen-ASI/" + Utf8ToWide(kModVersion);
    HINTERNET hSession = WinHttpOpen(userAgent.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) {
        outError = "WinHTTP session failed.";
        return false;
    }

    WinHttpSetTimeouts(hSession, 6000, 8000, 10000, 20000);
    DWORD redirectPolicy = kIsTestBuild
        ? WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS
        : WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    WinHttpSetOption(hSession, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy));

    bool ok = false;
    HINTERNET hConnect = WinHttpConnect(hSession, host.c_str(), uc.nPort, 0);
    if (hConnect) {
        const DWORD reqFlags = isHttps ? WINHTTP_FLAG_SECURE : 0;
        HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"GET", path.c_str(), nullptr,
            WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, reqFlags);
        if (hRequest) {
            const wchar_t* headers = outFilePath
                ? L"Accept: application/octet-stream\r\n"
                : L"Accept: application/vnd.github+json\r\n";

            if (WinHttpSendRequest(hRequest, headers, static_cast<DWORD>(-1), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                WinHttpReceiveResponse(hRequest, nullptr)) {
                DWORD statusCode = 0;
                DWORD statusSize = sizeof(statusCode);
                WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                    WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX);

                if (statusCode == 200) {
                    wchar_t lenBuf[64]{};
                    DWORD lenBufBytes = sizeof(lenBuf);
                    uint64_t contentLen = 0;
                    if (WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_CONTENT_LENGTH,
                        WINHTTP_HEADER_NAME_BY_INDEX, lenBuf, &lenBufBytes, WINHTTP_NO_HEADER_INDEX)) {
                        contentLen = std::wcstoull(lenBuf, nullptr, 10);
                    }
                    constexpr uint64_t kMaxDiskDownloadBytes = 64ull * 1024ull * 1024ull;
                    if (outFilePath && contentLen > kMaxDiskDownloadBytes) {
                        outError = "Update file exceeds maximum allowed size.";
                    }
                    else {
                        if (trackDownloadProgress) {
                            std::lock_guard<std::mutex> lock(g_updateMutex);
                            g_updateInfo.bytesDownloaded = 0;
                            g_updateInfo.totalBytes = contentLen;
                            g_updateInfoVersion.fetch_add(1, std::memory_order_release);
                        }

                        HANDLE hFile = INVALID_HANDLE_VALUE;
                        if (outFilePath) {
                            hFile = CreateFileW(outFilePath->c_str(), GENERIC_WRITE, 0, nullptr,
                                CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
                        }

                        if (!outFilePath || hFile != INVALID_HANDLE_VALUE) {
                            bool readOk = true;
                            uint64_t totalRead = 0;
                            std::vector<char> chunk(16384);

                            while (!g_shuttingDown.load(std::memory_order_acquire)) {
                                DWORD avail = 0;
                                if (!WinHttpQueryDataAvailable(hRequest, &avail)) { readOk = false; break; }
                                if (avail == 0) break;

                                DWORD toRead = (avail > chunk.size()) ? static_cast<DWORD>(chunk.size()) : avail;
                                DWORD didRead = 0;
                                if (!WinHttpReadData(hRequest, chunk.data(), toRead, &didRead)) { readOk = false; break; }
                                if (didRead == 0) break;

                                totalRead += didRead;
                                if (outBody) {
                                    if (totalRead > 2u * 1024u * 1024u) {
                                        readOk = false;
                                        outError = "Release response too large.";
                                        break;
                                    }
                                    outBody->append(chunk.data(), didRead);
                                }
                                if (hFile != INVALID_HANDLE_VALUE) {
                                    if (totalRead > kMaxDiskDownloadBytes) {
                                        readOk = false;
                                        outError = "Update download exceeded maximum allowed size.";
                                        break;
                                    }
                                    DWORD written = 0;
                                    if (!WriteFile(hFile, chunk.data(), didRead, &written, nullptr) || written != didRead) {
                                        readOk = false;
                                        outError = "Failed writing temporary update file.";
                                        break;
                                    }
                                }
                                if (trackDownloadProgress) {
                                    std::lock_guard<std::mutex> lock(g_updateMutex);
                                    g_updateInfo.bytesDownloaded = totalRead;
                                    g_updateInfoVersion.fetch_add(1, std::memory_order_release);
                                }
                            }

                            if (hFile != INVALID_HANDLE_VALUE) {
                                if (readOk) FlushFileBuffers(hFile);
                                CloseHandle(hFile);
                            }
                            if (g_shuttingDown.load(std::memory_order_acquire)) {
                                outError = "Download cancelled on shutdown.";
                            }
                            else if (readOk && totalRead > 0 && (contentLen == 0 || totalRead == contentLen)) {
                                ok = true;
                            }
                            else if (outError.empty()) {
                                outError = (contentLen > 0 && totalRead != contentLen)
                                    ? "Download truncated before completion."
                                    : "Download interrupted or empty response.";
                            }
                        }
                        else {
                            outError = "Could not create temporary update file.";
                        }
                    }
                }
                else {
                    char msg[64]{};
                    std::snprintf(msg, sizeof(msg), "Server returned HTTP %lu.", statusCode);
                    outError = msg;
                }
            }
            else {
                outError = "Unable to reach update server.";
            }
            WinHttpCloseHandle(hRequest);
        }
        else {
            outError = "Failed to create HTTP request.";
        }
        WinHttpCloseHandle(hConnect);
    }
    else {
        outError = "Failed to connect to update server.";
    }

    WinHttpCloseHandle(hSession);
    return ok;
}

static void CleanupStaleUpdateFilesOnLaunch() {
    if (g_modulePathW.empty()) return;
    DeleteFileW((g_modulePathW + L".tmp").c_str());
    DeleteFileW((g_modulePathW + L".old_tmp").c_str());

    bool keepBackups = true;
    {
        std::lock_guard<std::mutex> lock(g_cfgMutex);
        keepBackups = g_cfg.keepOldBackups;
    }
    if (keepBackups) return;

    const std::wstring dir = GetParentDirW(g_modulePathW);
    const std::wstring prefixW = Utf8ToWide(kBackupPrefix);
    const std::wstring patterns[2] = {
        dir + prefixW + L"_v*.asi.old",
        dir + prefixW + L"_v*.ini.old"
    };
    for (const auto& pat : patterns) {
        WIN32_FIND_DATAW fd{};
        HANDLE hFind = FindFirstFileW(pat.c_str(), &fd);
        if (hFind != INVALID_HANDLE_VALUE) {
            do {
                if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                    DeleteFileW((dir + fd.cFileName).c_str());
                }
            } while (FindNextFileW(hFind, &fd));
            FindClose(hFind);
        }
    }
}

static DWORD WINAPI UpdateCheckThread(LPVOID param) {
    const bool isManual = (param != nullptr);

    if (g_updateInstalledInSession.load(std::memory_order_acquire)) {
        {
            std::lock_guard<std::mutex> lock(g_updateMutex);
            g_updateInfo.state = UpdateState::Installed;
            g_updateInfo.statusMessage = "Update already installed (v" + g_updateInfo.latestVersion + "). Restart Tekken 8 to apply.";
            g_updateInfoVersion.fetch_add(1, std::memory_order_release);
        }
        g_updateWorkerRunning.store(false, std::memory_order_release);
        return 0;
    }

    std::string targetUrl = kDefaultUpdateApiUrl;
    if constexpr (kIsTestBuild) {
        std::lock_guard<std::mutex> lock(g_cfgMutex);
        if (!g_cfg.customUpdateUrl.empty()) targetUrl = g_cfg.customUpdateUrl;
    }

    std::string body, err;
    if (!WinHttpRequestToMemoryOrFile(targetUrl, &body, nullptr, false, err)) {
        SetUpdateErrorState(isManual, err);
        return 0;
    }

    std::string tagName;
    if (!ExtractJsonObjectFieldString(body, 0, body.size(), "tag_name", tagName) || tagName.empty()) {
        SetUpdateErrorState(isManual, "Invalid release metadata (missing tag_name).");
        return 0;
    }

    std::string changelog;
    ExtractJsonObjectFieldString(body, 0, body.size(), "body", changelog);
    if (changelog.empty()) changelog = "No changelog provided for this release.";

    std::string htmlUrl;
    if (!ExtractJsonObjectFieldString(body, 0, body.size(), "html_url", htmlUrl) ||
        !IsHttpOrHttpsUrl(htmlUrl, kIsTestBuild)) {
        htmlUrl = kDefaultReleasePageUrl;
    }

    const std::string assetUrl = ExtractReleaseAssetDownloadUrl(body);
    const std::string cleanRemote = NormalizeVersionTag(tagName);

    if (IsRemoteVersionNewer(cleanRemote, kModVersion)) {
        {
            std::lock_guard<std::mutex> lock(g_updateMutex);
            g_updateInfo.state = UpdateState::Available;
            g_updateInfo.latestVersion = cleanRemote;
            g_updateInfo.changelog = changelog;
            g_updateInfo.downloadUrl = assetUrl;
            g_updateInfo.releasePageUrl = htmlUrl;
            g_updateInfo.statusMessage = "Update available: v" + cleanRemote;
            g_updateInfo.bytesDownloaded = 0;
            g_updateInfo.totalBytes = 0;
            g_updateInfoVersion.fetch_add(1, std::memory_order_release);
        }
        g_updatePopupOpen.store(true, std::memory_order_release);
    }
    else {
        std::lock_guard<std::mutex> lock(g_updateMutex);
        g_updateInfo.state = UpdateState::UpToDate;
        g_updateInfo.latestVersion = cleanRemote;
        g_updateInfo.statusMessage = "Up to date (v" + std::string(kModVersion) + ")";
        g_updateInfoVersion.fetch_add(1, std::memory_order_release);
    }

    g_updateWorkerRunning.store(false, std::memory_order_release);
    return 0;
}

static bool VerifyDownloadedBinaryHeader(const std::wstring& tmpPath, std::string& outError) {
    HANDLE h = CreateFileW(tmpPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        outError = "Could not open downloaded file for verification.";
        return false;
    }
    LARGE_INTEGER fileSize{};
    const bool gotSize = GetFileSizeEx(h, &fileSize) != 0;
    unsigned char buf[4096]{};
    DWORD bytesRead = 0;
    const bool readOk = ReadFile(h, buf, sizeof(buf), &bytesRead, nullptr) != 0;
    CloseHandle(h);

    const LONGLONG minBytes = kIsTestBuild ? 2 : 4096;
    if (!gotSize || fileSize.QuadPart < minBytes || !readOk || bytesRead < 2 || buf[0] != 'M' || buf[1] != 'Z') {
        outError = "Downloaded file failed PE (MZ) verification.";
        return false;
    }
    if constexpr (!kIsTestBuild) {
        if (bytesRead < sizeof(IMAGE_DOS_HEADER)) {
            outError = "Downloaded file has truncated DOS header.";
            return false;
        }
        IMAGE_DOS_HEADER dos{};
        std::memcpy(&dos, buf, sizeof(dos));
        if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0 ||
            static_cast<size_t>(dos.e_lfanew) + sizeof(DWORD) + sizeof(IMAGE_FILE_HEADER) > bytesRead) {
            outError = "Downloaded file failed PE header layout verification.";
            return false;
        }
        DWORD ntSig = 0;
        IMAGE_FILE_HEADER fileHdr{};
        std::memcpy(&ntSig, buf + dos.e_lfanew, sizeof(ntSig));
        std::memcpy(&fileHdr, buf + dos.e_lfanew + sizeof(DWORD), sizeof(fileHdr));
        if (ntSig != IMAGE_NT_SIGNATURE ||
            fileHdr.Machine != IMAGE_FILE_MACHINE_AMD64 ||
            (fileHdr.Characteristics & IMAGE_FILE_DLL) == 0) {
            outError = "Downloaded file is not a valid x64 DLL/ASI binary.";
            return false;
        }
    }
    return true;
}

static DWORD WINAPI UpdateDownloadThread(LPVOID) {
    if (g_updateInstalledInSession.load(std::memory_order_acquire)) {
        g_updateWorkerRunning.store(false, std::memory_order_release);
        return 0;
    }

    std::string dlUrl, targetVer;
    {
        std::lock_guard<std::mutex> lock(g_updateMutex);
        dlUrl = g_updateInfo.downloadUrl;
        targetVer = g_updateInfo.latestVersion;
        g_updateInfo.state = UpdateState::Downloading;
        g_updateInfo.statusMessage = "Downloading v" + targetVer + "...";
        g_updateInfo.bytesDownloaded = 0;
        g_updateInfo.totalBytes = 0;
        g_updateInfoVersion.fetch_add(1, std::memory_order_release);
    }

    if (dlUrl.empty() || g_modulePathW.empty()) {
        SetUpdateErrorState(true, "Release asset download URL not found.");
        return 0;
    }

    const std::wstring tmpPath = g_modulePathW + L".tmp";
    std::string err;
    if (!WinHttpRequestToMemoryOrFile(dlUrl, nullptr, &tmpPath, true, err)) {
        DeleteFileW(tmpPath.c_str());
        SetUpdateErrorState(true, err);
        return 0;
    }
    if (!VerifyDownloadedBinaryHeader(tmpPath, err)) {
        DeleteFileW(tmpPath.c_str());
        SetUpdateErrorState(true, err);
        return 0;
    }

    bool keepBackups = true;
    {
        std::lock_guard<std::mutex> lock(g_cfgMutex);
        keepBackups = g_cfg.keepOldBackups;
    }

    FlushPendingConfigSync();

    const std::wstring dir = GetParentDirW(g_modulePathW);
    const std::string verTag = NormalizeVersionTag(kModVersion);
    const std::string backupAsiUtf8 = std::string(kBackupPrefix) + "_v" + verTag + ".asi.old";
    const std::string backupIniUtf8 = std::string(kBackupPrefix) + "_v" + verTag + ".ini.old";

    const std::wstring backupAsiPath = keepBackups
        ? (dir + Utf8ToWide(backupAsiUtf8))
        : (g_modulePathW + L".old_tmp");

    if (!MoveFileExW(g_modulePathW.c_str(), backupAsiPath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(tmpPath.c_str());
        SetUpdateErrorState(true, "Failed to rename active .asi (check folder permissions).");
        return 0;
    }

    if (!MoveFileExW(tmpPath.c_str(), g_modulePathW.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        MoveFileExW(backupAsiPath.c_str(), g_modulePathW.c_str(), MOVEFILE_REPLACE_EXISTING);
        DeleteFileW(tmpPath.c_str());
        SetUpdateErrorState(true, "Failed to install downloaded .asi; original restored.");
        return 0;
    }

    bool iniBackedUp = false;
    if (keepBackups && !g_iniPathW.empty()) {
        const std::wstring backupIniPath = dir + Utf8ToWide(backupIniUtf8);
        std::lock_guard<std::mutex> diskLock(g_diskWriteMutex);
        iniBackedUp = (CopyFileW(g_iniPathW.c_str(), backupIniPath.c_str(), FALSE) != 0);
    }

    g_updateInstalledInSession.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(g_updateMutex);
        g_updateInfo.state = UpdateState::Installed;
        g_updateInfo.statusMessage = "Update installed (v" + targetVer + "). Restart Tekken 8 to apply.";
        g_updateInfo.backupAsiName = keepBackups ? backupAsiUtf8 : "";
        g_updateInfo.backupIniName = (keepBackups && iniBackedUp) ? backupIniUtf8 : "";
        g_updateInfoVersion.fetch_add(1, std::memory_order_release);
    }

    g_updateWorkerRunning.store(false, std::memory_order_release);
    return 0;
}

static void StartUpdateCheckAsync(bool isManual) {
    if (g_shuttingDown.load(std::memory_order_acquire)) return;
    if (g_updateWorkerRunning.exchange(true, std::memory_order_acq_rel)) return;
    {
        std::lock_guard<std::mutex> lock(g_updateMutex);
        g_updateInfo.state = UpdateState::Checking;
        g_updateInfo.statusMessage = "Checking for updates...";
        g_updateInfoVersion.fetch_add(1, std::memory_order_release);
    }
    HANDLE h = CreateThread(nullptr, 0, UpdateCheckThread, isManual ? reinterpret_cast<LPVOID>(1) : nullptr, 0, nullptr);
    if (h) CloseHandle(h);
    else SetUpdateErrorState(isManual, "Failed to start update check thread.");
}

static void StartUpdateDownloadAsync() {
    if (g_shuttingDown.load(std::memory_order_acquire)) return;
    if (g_updateInstalledInSession.load(std::memory_order_acquire)) return;
    if (g_updateWorkerRunning.exchange(true, std::memory_order_acq_rel)) return;
    HANDLE h = CreateThread(nullptr, 0, UpdateDownloadThread, nullptr, 0, nullptr);
    if (h) CloseHandle(h);
    else SetUpdateErrorState(true, "Failed to start update download thread.");
}

static const UpdateInfo& GetCachedUpdateInfo() {
    static UpdateInfo s_cached{};
    static uint64_t s_cachedVer = 0;
    const uint64_t curVer = g_updateInfoVersion.load(std::memory_order_acquire);
    if (curVer != s_cachedVer) {
        std::lock_guard<std::mutex> lock(g_updateMutex);
        s_cached = g_updateInfo;
        s_cachedVer = curVer;
    }
    return s_cached;
}

// ------------------------- Key Formatting & Modifiers -------------------------

static bool IsModifierVk(int vk) {
    return vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL ||
        vk == VK_SHIFT || vk == VK_LSHIFT || vk == VK_RSHIFT ||
        vk == VK_MENU || vk == VK_LMENU || vk == VK_RMENU;
}

static int CaptureCurrentModifiers() {
    auto isDown = [](int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; };
    int m = MOD_NONE;
    if (isDown(VK_LCONTROL)) m |= MOD_LCTRL;
    if (isDown(VK_RCONTROL)) m |= MOD_RCTRL;
    if (isDown(VK_LSHIFT))   m |= MOD_LSHIFT;
    if (isDown(VK_RSHIFT))   m |= MOD_RSHIFT;
    if (isDown(VK_LMENU))    m |= MOD_LALT;
    if (isDown(VK_RMENU))    m |= MOD_RALT;
    return m;
}

static std::string VkToString(int vk) {
    if (vk <= 0) return "None";
    if (vk >= VK_F1 && vk <= VK_F24) {
        char buf[8]{};
        std::snprintf(buf, sizeof(buf), "F%d", vk - VK_F1 + 1);
        return buf;
    }
    UINT sc = MapVirtualKeyA(static_cast<UINT>(vk), MAPVK_VK_TO_VSC);
    switch (vk) {
    case VK_INSERT: case VK_DELETE: case VK_HOME: case VK_END:
    case VK_PRIOR: case VK_NEXT: case VK_LEFT: case VK_RIGHT:
    case VK_UP: case VK_DOWN: case VK_DIVIDE: case VK_NUMLOCK:
        sc |= 0x100u;
        break;
    default: break;
    }
    char name[64]{};
    if (sc != 0 && GetKeyNameTextA(static_cast<LONG>(sc << 16), name, sizeof(name)) > 0)
        return name;
    char fallback[16]{};
    std::snprintf(fallback, sizeof(fallback), "VK_%02X", vk);
    return fallback;
}

static std::string KeyBindToString(const KeyBind& kb) {
    if (kb.vk <= 0) return "None";
    std::string s;
    if (kb.mods & (MOD_LCTRL | MOD_RCTRL))   s += "Ctrl + ";
    if (kb.mods & (MOD_LSHIFT | MOD_RSHIFT)) s += "Shift + ";
    if (kb.mods & (MOD_LALT | MOD_RALT))     s += "Alt + ";
    s += VkToString(kb.vk);
    return s;
}

static bool KeyBindMatches(const KeyBind& kb, int vk, int mods) {
    if (kb.vk <= 0 || vk != kb.vk) return false;
    auto norm = [](int m) {
        int out = 0;
        if (m & (MOD_LCTRL | MOD_RCTRL))  out |= MOD_LCTRL;
        if (m & (MOD_LSHIFT | MOD_RSHIFT)) out |= MOD_LSHIFT;
        if (m & (MOD_LALT | MOD_RALT))   out |= MOD_LALT;
        return out;
        };
    return norm(kb.mods) == norm(mods);
}

// ------------------------- Patch-Resistant UE5 Runtime Resolver -------------------------

template <typename T>
struct GObjectsPtrTraits { using PtrType = decltype(std::declval<T&>().operator->()); };

template <typename T>
struct GObjectsPtrTraits<T*> { using PtrType = T*; };

using GObjectsPtr = typename GObjectsPtrTraits<decltype(SDK::UObject::GObjects)>::PtrType;

struct FChunkedArrayHeader {
    uintptr_t Objects;
    uintptr_t PreAllocated;
    int32_t   MaxElements;
    int32_t   NumElements;
    int32_t   MaxChunks;
    int32_t   NumChunks;
};

struct FNamePoolHeader {
    uint64_t Lock;
    uint32_t CurrentBlock;
    uint32_t CurrentByteCursor;
    uint8_t* Blocks[1];
};

static GObjectsPtr      g_gobjects = nullptr;
static FNamePoolHeader* g_namePool = nullptr;
static bool             g_gobjectsMatchedStatic = false;

using ProcessEventFn = void(__fastcall*)(SDK::UObject*, SDK::UFunction*, void*);
static ProcessEventFn oProcessEvent = nullptr;

static constexpr uint32_t kDestroyedObjFlags = 0x00008000u | 0x00010000u;

static bool IsReadableMemory(const void* ptr, size_t size) {
    if (!ptr || size == 0) return false;
    uintptr_t cur = reinterpret_cast<uintptr_t>(ptr);
    if (cur < 0x10000 || cur > UINTPTR_MAX - size) return false;
    const uintptr_t end = cur + size;

    constexpr DWORD kReadableMask = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
        PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;

    while (cur < end) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<const void*>(cur), &mbi, sizeof(mbi)) == 0) return false;
        if (mbi.State != MEM_COMMIT) return false;
        if ((mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0) return false;
        if ((mbi.Protect & kReadableMask) == 0) return false;

        const uintptr_t regionEnd = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        if (regionEnd <= cur) return false;
        cur = regionEnd;
    }
    return true;
}

static inline bool IsLikelyValidPtr(const void* ptr) {
    const uintptr_t p = reinterpret_cast<uintptr_t>(ptr);
    return p >= 0x10000 && p < 0x00007FFFFFFFFFFFULL;
}

static inline bool IsLikelyValidUObjectPtr(const void* ptr) {
    const uintptr_t p = reinterpret_cast<uintptr_t>(ptr);
    return p >= 0x10000 && p < 0x00007FFFFFFFFFFFULL && (p & 0x7u) == 0;
}

static bool IsValidGObjectsCandidate(uintptr_t addr, bool alreadyValidatedHeader = false) {
    if (!alreadyValidatedHeader && !IsReadableMemory(reinterpret_cast<void*>(addr), sizeof(FChunkedArrayHeader)))
        return false;
    const auto* hdr = reinterpret_cast<const FChunkedArrayHeader*>(addr);

    if (hdr->MaxElements < 0x10000 || hdr->MaxElements > 0x2000000) return false;
    if ((hdr->MaxElements % 0x10000) != 0) return false;
    if (hdr->NumElements < 5000 || hdr->NumElements > hdr->MaxElements) return false;
    if (hdr->MaxChunks != (hdr->MaxElements / 0x10000)) return false;
    if (hdr->NumChunks <= 0 || hdr->NumChunks > hdr->MaxChunks) return false;
    if (hdr->NumChunks != ((hdr->NumElements + 0xFFFF) / 0x10000)) return false;

    const size_t ptrTableBytes = static_cast<size_t>(hdr->MaxChunks) * sizeof(uintptr_t);
    if (!IsReadableMemory(reinterpret_cast<void*>(hdr->Objects), ptrTableBytes)) return false;

    const auto* chunks = reinterpret_cast<const uintptr_t*>(hdr->Objects);
    if (!IsReadableMemory(reinterpret_cast<void*>(chunks[0]), 64)) return false;
    if (!IsReadableMemory(reinterpret_cast<void*>(chunks[hdr->NumChunks - 1]), 64)) return false;
    if (hdr->NumChunks < hdr->MaxChunks && chunks[hdr->NumChunks] != 0) return false;

    auto* candidate = reinterpret_cast<GObjectsPtr>(addr);
    SDK::UObject* o0 = candidate->GetByIndex(0);
    if (!IsReadableMemory(o0, sizeof(SDK::UObject))) return false;
    if (!IsReadableMemory(o0->Class, sizeof(SDK::UObject))) return false;
    return true;
}

static bool IsValidFNamePoolCandidate(uintptr_t addr, bool alreadyValidatedHeader = false) {
    if (!alreadyValidatedHeader && !IsReadableMemory(reinterpret_cast<void*>(addr), 0x18))
        return false;
    const auto* hdr = reinterpret_cast<const FNamePoolHeader*>(addr);

    if (hdr->CurrentBlock >= 8192) return false;
    if (hdr->CurrentByteCursor == 0 || hdr->CurrentByteCursor > 0x20000) return false;

    const uint8_t* block0 = hdr->Blocks[0];
    if (!IsReadableMemory(block0, 32)) return false;

    const uint16_t h0 = *reinterpret_cast<const uint16_t*>(block0);
    if ((h0 & 1) != 0 || (h0 >> 6) != 4) return false;
    if (std::memcmp(block0 + 2, "None", 4) != 0) return false;

    const uint16_t h1 = *reinterpret_cast<const uint16_t*>(block0 + 6);
    if ((h1 & 1) != 0 || (h1 >> 6) != 12) return false;
    if (std::memcmp(block0 + 8, "ByteProperty", 12) != 0) return false;

    if (hdr->CurrentBlock > 0) {
        const size_t blocksEndOffset = offsetof(FNamePoolHeader, Blocks) +
            (static_cast<size_t>(hdr->CurrentBlock) + 1) * sizeof(uint8_t*);
        if (!IsReadableMemory(reinterpret_cast<void*>(addr), blocksEndOffset)) return false;
        if (!IsReadableMemory(hdr->Blocks[hdr->CurrentBlock], 16)) return false;
    }
    return true;
}

template <typename Predicate>
static uintptr_t ScanWritableSections(size_t structSize, Predicate pred) {
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    if (!base) return 0;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;

    constexpr DWORD kReadableMask = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
        PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;

    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        if ((sec->Characteristics & IMAGE_SCN_MEM_WRITE) == 0) continue;
        const size_t size = sec->Misc.VirtualSize ? sec->Misc.VirtualSize : sec->SizeOfRawData;
        if (size < structSize) continue;

        uintptr_t cur = base + sec->VirtualAddress;
        const uintptr_t secEnd = cur + size;
        while (cur + structSize <= secEnd) {
            MEMORY_BASIC_INFORMATION mbi{};
            if (VirtualQuery(reinterpret_cast<const void*>(cur), &mbi, sizeof(mbi)) == 0) break;
            const uintptr_t regionEnd = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
            const uintptr_t scanEnd = (regionEnd < secEnd) ? regionEnd : secEnd;
            const bool readable = (mbi.State == MEM_COMMIT) &&
                ((mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) == 0) &&
                ((mbi.Protect & kReadableMask) != 0);

            if (readable && scanEnd >= cur + structSize) {
                const uintptr_t aligned = (cur + 7u) & ~uintptr_t(7u);
                const uintptr_t limit = scanEnd - structSize;
                for (uintptr_t p = aligned; p <= limit; p += 8) {
                    if (pred(p)) return p;
                }
            }
            if (regionEnd <= cur) break;
            cur = regionEnd;
        }
    }
    return 0;
}

static GObjectsPtr FindGObjects() {
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    const uintptr_t staticAddr = base + static_cast<uintptr_t>(SDK::Offsets::GObjects);
    if (IsValidGObjectsCandidate(staticAddr)) {
        g_gobjectsMatchedStatic = true;
        return reinterpret_cast<GObjectsPtr>(staticAddr);
    }

    g_gobjectsMatchedStatic = false;
    const uintptr_t found = ScanWritableSections(sizeof(FChunkedArrayHeader), [](uintptr_t cur) {
        return IsValidGObjectsCandidate(cur, true);
        });
    return reinterpret_cast<GObjectsPtr>(found);
}

static FNamePoolHeader* FindFNamePool() {
    const uintptr_t found = ScanWritableSections(0x18, [](uintptr_t cur) {
        return IsValidFNamePoolCandidate(cur, true);
        });
    return reinterpret_cast<FNamePoolHeader*>(found);
}

static inline uint32_t GetFNameCompIdx(const SDK::FName& name) {
    uint32_t compIdx = 0;
    std::memcpy(&compIdx, &name, sizeof(uint32_t));
    return compIdx;
}

struct DecodedFNameEntry {
    const uint8_t* data = nullptr;
    uint16_t       len = 0;
    bool           isWide = false;
};

static inline bool ReadFNameEntry(const SDK::FName& name, DecodedFNameEntry& out) {
    if (!g_namePool) return false;

    const uint32_t compIdx = GetFNameCompIdx(name);
    const uint32_t blockIdx = compIdx >> 16;
    const uint32_t byteOffset = (compIdx & 0xFFFFu) * 2u;
    const uint32_t curBlock = g_namePool->CurrentBlock;
    if (blockIdx >= 8192 || blockIdx > curBlock) return false;

    const uint32_t blockLimit = (blockIdx == curBlock) ? g_namePool->CurrentByteCursor : 0x20000u;
    if (byteOffset + 2u > blockLimit || blockLimit > 0x20000u) return false;

    const uint8_t* block = g_namePool->Blocks[blockIdx];
    if (!IsLikelyValidPtr(block)) return false;

    const uint8_t* entry = block + byteOffset;
    const uint16_t header = *reinterpret_cast<const uint16_t*>(entry);
    const bool isWide = (header & 1u) != 0;
    const uint16_t len = header >> 6;
    const uint32_t byteLen = static_cast<uint32_t>(len) * (isWide ? 2u : 1u);
    if (byteOffset + 2u + byteLen > blockLimit) return false;

    out.data = entry + 2;
    out.len = len;
    out.isWide = isWide;
    return true;
}

static bool FNameEquals(const SDK::FName& name, const char* target, size_t targetLen) {
    DecodedFNameEntry e{};
    if (!ReadFNameEntry(name, e) || e.len != targetLen) return false;
    if (!e.isWide) return std::memcmp(e.data, target, targetLen) == 0;

    const auto* wideChars = reinterpret_cast<const wchar_t*>(e.data);
    for (size_t i = 0; i < targetLen; ++i) {
        if (wideChars[i] != static_cast<wchar_t>(static_cast<unsigned char>(target[i]))) return false;
    }
    return true;
}

static bool FNameEqualsCI(const SDK::FName& name, const char* target, size_t targetLen) {
    DecodedFNameEntry e{};
    if (!ReadFNameEntry(name, e) || e.len != targetLen) return false;
    auto toLowerAscii = [](uint32_t c) -> uint32_t {
        return (c >= 'A' && c <= 'Z') ? (c - 'A' + 'a') : c;
        };
    if (!e.isWide) {
        for (size_t i = 0; i < targetLen; ++i) {
            if (toLowerAscii(e.data[i]) != toLowerAscii(static_cast<unsigned char>(target[i]))) return false;
        }
        return true;
    }

    const auto* wideChars = reinterpret_cast<const wchar_t*>(e.data);
    for (size_t i = 0; i < targetLen; ++i) {
        if (toLowerAscii(static_cast<uint32_t>(wideChars[i])) != toLowerAscii(static_cast<unsigned char>(target[i]))) return false;
    }
    return true;
}

static bool FNameStartsWith(const SDK::FName& name, const char* prefix, size_t prefixLen) {
    DecodedFNameEntry e{};
    if (!ReadFNameEntry(name, e) || e.len < prefixLen) return false;
    if (!e.isWide) return std::memcmp(e.data, prefix, prefixLen) == 0;

    const auto* wideChars = reinterpret_cast<const wchar_t*>(e.data);
    for (size_t i = 0; i < prefixLen; ++i) {
        if (wideChars[i] != static_cast<wchar_t>(static_cast<unsigned char>(prefix[i]))) return false;
    }
    return true;
}

static std::string FNameToStdString(const SDK::FName& name) {
    DecodedFNameEntry e{};
    if (!ReadFNameEntry(name, e)) return {};
    if (!e.isWide) return std::string(reinterpret_cast<const char*>(e.data), e.len);
    std::wstring w(reinterpret_cast<const wchar_t*>(e.data), e.len);
    return WideToUtf8(w);
}

template <size_t N>
static bool ObjNameEquals(const SDK::UObject* obj, const char(&literal)[N]) {
    if (!IsLikelyValidUObjectPtr(obj)) return false;
    if (g_namePool) return FNameEquals(obj->Name, literal, N - 1);
    if (g_gobjectsMatchedStatic) return obj->GetName() == literal;
    return false;
}

static std::string GetObjNameSafe(const SDK::UObject* obj) {
    if (!IsLikelyValidUObjectPtr(obj)) return "<null>";
    if (g_namePool) return FNameToStdString(obj->Name);
    if (g_gobjectsMatchedStatic) return obj->GetName();
    return "<unknown>";
}

static bool IsUObjectAliveNoPE(const SDK::UObject* obj, int32_t idx) {
    if (!IsLikelyValidUObjectPtr(obj) || idx < 0 || !g_gobjects) return false;
    if (idx >= g_gobjects->Num()) return false;
    if (g_gobjects->GetByIndex(idx) != obj) return false;
    if (!IsLikelyValidUObjectPtr(obj->Class)) return false;

    const SDK::UObject* cur = obj;
    for (int depth = 0; depth < 8 && cur; ++depth) {
        if (!IsLikelyValidUObjectPtr(cur)) return false;
        if ((static_cast<uint32_t>(cur->Flags) & kDestroyedObjFlags) != 0) return false;
        cur = cur->Outer;
    }
    return true;
}

static bool IsLiveObject(const SDK::UObject* obj) {
    if (!IsLikelyValidUObjectPtr(obj) || !g_gobjects) return false;
    return IsUObjectAliveNoPE(obj, obj->Index);
}

static bool IsObjectA(const SDK::UObject* obj, const SDK::UClass* targetClass) {
    if (!IsLikelyValidUObjectPtr(obj) || !IsLikelyValidUObjectPtr(targetClass)) return false;
    if (!IsLikelyValidUObjectPtr(obj->Class)) return false;
    return obj->IsA(const_cast<SDK::UClass*>(targetClass));
}

template <typename T>
struct SafeObjRef {
    T* ptr = nullptr;
    int32_t idx = -1;

    void Set(T* obj) {
        if (IsLikelyValidUObjectPtr(obj)) {
            ptr = obj;
            idx = obj->Index;
        }
        else {
            Clear();
        }
    }

    void Clear() {
        ptr = nullptr;
        idx = -1;
    }

    bool IsAliveFast() const {
        return IsUObjectAliveNoPE(static_cast<const SDK::UObject*>(ptr), idx);
    }

    T* Resolve() const {
        return IsAliveFast() ? ptr : nullptr;
    }
};

// Dynamic FProperty reflection: zero hardcoded Blueprint property offsets!
static int32_t FindPropertyOffset(SDK::UStruct* st, const char* propName) {
    if (!IsLikelyValidUObjectPtr(st) || !propName) return -1;
    const size_t nameLen = std::strlen(propName);

    SDK::UStruct* curStruct = st;
    for (int depth = 0; depth < 32 && IsLikelyValidUObjectPtr(curStruct); ++depth) {
        SDK::FField* field = curStruct->ChildProperties;
        for (int guard = 0; guard < 512 && IsLikelyValidPtr(field); ++guard) {
            if (g_namePool) {
                if (FNameEqualsCI(field->Name, propName, nameLen)) {
                    return static_cast<SDK::FProperty*>(field)->Offset;
                }
            }
            field = field->Next;
        }
        curStruct = curStruct->SuperStruct;
    }
    return -1;
}

static int32_t FindAnyPropertyOffset(SDK::UStruct* st, const char* const* names, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        const int32_t off = FindPropertyOffset(st, names[i]);
        if (off >= 0) return off;
    }
    return -1;
}

static void DumpFunctionParamsOnce(SDK::UFunction* fn, const char* tag) {
    if constexpr (!kIsTestBuild) return;
    if (!IsLikelyValidUObjectPtr(fn)) return;
    static std::vector<SDK::UFunction*> s_dumped;
    for (SDK::UFunction* prev : s_dumped) {
        if (prev == fn) return;
    }
    s_dumped.push_back(fn);

    std::string summary;
    int count = 0;
    SDK::FField* field = fn->ChildProperties;
    for (int guard = 0; guard < 64 && IsLikelyValidPtr(field); ++guard) {
        auto* prop = static_cast<SDK::FProperty*>(field);
        const std::string fname = FNameToStdString(field->Name);
        char buf[160]{};
        std::snprintf(buf, sizeof(buf), "%s%s@0x%X(sz=%d,fl=0x%llX)",
            count > 0 ? ", " : "",
            fname.empty() ? "?" : fname.c_str(),
            prop->Offset,
            prop->ElementSize,
            static_cast<unsigned long long>(prop->PropertyFlags));
        summary += buf;
        ++count;
        field = field->Next;
    }
    DebugLog("[FUNC_PARAMS] %s (%d fields): %s", tag ? tag : "?", count, summary.empty() ? "<none>" : summary.c_str());
}

template <typename T>
static bool ReadProp(SDK::UObject* obj, const char* propName, T& outVal) {
    if (!IsLiveObject(obj)) return false;
    const int32_t off = FindPropertyOffset(obj->Class, propName);
    if (off < 0) return false;
    std::memcpy(&outVal, reinterpret_cast<const uint8_t*>(obj) + off, sizeof(T));
    return true;
}

template <typename T>
static bool WriteProp(SDK::UObject* obj, const char* propName, const T& val) {
    if (!IsLiveObject(obj)) return false;
    const int32_t off = FindPropertyOffset(obj->Class, propName);
    if (off < 0) return false;
    std::memcpy(reinterpret_cast<uint8_t*>(obj) + off, &val, sizeof(T));
    return true;
}

// ------------------------- Dynamically Resolved UE5 Classes, CDOs & Functions -------------------------

static SDK::UClass* g_clsTitleWidget = nullptr; // UPolarisUMGTitle
static SDK::UClass* g_clsMainMenuWidget = nullptr; // UPolarisUMGMainMenu
static SDK::UClass* g_clsTitleSwitcher = nullptr; // APolarisTitleCharacterSwithcer
static SDK::UClass* g_clsSoloCharLoad = nullptr; // APolarisSoloCharacterLoadActor
static SDK::UClass* g_clsMoviePlayer = nullptr; // UPolarisMoviePlayer
static SDK::UClass* g_clsSkyLight = nullptr; // ASkyLight
static SDK::UClass* g_clsPostProcessVol = nullptr; // APostProcessVolume
static SDK::UClass* g_clsPolarisNiagara = nullptr; // APolarisNiagaraActor
static SDK::UClass* g_clsCustomizeSlotSel = nullptr; // UPolarisUMGCustomizeSlotSelect

static SDK::UObject* g_cdoKismetSysLib = nullptr; // Default__KismetSystemLibrary
static SDK::UObject* g_cdoKismetTextLib = nullptr; // Default__KismetTextLibrary
static SDK::UObject* g_cdoProfileLib = nullptr; // Default__ProfileBlueprintFunctionLibrary
static SDK::UObject* g_cdoPolarisUmgLib = nullptr; // Default__PolarisUMGFunctionLibrary

static SDK::UFunction* g_fnMakeSoftObjectPath = nullptr;
static SDK::UFunction* g_fnConvSoftObjToRef = nullptr;
static SDK::UFunction* g_fnLoadAssetBlocking = nullptr;
static SDK::UFunction* g_fnConvTextToString = nullptr;
static SDK::UFunction* g_fnGetLocalizeText = nullptr;
static SDK::UFunction* g_fnGetCharStrId = nullptr;
static SDK::UFunction* g_fnGetStringFighterId = nullptr;
static SDK::UFunction* g_fnGetCharShortName = nullptr;
static SDK::UFunction* g_fnGetSlotText = nullptr;
static SDK::UFunction* g_fnReqCharLoad = nullptr;
static SDK::UFunction* g_fnReqCharUnload = nullptr;
static SDK::UFunction* g_fnSoloInMainMenu = nullptr;
static SDK::UFunction* g_fnSoloIsLoaded = nullptr;
static SDK::UFunction* g_fnSoloIsUnLoaded = nullptr;
static SDK::UFunction* g_fnActorGetLoc = nullptr;
static SDK::UFunction* g_fnActorSetLoc = nullptr;
static SDK::UFunction* g_fnActorGetRot = nullptr;
static SDK::UFunction* g_fnActorSetLocRot = nullptr;
static SDK::UFunction* g_fnCineGetComp = nullptr;
static SDK::UFunction* g_fnCineSetAperture = nullptr;
static SDK::UFunction* g_fnSkyLightSetInt = nullptr;
static SDK::UFunction* g_fnWidgetIsInViewport = nullptr;
static SDK::UClass* g_clsPolarisCharActor = nullptr;
static SDK::UFunction* g_fnTitleSwitcherSetup = nullptr;

static bool            g_runtimeRefsResolved = false;

// ------------------------- Dynamic Native SetCostumeType & SetCustomizeSlot Hooks -------------------------
// APolarisSoloCharacterLoadActor::RequestCharacterLoad ignores its costumetype_id parameter
// and hardcodes 0x37 (55) when calling native SetCostumeType(matchInfo, 0, 55), followed
// immediately by SetCustomizeSlot(matchInfo, 0, customizeslot_id).
// We dynamically locate both functions by following RequestCharacterLoad's UFunction::ExecFunction
// -> C++ body -> `lea r8d, [rdx+0x37]; ...; call SetCostumeType` -> `call SetCustomizeSlot` (zero hardcoded RVAs).

using FnNativeSetPlayerInt = void(__fastcall*)(void* matchInfo, int32_t playerIdx, int32_t val);
static FnNativeSetPlayerInt    oNativeSetCostumeType = nullptr;
static FnNativeSetPlayerInt    oNativeSetCustomizeSlot = nullptr;
static void* g_nativeSetCustomizeSlotAddr = nullptr;

static constexpr int32_t       kNoSlotOverride = -999;
static std::atomic<int32_t>    g_overrideNativeCostumeType{ -1 };
static std::atomic<int32_t>    g_overrideNativeCustomizeSlot{ kNoSlotOverride };

static void __fastcall hkNativeSetCostumeType(void* matchInfo, int32_t playerIdx, int32_t costumeType) {
    if (playerIdx == 0) {
        if (g_hasEnteredMainMenuEver.load(std::memory_order_acquire)) {
            g_overrideNativeCostumeType.store(-1, std::memory_order_release);
        }
        else {
            const int32_t ov = g_overrideNativeCostumeType.exchange(-1, std::memory_order_acq_rel);
            if (ov >= 0) {
                DebugLog("[COSTUME_HOOK] Overrode SetCostumeType(0, %d) -> %d", costumeType, ov);
                costumeType = ov;
            }
            else {
                DebugLog("[COSTUME_HOOK] Vanilla SetCostumeType(0, %d)", costumeType);
            }
        }
    }
    if (oNativeSetCostumeType) {
        oNativeSetCostumeType(matchInfo, playerIdx, costumeType);
    }
}

static std::atomic<bool>       g_pathACustomSavesReady{ false };
static std::atomic<bool>       g_bootCustomSlotUsedReady{ false };
static bool                    g_bootEarlyApplied = false;

using FnNativeTitleSetupData = void(__fastcall*)(SDK::UObject* self);
static FnNativeTitleSetupData  oNativeTitleSetupData = nullptr;
static void* g_nativeTitleSetupDataAddr = nullptr;

static void OnTitleSetupDataPost(SDK::UObject* self);

static void __fastcall hkNativeTitleSetupData(SDK::UObject* self) {
    if (oNativeTitleSetupData) {
        oNativeTitleSetupData(self);
    }
    OnTitleSetupDataPost(self);
}

static void __fastcall hkNativeSetCustomizeSlot(void* matchInfo, int32_t playerIdx, int32_t slotId) {
    if (playerIdx == 0) {
        if (g_hasEnteredMainMenuEver.load(std::memory_order_acquire)) {
            g_overrideNativeCustomizeSlot.store(kNoSlotOverride, std::memory_order_release);
        }
        else {
            const int32_t ov = g_overrideNativeCustomizeSlot.exchange(kNoSlotOverride, std::memory_order_acq_rel);
            if (ov != kNoSlotOverride) {
                if (ov >= 0) {
                    g_bootCustomSlotUsedReady.store(g_pathACustomSavesReady.load(std::memory_order_acquire), std::memory_order_release);
                }
                DebugLog("[COSTUME_HOOK] Overrode SetCustomizeSlot(0, %d) -> %d (pathAReady=%d)",
                    slotId, ov, g_pathACustomSavesReady.load(std::memory_order_relaxed) ? 1 : 0);
                slotId = ov;
            }
            else {
                DebugLog("[COSTUME_HOOK] Vanilla SetCustomizeSlot(0, %d)", slotId);
            }
        }
    }
    if (oNativeSetCustomizeSlot) {
        oNativeSetCustomizeSlot(matchInfo, playerIdx, slotId);
    }
}

// ============================================================================
// Path A: Dynamic, Patch-Resistant Read-Only Customize Save Loader
// ============================================================================
// Tekken 8 normally defers decrypting customize_save_data_0..4 until Main Menu.
// We dynamically resolve Tekken 8's own CustomizeSaveData manager singleton,
// SaveGameSystem singleton, and LoadCustomizeSaveData layout offsets at runtime
// (zero hardcoded RVAs) and run a non-blocking, strictly READ-ONLY load of
// customize_save_data_0..4 on the Title Screen.

struct PathACustomizeLoader {
    bool      resolved = false;
    bool      started = false;
    bool      done = false;
    bool      failed = false;

    uintptr_t customizeMgrPtrAddr = 0;        // void** (from SetCustomizeSlot)
    uint32_t  mgrGetSlotVtableOff = 0x78;     // vtable offset called by SetCustomizeSlot
    uintptr_t saveGameSysPtrAddr = 0;        // void** (from SaveDecryptor)
    uintptr_t isReqDoneAddr = 0;        // bool(*)(void* req)
    uintptr_t saveDecryptorFnAddr = 0;        // SaveDecryptor wrapper around saveSys->CreateReadReq

    // Layout constants parsed dynamically from LoadCustomizeSaveData:
    uint32_t  file03BufSize = 0x00A44F80;
    uint32_t  fighterSlotStride = 0x000404D0;
    uint32_t  fighterThumbStride = 0x00064028;
    uint32_t  fighterThumbSrcOff = 0x00404D00;
    uint32_t  mgrSlotsOff = 0x00000030;
    uint32_t  mgrThumbsOff = 0x01026D80;
    uint32_t  file4BufSize = 0x00013950;
    uint32_t  mgrFile4HdrOff = 0x01013430;
    uint32_t  mgrFile4BodyOff = 0x01013500;
    uint32_t  file4BodySize = 0x00013880;
    uint32_t  mgrLoadedFlagOff = 0x02927791;
    uint32_t  mgrResultFlagOff = 0x02927792;

    // Dynamically resolved from APolarisTitleCharacterSwithcer::SetupData -> sub0 + .text xref
    uintptr_t titleSetupBodyAddr = 0; // native body of APolarisTitleCharacterSwithcer::SetupData
    uintptr_t optSystemPtrAddr = 0; // global pointer to Options/System save singleton
    uint32_t  optDisplayOff = 0; // struct offset of Main Menu Character Display settings (fighter/costumeType/flags)
    uint32_t  optSlotOff = 0; // struct offset of Main Menu Display Customize Slot
    uintptr_t optGetFighterFn = 0; // uint8(void* disp, uint8 rawFlag)
    uintptr_t optGetCostumeTypeFn = 0; // uint8(void* disp)
    uintptr_t optGetSlotFn = 0; // int8(void* slotStruct)

    // Non-blocking Game Thread state machine
    int                  curFileIdx = 0;
    void* activeReq = nullptr;
    uint64_t             reqStartMs = 0;
    int                  filesLoadedCount = 0;
    uint64_t             earlyRetryAfterMs = 0;
    int                  earlyRetryCount = 0;
    std::vector<uint8_t> ioBuf;

    // Read-only main profile save (for authoritative Shared Slot owners on Title Screen before Main Menu loads it)
    bool                 mainSaveParamsTried = false;
    bool                 mainSaveParamsOk = false;
    uint32_t             mainSaveBufSize = 0;
    uint32_t             mainSaveDstOff = 0;
    uint32_t             mainSaveNameOff = 0;
    uint32_t             mainSaveOwnerTblOff = 0;
    uintptr_t            mainSaveFlagFnAddr = 0;
    bool                 mainSaveFlagResolved = false;
    uint32_t             mainSaveAttemptFlag = 0;
    bool                 hasMainSaveOwnerTable = false;
    uint8_t              mainSaveOwnerTable[80]{}; // 4 shared banks x (10 owner bytes + 10 valid flags)
};

static PathACustomizeLoader g_pathA;

static bool IsWritableMemory(const void* ptr, size_t len) {
    if (!ptr || len == 0) return false;
    uintptr_t cur = reinterpret_cast<uintptr_t>(ptr);
    const uintptr_t end = cur + len;
    if (end < cur) return false;
    while (cur < end) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<const void*>(cur), &mbi, sizeof(mbi)) == 0) return false;
        if (mbi.State != MEM_COMMIT) return false;
        const DWORD prot = mbi.Protect & 0xFF;
        if ((mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0) return false;
        const bool writable = (prot == PAGE_READWRITE || prot == PAGE_WRITECOPY ||
            prot == PAGE_EXECUTE_READWRITE || prot == PAGE_EXECUTE_WRITECOPY);
        if (!writable) return false;
        const uintptr_t regionEnd = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        if (regionEnd <= cur) return false;
        cur = regionEnd;
    }
    return true;
}

static std::mutex g_idlePatchMutex;
static uintptr_t  g_idleIncAddr = 0;
static uint8_t    g_idleIncOrigBytes[2]{};
static bool       g_idlePatchApplied = false;

static void SetIdleTimeoutPatchEnabled(bool preventIdle) {
    std::lock_guard<std::mutex> lock(g_idlePatchMutex);
    if (!g_idleIncAddr || preventIdle == g_idlePatchApplied) return;
    void* target = reinterpret_cast<void*>(g_idleIncAddr);
    DWORD oldProt = 0;
    if (!VirtualProtect(target, 2, PAGE_EXECUTE_READWRITE, &oldProt)) {
        DebugLog("[IDLE_PATCH] VirtualProtect failed (err=%lu)", GetLastError());
        return;
    }
    if (preventIdle) {
        // Patch `inc ebx` (FF C3) -> `xor ebx, ebx` (31 DB) so the 30s idle frame counter
        // stays pinned at 0 while enabled and counts down a fresh 30s if later disabled.
        static constexpr uint8_t kXorEbxEbx[2] = { 0x31, 0xDB };
        std::memcpy(target, kXorEbxEbx, 2);
    }
    else {
        std::memcpy(target, g_idleIncOrigBytes, 2);
    }
    FlushInstructionCache(GetCurrentProcess(), target, 2);
    DWORD dummy = 0;
    VirtualProtect(target, 2, oldProt, &dummy);
    g_idlePatchApplied = preventIdle;
    DebugLog("[IDLE_PATCH] Keep Title Screen Up When Idle -> %s", preventIdle ? "ENABLED (ebx pinned to 0)" : "DISABLED (fresh 30s countdown restored)");
}

// Dynamic 2-byte patch on Tekken 8's Title Screen input-polling loop (`test al, al; jne <startGame>`).
// Blocks ALL game "Press Any Button" inputs (keyboard Enter/Space, mouse, Xbox/DualSense/fightstick)
// cleanly when Block Title Screen Inputs is enabled, while unfocused with Ignore Inputs When Unfocused,
// or while this overlay menu / first-time setup popup is open — without freezing the Title coroutine.
static std::mutex g_titleInputPatchMutex;
static uintptr_t  g_titleDecideJneAddr = 0;
static uint8_t    g_titleDecideOrigBytes[2]{};
static bool       g_titleInputPatchApplied = false;

static void SetTitleInputBlockPatchEnabled(bool blockInput) {
    std::lock_guard<std::mutex> lock(g_titleInputPatchMutex);
    if (!g_titleDecideJneAddr || blockInput == g_titleInputPatchApplied) return;
    void* target = reinterpret_cast<void*>(g_titleDecideJneAddr);
    DWORD oldProt = 0;
    if (!VirtualProtect(target, 2, PAGE_EXECUTE_READWRITE, &oldProt)) {
        DebugLog("[INPUT_PATCH] VirtualProtect failed (err=%lu)", GetLastError());
        return;
    }
    if (blockInput) {
        static constexpr uint8_t kNops2[2] = { 0x90, 0x90 };
        std::memcpy(target, kNops2, 2);
    }
    else {
        std::memcpy(target, g_titleDecideOrigBytes, 2);
    }
    FlushInstructionCache(GetCurrentProcess(), target, 2);
    DWORD dummy = 0;
    VirtualProtect(target, 2, oldProt, &dummy);
    g_titleInputPatchApplied = blockInput;
    DebugLog("[INPUT_PATCH] Block Title Screen Game Inputs -> %s", blockInput ? "ENABLED" : "DISABLED");
}

static void UpdateEffectiveTitleInputBlock() {
    const bool onTitle = g_onTitleScreen.load(std::memory_order_acquire);
    const bool menuOpen = g_menuOpen.load(std::memory_order_acquire) ||
        g_firstTimeSetupOpen.load(std::memory_order_acquire);
    const bool explicitBlock = g_blockTitleInputsFast.load(std::memory_order_acquire);
    const bool ignoreUnfocused = g_ignoreUnfocusedInputsFast.load(std::memory_order_acquire);
    const HWND gameHwnd = g_gameHwndFast.load(std::memory_order_acquire);
    const bool unfocused = (gameHwnd != nullptr && GetForegroundWindow() != gameHwnd);
    const bool shouldBlock = onTitle && (menuOpen || explicitBlock || (ignoreUnfocused && unfocused));
    SetTitleInputBlockPatchEnabled(shouldBlock);
}

static size_t FindFuncStartBackwards(const uint8_t* code, size_t refOffset, size_t maxBack) {
    size_t funcStart = refOffset;
    const size_t minBack = (refOffset > maxBack) ? (refOffset - maxBack) : 0;
    for (size_t b = refOffset; b > minBack + 2; --b) {
        if (code[b - 1] == 0xCC && code[b - 2] == 0xCC) {
            funcStart = b;
            break;
        }
    }
    return funcStart;
}

static void ResolvePathACustomizeSaveLoader(uintptr_t imgBase, uintptr_t imgEnd, const IMAGE_NT_HEADERS* nt, uintptr_t setSlotAddr) {
    g_pathA = PathACustomizeLoader{};
    g_pathACustomSavesReady.store(false, std::memory_order_release);
    if (!setSlotAddr || !nt) return;

    // 1. Extract CustomizeSaveDataManager** and vtable offset from SetCustomizeSlot
    const uint8_t* slotFn = reinterpret_cast<const uint8_t*>(setSlotAddr);
    if (IsReadableMemory(slotFn, 0xE0)) {
        for (size_t i = 0; i + 18 <= 0xE0; ++i) {
            // mov rcx, [rip + disp32]  (48 8B 0D <disp32>)
            if (slotFn[i] == 0x48 && slotFn[i + 1] == 0x8B && slotFn[i + 2] == 0x0D) {
                // Confirm followed within 16 bytes by: mov rax, [rcx]; jmp [rax + off8] (48 8B 01 48 FF 60 <off8>)
                for (size_t j = i + 7; j + 7 <= i + 24 && j + 7 <= 0xE0; ++j) {
                    if (slotFn[j] == 0x48 && slotFn[j + 1] == 0x8B && slotFn[j + 2] == 0x01 &&
                        slotFn[j + 3] == 0x48 && slotFn[j + 4] == 0xFF && slotFn[j + 5] == 0x60)
                    {
                        int32_t disp = 0;
                        std::memcpy(&disp, slotFn + i + 3, sizeof(disp));
                        const uintptr_t target = setSlotAddr + i + 7 + static_cast<intptr_t>(disp);
                        if (target >= imgBase && target + 8 <= imgEnd) {
                            g_pathA.customizeMgrPtrAddr = target;
                            g_pathA.mgrGetSlotVtableOff = slotFn[j + 6];
                        }
                        break;
                    }
                }
                if (g_pathA.customizeMgrPtrAddr) break;
            }
        }
    }

    // 2. Find "customize_save_data_%d_" in read-only data sections and .text bounds
    const auto* secHdr = IMAGE_FIRST_SECTION(nt);
    const WORD numSec = nt->FileHeader.NumberOfSections;
    uintptr_t textStart = 0, textEnd = 0;
    uintptr_t customSaveFmtStr = 0;
    static constexpr char   kFmtNeedle[] = "customize_save_data_%d_";
    static constexpr size_t kFmtNeedleLen = sizeof(kFmtNeedle) - 1;

    for (WORD s = 0; s < numSec; ++s) {
        const uintptr_t sStart = imgBase + secHdr[s].VirtualAddress;
        const size_t    sSize = secHdr[s].Misc.VirtualSize;
        if (sStart < imgBase || sStart + sSize > imgEnd || sSize < 32) continue;

        if ((secHdr[s].Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0 && textStart == 0) {
            textStart = sStart;
            textEnd = sStart + sSize;
            continue;
        }
        if ((secHdr[s].Characteristics & IMAGE_SCN_MEM_READ) == 0) continue;
        const uint8_t* data = reinterpret_cast<const uint8_t*>(sStart);
        if (!IsReadableMemory(data, sSize)) continue;

        if (!customSaveFmtStr) {
            for (size_t i = 0; i + kFmtNeedleLen <= sSize; ++i) {
                if (data[i] == 'c' && std::memcmp(data + i, kFmtNeedle, kFmtNeedleLen) == 0) {
                    customSaveFmtStr = sStart + i;
                    break;
                }
            }
        }
    }

    // 3. Locate LoadCustomizeSaveData (distinguished from SaveCustomizeSaveData by C6 84 5D <disp32> 01)
    uintptr_t loadCustomizeFn = 0;
    uintptr_t saveDecryptorFn = 0;

    if (textStart && customSaveFmtStr && IsReadableMemory(reinterpret_cast<const void*>(textStart), textEnd - textStart)) {
        const uint8_t* code = reinterpret_cast<const uint8_t*>(textStart);
        const size_t codeLen = textEnd - textStart;

        for (size_t i = 0; i + 7 <= codeLen && !loadCustomizeFn; ++i) {
            if ((code[i] == 0x48 || code[i] == 0x4C) && code[i + 1] == 0x8D && (code[i + 2] & 0xC7) == 0x05) {
                int32_t disp = 0;
                std::memcpy(&disp, code + i + 3, sizeof(disp));
                const uintptr_t target = textStart + i + 7 + static_cast<intptr_t>(disp);
                if (target != customSaveFmtStr) continue;

                const size_t funcStart = FindFuncStartBackwards(code, i, 0x180);
                const uintptr_t funcAddr = textStart + funcStart;
                const size_t scanLen = (funcStart + 0x300 <= codeLen) ? 0x300 : (codeLen - funcStart);
                const uint8_t* fp = code + funcStart;

                // Confirm this is LoadCustomizeSaveData (sets loaded flag: C6 84 5D <disp32> 01 AND result flag: 44 88 AC 5D <disp32>)
                uint32_t loadedOff = 0, resultOff = 0;
                for (size_t k = 0; k + 8 <= scanLen; ++k) {
                    if (fp[k] == 0xC6 && fp[k + 1] == 0x84 && fp[k + 2] == 0x5D && fp[k + 7] == 0x01) {
                        std::memcpy(&loadedOff, fp + k + 3, sizeof(loadedOff));
                    }
                    else if (fp[k] == 0x44 && fp[k + 1] == 0x88 && fp[k + 2] == 0xAC && fp[k + 3] == 0x5D) {
                        std::memcpy(&resultOff, fp + k + 4, sizeof(resultOff));
                    }
                }
                if (loadedOff < 0x100000 || resultOff != loadedOff + 1) continue;

                loadCustomizeFn = funcAddr;
                g_pathA.mgrLoadedFlagOff = loadedOff;
                g_pathA.mgrResultFlagOff = resultOff;

                // Parse file0..3 buffer size (first 41 B9 <imm32>) and SaveDecryptor call immediately after it
                size_t file03CallPos = 0;
                for (size_t k = 0x80; k + 6 <= scanLen; ++k) {
                    if (fp[k] == 0x41 && fp[k + 1] == 0xB9) {
                        uint32_t sz = 0;
                        std::memcpy(&sz, fp + k + 2, sizeof(sz));
                        if (sz >= 0x100000 && sz <= 0x4000000) {
                            g_pathA.file03BufSize = sz;
                            for (size_t c = k + 6; c + 5 <= k + 40 && c + 5 <= scanLen; ++c) {
                                if (fp[c] == 0xE8) {
                                    int32_t rel = 0;
                                    std::memcpy(&rel, fp + c + 1, sizeof(rel));
                                    const uintptr_t dec = funcAddr + c + 5 + static_cast<intptr_t>(rel);
                                    if (dec >= imgBase + 0x1000 && dec + 64 < imgEnd) {
                                        saveDecryptorFn = dec;
                                        file03CallPos = c + 5;
                                    }
                                    break;
                                }
                            }
                            break;
                        }
                    }
                }

                // Parse dynamic copy strides/offsets from the body of LoadCustomizeSaveData
                if (file03CallPos > 0) {
                    int r8dCount = 0;
                    for (size_t k = file03CallPos; k + 7 <= scanLen; ++k) {
                        // mov r8d, <imm32> (41 B8 <imm32>)
                        if (fp[k] == 0x41 && fp[k + 1] == 0xB8) {
                            uint32_t v = 0;
                            std::memcpy(&v, fp + k + 2, sizeof(v));
                            if (r8dCount == 0 && v >= 0x10000 && v <= 0x200000) { g_pathA.fighterSlotStride = v; ++r8dCount; }
                            else if (r8dCount == 1 && v >= 0x10000 && v <= 0x200000) { g_pathA.fighterThumbStride = v; ++r8dCount; }
                            else if (r8dCount == 2 && v >= 0x1000 && v <= 0x200000) { g_pathA.file4BodySize = v; ++r8dCount; }
                        }
                        // add rcx, <imm8> (48 83 C1 <imm8>) -> mgrSlotsOff
                        else if (r8dCount == 1 && fp[k] == 0x48 && fp[k + 1] == 0x83 && fp[k + 2] == 0xC1) {
                            g_pathA.mgrSlotsOff = fp[k + 3];
                        }
                        // add rdx, <imm32> (48 81 C2 <imm32>) -> fighterThumbSrcOff
                        else if (r8dCount == 2 && fp[k] == 0x48 && fp[k + 1] == 0x81 && fp[k + 2] == 0xC2) {
                            uint32_t v = 0;
                            std::memcpy(&v, fp + k + 3, sizeof(v));
                            if (v >= 0x100000 && v < g_pathA.file03BufSize) g_pathA.fighterThumbSrcOff = v;
                        }
                        // add rcx, <imm32> (48 81 C1 <imm32>) -> mgrThumbsOff
                        else if (r8dCount == 2 && fp[k] == 0x48 && fp[k + 1] == 0x81 && fp[k + 2] == 0xC1) {
                            uint32_t v = 0;
                            std::memcpy(&v, fp + k + 3, sizeof(v));
                            if (v >= 0x100000 && v < g_pathA.mgrLoadedFlagOff) g_pathA.mgrThumbsOff = v;
                        }
                        // mov r9d, <imm32> (41 B9 <imm32>) -> file4BufSize
                        else if (r8dCount == 2 && fp[k] == 0x41 && fp[k + 1] == 0xB9) {
                            uint32_t v = 0;
                            std::memcpy(&v, fp + k + 2, sizeof(v));
                            if (v >= 0x1000 && v <= 0x200000) g_pathA.file4BufSize = v;
                        }
                        // lea rcx, [rbp + <imm32>] (48 8D 8D <imm32>) -> mgrFile4HdrOff / mgrFile4BodyOff
                        else if (r8dCount >= 2 && fp[k] == 0x48 && fp[k + 1] == 0x8D && fp[k + 2] == 0x8D) {
                            uint32_t v = 0;
                            std::memcpy(&v, fp + k + 3, sizeof(v));
                            if (v >= 0x100000 && v < g_pathA.mgrLoadedFlagOff) {
                                if (r8dCount == 2) g_pathA.mgrFile4HdrOff = v;
                                else if (r8dCount == 3) g_pathA.mgrFile4BodyOff = v;
                            }
                        }
                    }
                }
            }
        }
    }

    // 4. Extract SaveGameSystem** and IsRequestDone() from SaveDecryptor
    g_pathA.saveDecryptorFnAddr = saveDecryptorFn;
    if (saveDecryptorFn) {
        const uint8_t* dec = reinterpret_cast<const uint8_t*>(saveDecryptorFn);
        if (IsReadableMemory(dec, 0x120)) {
            for (size_t i = 0; i + 7 <= 0x80; ++i) {
                // mov rbx, [rip + disp32] (48 8B 1D <disp32>)
                if (dec[i] == 0x48 && dec[i + 1] == 0x8B && dec[i + 2] == 0x1D) {
                    int32_t disp = 0;
                    std::memcpy(&disp, dec + i + 3, sizeof(disp));
                    const uintptr_t target = saveDecryptorFn + i + 7 + static_cast<intptr_t>(disp);
                    if (target >= imgBase && target + 8 <= imgEnd) {
                        g_pathA.saveGameSysPtrAddr = target;
                        break;
                    }
                }
            }
            for (size_t i = 0x50; i + 16 <= 0x110; ++i) {
                // call qword ptr [rax + 0x30] (FF 50 30) followed shortly by E8 <IsRequestDone>
                if (dec[i] == 0xFF && dec[i + 1] == 0x50 && dec[i + 2] == 0x30) {
                    for (size_t c = i + 3; c + 5 <= i + 16 && c + 5 <= 0x110; ++c) {
                        if (dec[c] == 0xE8) {
                            int32_t rel = 0;
                            std::memcpy(&rel, dec + c + 1, sizeof(rel));
                            const uintptr_t fn = saveDecryptorFn + c + 5 + static_cast<intptr_t>(rel);
                            if (fn >= imgBase + 0x1000 && fn + 8 < imgEnd) {
                                g_pathA.isReqDoneAddr = fn;
                            }
                            break;
                        }
                    }
                    break;
                }
            }
        }
    }

    g_pathA.resolved = (g_pathA.customizeMgrPtrAddr != 0 &&
        g_pathA.saveGameSysPtrAddr != 0 &&
        g_pathA.isReqDoneAddr != 0 &&
        g_pathA.file03BufSize >= g_pathA.fighterThumbSrcOff + 16 * g_pathA.fighterThumbStride &&
        g_pathA.file4BufSize >= 0xD0 + g_pathA.file4BodySize);

    DebugLog("[PATH_A] Resolved=%d | mgrPtr=0x%llX (vtbl+0x%X) saveSysPtr=0x%llX isDone=0x%llX | LoadFn=0x%llX DecFn=0x%llX | sz03=0x%X slotStride=0x%X sz4=0x%X loadedOff=0x%X",
        g_pathA.resolved ? 1 : 0,
        g_pathA.customizeMgrPtrAddr ? static_cast<unsigned long long>(g_pathA.customizeMgrPtrAddr - imgBase) : 0ull,
        g_pathA.mgrGetSlotVtableOff,
        g_pathA.saveGameSysPtrAddr ? static_cast<unsigned long long>(g_pathA.saveGameSysPtrAddr - imgBase) : 0ull,
        g_pathA.isReqDoneAddr ? static_cast<unsigned long long>(g_pathA.isReqDoneAddr - imgBase) : 0ull,
        loadCustomizeFn ? static_cast<unsigned long long>(loadCustomizeFn - imgBase) : 0ull,
        saveDecryptorFn ? static_cast<unsigned long long>(saveDecryptorFn - imgBase) : 0ull,
        g_pathA.file03BufSize, g_pathA.fighterSlotStride, g_pathA.file4BufSize, g_pathA.mgrLoadedFlagOff);

    // Dynamically resolve Options/System Display Settings singleton + struct offset from APolarisTitleCharacterSwithcer::SetupData -> sub0
    if (IsLiveObject(g_fnTitleSwitcherSetup) && g_fnTitleSwitcherSetup->ExecFunction) {
        const uintptr_t execAddr = reinterpret_cast<uintptr_t>(g_fnTitleSwitcherSetup->ExecFunction);
        const uint8_t* ep = reinterpret_cast<const uint8_t*>(execAddr);
        if (execAddr >= imgBase && execAddr + 0x100 <= imgEnd && IsReadableMemory(ep, 0x100)) {
            uintptr_t bodyAddr = 0;
            size_t ccRun = 0;
            for (size_t i = 0; i + 5 <= 0x100; ++i) {
                if (i >= 16) { if (ep[i] == 0xCC) { if (++ccRun >= 6) break; } else ccRun = 0; }
                if (ep[i] == 0xE8 || ep[i] == 0xE9) {
                    int32_t rel = 0;
                    std::memcpy(&rel, ep + i + 1, sizeof(rel));
                    uintptr_t t = execAddr + i + 5 + static_cast<intptr_t>(rel);
                    if (t >= imgBase + 0x1000 && t + 16 < imgEnd) bodyAddr = t;
                }
            }
            if (bodyAddr) {
                const uint8_t* bp = reinterpret_cast<const uint8_t*>(bodyAddr);
                if (IsReadableMemory(bp, 5) && bp[0] == 0xE9) {
                    int32_t jrel = 0;
                    std::memcpy(&jrel, bp + 1, sizeof(jrel));
                    const uintptr_t j = bodyAddr + 5 + static_cast<intptr_t>(jrel);
                    if (j >= imgBase + 0x1000 && j + 16 < imgEnd) bodyAddr = j;
                }
                g_pathA.titleSetupBodyAddr = bodyAddr;
                // First E8 call inside SetupData body is GetTitleFighterId (TitleSetup_sub0)
                const uint8_t* b2 = reinterpret_cast<const uint8_t*>(bodyAddr);
                uintptr_t sub0Addr = 0;
                if (bodyAddr >= imgBase && bodyAddr + 0x80 <= imgEnd && IsReadableMemory(b2, 0x80)) {
                    for (size_t i = 0; i + 5 <= 0x80; ++i) {
                        if (b2[i] == 0xE8) {
                            int32_t rel = 0;
                            std::memcpy(&rel, b2 + i + 1, sizeof(rel));
                            const uintptr_t t = bodyAddr + i + 5 + static_cast<intptr_t>(rel);
                            if (t >= imgBase + 0x1000 && t + 16 < imgEnd) { sub0Addr = t; break; }
                        }
                    }
                }
                if (sub0Addr && sub0Addr + 0x60 <= imgEnd) {
                    const uint8_t* s0 = reinterpret_cast<const uint8_t*>(sub0Addr);
                    if (IsReadableMemory(s0, 0x60)) {
                        // Pattern inside TitleSetup_sub0:
                        //   48 8B 0D <disp32>    mov rcx, [rip+disp]    (g_optSystemPtrAddr)
                        //   ...
                        //   48 81 C1 <imm32>     add rcx, optDisplayOff
                        //   ...
                        //   E8 <rel32>           call optGetFighterFn
                        for (size_t i = 0; i + 26 <= 0x60; ++i) {
                            if (s0[i] == 0x48 && s0[i + 1] == 0x8B && s0[i + 2] == 0x0D) {
                                int32_t gdisp = 0;
                                std::memcpy(&gdisp, s0 + i + 3, sizeof(gdisp));
                                const uintptr_t gptr = sub0Addr + i + 7 + static_cast<intptr_t>(gdisp);
                                for (size_t j = i + 7; j + 14 <= i + 26 && j + 14 <= 0x60; ++j) {
                                    if (s0[j] == 0x48 && s0[j + 1] == 0x81 && s0[j + 2] == 0xC1) {
                                        uint32_t off = 0;
                                        std::memcpy(&off, s0 + j + 3, sizeof(off));
                                        g_pathA.optSystemPtrAddr = gptr;
                                        g_pathA.optDisplayOff = off;
                                        for (size_t k = j + 7; k + 5 <= j + 16 && k + 5 <= 0x60; ++k) {
                                            if (s0[k] == 0xE8) {
                                                int32_t crel = 0;
                                                std::memcpy(&crel, s0 + k + 1, sizeof(crel));
                                                g_pathA.optGetFighterFn = sub0Addr + k + 5 + static_cast<intptr_t>(crel);
                                                break;
                                            }
                                        }
                                        break;
                                    }
                                }
                                if (g_pathA.optSystemPtrAddr) break;
                            }
                        }
                    }
                }
            }
        }
        // Dynamically resolve optGetCostumeTypeFn, optSlotOff, and optGetSlotFn from the .text xref matching:
        //   lea/add reg, [base + optDisplayOff] -> call optGetFighterFn -> call optGetCostumeTypeFn -> cmp al, 0x32 -> lea/add rcx, [base + optSlotOff] -> call optGetSlotFn
        if (g_pathA.optDisplayOff >= 0x10000 && g_pathA.optGetFighterFn && textStart && textEnd > textStart + 0x100) {
            const size_t tLen = static_cast<size_t>(textEnd - textStart);
            const uint8_t* tCode = reinterpret_cast<const uint8_t*>(textStart);
            if (IsReadableMemory(tCode, tLen)) {
                uint8_t needle[4]{};
                std::memcpy(needle, &g_pathA.optDisplayOff, 4);
                for (size_t i = 8; i + 72 <= tLen && !g_pathA.optGetSlotFn; ++i) {
                    if (tCode[i] != needle[0] || tCode[i + 1] != needle[1] ||
                        tCode[i + 2] != needle[2] || tCode[i + 3] != needle[3]) continue;
                    // Look for call optGetFighterFn within +24 bytes after the disp32
                    size_t afterFighterCall = 0;
                    for (size_t k = i + 4; k + 5 <= i + 28; ++k) {
                        if (tCode[k] == 0xE8) {
                            int32_t rel = 0;
                            std::memcpy(&rel, tCode + k + 1, 4);
                            const uintptr_t target = textStart + k + 5 + static_cast<intptr_t>(rel);
                            if (target == g_pathA.optGetFighterFn) {
                                afterFighterCall = k + 5;
                                break;
                            }
                        }
                    }
                    if (!afterFighterCall) continue;
                    // Next E8 within +20 bytes is optGetCostumeTypeFn
                    uintptr_t costumeFn = 0;
                    size_t afterCostumeCall = 0;
                    for (size_t k = afterFighterCall; k + 5 <= afterFighterCall + 20; ++k) {
                        if (tCode[k] == 0xE8) {
                            int32_t rel = 0;
                            std::memcpy(&rel, tCode + k + 1, 4);
                            const uintptr_t target = textStart + k + 5 + static_cast<intptr_t>(rel);
                            if (target >= imgBase + 0x1000 && target + 16 < imgEnd) {
                                costumeFn = target;
                                afterCostumeCall = k + 5;
                                break;
                            }
                        }
                    }
                    if (!costumeFn) continue;
                    // Look for `cmp al, 0x32` (3C 32) within +20 bytes
                    size_t afterCmp50 = 0;
                    for (size_t k = afterCostumeCall; k + 2 <= afterCostumeCall + 20; ++k) {
                        if (tCode[k] == 0x3C && tCode[k + 1] == 0x32) {
                            afterCmp50 = k + 2;
                            break;
                        }
                    }
                    if (!afterCmp50) continue;
                    // Next lea/add with disp32 (48 8D <modrm> <disp32> or 48 81 <modrm> <disp32>) gives optSlotOff, followed by E8 optGetSlotFn
                    for (size_t k = afterCmp50; k + 12 <= afterCmp50 + 24 && k + 12 <= tLen; ++k) {
                        if ((tCode[k] == 0x48 || tCode[k] == 0x4C) && (tCode[k + 1] == 0x8D || tCode[k + 1] == 0x81)) {
                            uint32_t sOff = 0;
                            std::memcpy(&sOff, tCode + k + 3, 4);
                            if (sOff >= 0x10000 && sOff < 0x400000 && sOff != g_pathA.optDisplayOff) {
                                for (size_t m = k + 7; m + 5 <= k + 16 && m + 5 <= tLen; ++m) {
                                    if (tCode[m] == 0xE8) {
                                        int32_t rel = 0;
                                        std::memcpy(&rel, tCode + m + 1, 4);
                                        const uintptr_t slotFn = textStart + m + 5 + static_cast<intptr_t>(rel);
                                        if (slotFn >= imgBase + 0x1000 && slotFn + 16 < imgEnd) {
                                            g_pathA.optGetCostumeTypeFn = costumeFn;
                                            g_pathA.optSlotOff = sOff;
                                            g_pathA.optGetSlotFn = slotFn;
                                            break;
                                        }
                                    }
                                }
                                if (g_pathA.optGetSlotFn) break;
                            }
                        }
                    }
                }
            }
        }

        DebugLog("[OPT_SYNC] Resolved optSysPtr=0x%llX dispOff=0x%X slotOff=0x%X | fns: fighter=0x%llX type=0x%llX slot=0x%llX",
            g_pathA.optSystemPtrAddr ? static_cast<unsigned long long>(g_pathA.optSystemPtrAddr - imgBase) : 0ull,
            g_pathA.optDisplayOff,
            g_pathA.optSlotOff,
            g_pathA.optGetFighterFn ? static_cast<unsigned long long>(g_pathA.optGetFighterFn - imgBase) : 0ull,
            g_pathA.optGetCostumeTypeFn ? static_cast<unsigned long long>(g_pathA.optGetCostumeTypeFn - imgBase) : 0ull,
            g_pathA.optGetSlotFn ? static_cast<unsigned long long>(g_pathA.optGetSlotFn - imgBase) : 0ull);
    }

    // Dynamically locate the Title WaitInput 30-second (0x708 = 1800 frames @ 60fps) idle-timeout branch:
    //   inc ebx (FF C3); cmp ebx, 0x708 (81 FB 08 07 00 00); jge <rel32> (0F 8D xx xx xx xx)
    // located right above kIdleSig (`mov byte [r15+0x29], 1` -> OnPlayAnimTimeOut). Zero hardcoded RVAs!
    {
        static constexpr uint8_t kIdleSig[] = {
            0x41, 0xC6, 0x47, 0x29, 0x01,
            0x49, 0x8B, 0x07,
            0x49, 0x8B, 0xD4,
            0x49, 0x8B, 0xCF,
            0x41, 0x80, 0x7F, 0x29, 0x00
        };
        static constexpr uint8_t kIdleTimerBranch[] = {
            0xFF, 0xC3,                         // inc ebx
            0x81, 0xFB, 0x08, 0x07, 0x00, 0x00, // cmp ebx, 0x708 (1800 frames = 30s @ 60fps)
            0x0F, 0x8D                          // jge rel32 (6 bytes)
        };
        uintptr_t foundInc = 0;
        for (WORD s = 0; s < numSec && !foundInc; ++s) {
            if ((secHdr[s].Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0) continue;
            const uintptr_t sStart = imgBase + secHdr[s].VirtualAddress;
            const size_t    sSize = secHdr[s].Misc.VirtualSize;
            if (sStart < imgBase || sStart + sSize > imgEnd || sSize < 0x1000) continue;
            const uint8_t* tCode = reinterpret_cast<const uint8_t*>(sStart);
            if (!IsReadableMemory(tCode, sSize)) continue;
            for (size_t i = 0x600; i + sizeof(kIdleSig) <= sSize; ++i) {
                if (tCode[i] == kIdleSig[0] && std::memcmp(tCode + i, kIdleSig, sizeof(kIdleSig)) == 0) {
                    const size_t searchStart = (i > 0x400) ? (i - 0x400) : 0;
                    for (size_t k = i; k > searchStart + sizeof(kIdleTimerBranch) + 4; --k) {
                        const size_t pos = k - (sizeof(kIdleTimerBranch) + 4);
                        if (tCode[pos] == kIdleTimerBranch[0] &&
                            std::memcmp(tCode + pos, kIdleTimerBranch, sizeof(kIdleTimerBranch)) == 0)
                        {
                            foundInc = sStart + pos; // points at `FF C3` (inc ebx)
                            break;
                        }
                    }
                    break;
                }
            }
        }
        if (foundInc) {
            const uintptr_t foundJge = foundInc + 8; // points at `0F 8D xx xx xx xx`
            {
                std::lock_guard<std::mutex> lock(g_idlePatchMutex);
                g_idleIncAddr = foundInc;
                std::memcpy(g_idleIncOrigBytes, reinterpret_cast<const void*>(foundInc), 2);
                DebugLog("[IDLE_PATCH] Resolved 30s Title idle-timeout inc ebx at rva=0x%llX (orig=%02X %02X)",
                    static_cast<unsigned long long>(foundInc - imgBase),
                    g_idleIncOrigBytes[0], g_idleIncOrigBytes[1]);
            }

            // Locate the Press-Any-Button exit branch (`and esi, -2; test al, al; jne <startGame>`)
            // located ~50 bytes above the 30s idle-timeout branch inside the same Title polling loop.
            static constexpr uint8_t kDecideSig[] = { 0x83, 0xE6, 0xFE, 0x84, 0xC0, 0x75 };
            const uint8_t* loopStart = reinterpret_cast<const uint8_t*>(foundJge - 0x80);
            if (IsReadableMemory(loopStart, 0x80)) {
                for (size_t back = 0x78; back >= sizeof(kDecideSig) + 1; --back) {
                    const size_t off = 0x80 - back;
                    if (loopStart[off] == kDecideSig[0] && std::memcmp(loopStart + off, kDecideSig, sizeof(kDecideSig)) == 0) {
                        const uintptr_t jneAddr = reinterpret_cast<uintptr_t>(loopStart + off + 5); // points at `75 xx`
                        std::lock_guard<std::mutex> lock(g_titleInputPatchMutex);
                        g_titleDecideJneAddr = jneAddr;
                        std::memcpy(g_titleDecideOrigBytes, reinterpret_cast<const void*>(jneAddr), 2);
                        DebugLog("[INPUT_PATCH] Resolved Title Press-Any-Button branch at rva=0x%llX (orig=%02X %02X)",
                            static_cast<unsigned long long>(jneAddr - imgBase),
                            g_titleDecideOrigBytes[0], g_titleDecideOrigBytes[1]);
                        break;
                    }
                }
            }
        }
        else {
            DebugLog("[IDLE_PATCH] Could not locate 30s Title idle-timeout branch.");
        }
    }

    // Apply initial Keep Title Screen Up When Idle & Title Screen input-block settings immediately
    {
        bool preventIdle = false;
        {
            std::lock_guard<std::mutex> lock(g_cfgMutex);
            preventIdle = g_cfg.preventIdleTimeout;
        }
        SetIdleTimeoutPatchEnabled(preventIdle);
        UpdateEffectiveTitleInputBlock();
    }
}

struct PathASlotIndex {
    bool    ready = false;
    bool    customFilled[60][kMaxCustomSlots]{};
    bool    sharedFilled[kMaxSharedSlots]{};
    int32_t sharedOwner[kMaxSharedSlots]{};
    int     sharedFilledCount = 0;
};

// Strict filter: a Shared Slot is ONLY visible to the exact fighter Tekken 8's owner table says owns it.
// If a slot has no confirmed owner (< 0), hide it so no character can ever select an incompatible slot.
template <class TIdx>
static inline bool SharedSlotHiddenFor(const TIdx& i, int s, int fid) {
    if (s < 0 || s >= 30 || fid < 0) return true;
    return i.sharedOwner[s] != fid;
}

static std::mutex     g_pathASlotIndexMutex;
static PathASlotIndex g_pathASlotIndex;

static bool IsSlotPopulatedInMgr(const uint8_t* mgr, int32_t bankId, int32_t subSlot) {
    if (!mgr || bankId < 0 || bankId >= 64 || subSlot < 0 || subSlot >= kMaxCustomSlots) return false;
    // Tekken 8 clears the thumbnail JPEG length/header when deleting a slot (leaving stale FE FE FE bytes in the slot body),
    // so a valid JPEG header (uint32 len + FF D8 FF) is the authoritative live populated check.
    const size_t thumbSlotStride = static_cast<size_t>(g_pathA.fighterThumbStride) / 10;
    if (thumbSlotStride > 16) {
        const uint8_t* tp = mgr + g_pathA.mgrThumbsOff +
            static_cast<size_t>(bankId) * g_pathA.fighterThumbStride +
            static_cast<size_t>(subSlot) * thumbSlotStride;
        if (IsReadableMemory(tp, 16)) {
            uint32_t jpgLen = 0;
            std::memcpy(&jpgLen, tp, sizeof(jpgLen));
            if (jpgLen >= 16 && jpgLen <= thumbSlotStride - 4 &&
                tp[4] == 0xFF && tp[5] == 0xD8 && tp[6] == 0xFF)
            {
                return true;
            }
        }
    }
    return false;
}

static bool CopySlotThumbnailJpeg(int32_t bankId, int32_t subSlot, std::vector<uint8_t>& outJpeg) {
    outJpeg.clear();
    if (!g_pathACustomSavesReady.load(std::memory_order_acquire) || !g_pathA.customizeMgrPtrAddr) return false;
    if (bankId < 0 || bankId >= 64 || subSlot < 0 || subSlot >= kMaxCustomSlots) return false;
    if (!IsReadableMemory(reinterpret_cast<const void*>(g_pathA.customizeMgrPtrAddr), 8)) return false;
    const uint8_t* mgr = *reinterpret_cast<const uint8_t* const*>(g_pathA.customizeMgrPtrAddr);
    if (!mgr) return false;

    const size_t thumbSlotStride = static_cast<size_t>(g_pathA.fighterThumbStride) / 10;
    if (thumbSlotStride <= 16) return false;
    const uint8_t* tp = mgr + g_pathA.mgrThumbsOff +
        static_cast<size_t>(bankId) * g_pathA.fighterThumbStride +
        static_cast<size_t>(subSlot) * thumbSlotStride;
    if (!IsReadableMemory(tp, 16)) return false;

    uint32_t jpgLen = 0;
    std::memcpy(&jpgLen, tp, sizeof(jpgLen));
    if (jpgLen < 16 || jpgLen > thumbSlotStride - 4) return false;
    if (tp[4] != 0xFF || tp[5] != 0xD8 || tp[6] != 0xFF) return false;
    if (!IsReadableMemory(tp + 4, jpgLen)) return false;

    outJpeg.assign(tp + 4, tp + 4 + jpgLen);
    return true;
}

static std::atomic<bool>     g_thumbCacheDirty{ false };
static std::atomic<uint64_t> g_lastCustomizeMgrFingerprint{ 0 };

// Lightweight (~0.02 ms) read-only FNV-1a fingerprint over all 63 banks x 10 slots
// (slot populated flag, header bytes, owner byte, and thumbnail length + JPEG header).
// Changes whenever any Character Custom or Shared slot is added, edited, moved, copied, or deleted.
static uint64_t ComputeCustomizeMgrFingerprint(const uint8_t* mgr) {
    if (!mgr || !g_pathA.fighterSlotStride) return 0;
    uint64_t h = 14695981039346656037ull;
    auto mixByte = [&](uint8_t b) {
        h ^= static_cast<uint64_t>(b);
        h *= 1099511628211ull;
        };
    auto mixBytes = [&](const uint8_t* p, size_t len) {
        for (size_t i = 0; i < len; ++i) mixByte(p[i]);
        };

    const size_t slotBodyStride = (g_pathA.fighterSlotStride > 0x10)
        ? ((static_cast<size_t>(g_pathA.fighterSlotStride) - 0x10) / 10)
        : 0;
    const size_t thumbSlotStride = static_cast<size_t>(g_pathA.fighterThumbStride) / 10;

    const size_t totalSlotsBytes = static_cast<size_t>(63) * g_pathA.fighterSlotStride;
    const size_t totalThumbsBytes = static_cast<size_t>(63) * g_pathA.fighterThumbStride;
    const bool slotsReadable = (totalSlotsBytes > 0) && IsReadableMemory(mgr + g_pathA.mgrSlotsOff, totalSlotsBytes);
    const bool thumbsReadable = (totalThumbsBytes > 0 && thumbSlotStride > 20) && IsReadableMemory(mgr + g_pathA.mgrThumbsOff, totalThumbsBytes);
    if (!slotsReadable) return 0;

    const uint8_t* slotsBase = mgr + g_pathA.mgrSlotsOff;
    const uint8_t* thumbsBase = mgr + g_pathA.mgrThumbsOff;

    for (int bank = 0; bank < 63; ++bank) {
        const uint8_t* bankSlotPtr = slotsBase + static_cast<size_t>(bank) * g_pathA.fighterSlotStride;
        const uint8_t* bankThumbPtr = thumbsBase + static_cast<size_t>(bank) * g_pathA.fighterThumbStride;
        for (int sub = 0; sub < kMaxCustomSlots; ++sub) {
            bool pop = false;
            if (thumbsReadable) {
                const uint8_t* tp = bankThumbPtr + static_cast<size_t>(sub) * thumbSlotStride;
                uint32_t jpgLen = 0;
                std::memcpy(&jpgLen, tp, sizeof(jpgLen));
                if (jpgLen >= 16 && jpgLen <= thumbSlotStride - 4 &&
                    tp[4] == 0xFF && tp[5] == 0xD8 && tp[6] == 0xFF)
                {
                    pop = true;
                }
            }
            const uint8_t* sp = (slotBodyStride >= 16)
                ? (bankSlotPtr + 0x10 + static_cast<size_t>(sub) * slotBodyStride)
                : nullptr;
            mixByte(pop ? 1 : 0);
            if (!pop) continue;

            if (sp) {
                mixBytes(sp, 16);
                if (slotBodyStride >= 0x1F88) {
                    mixBytes(sp + 0x1F84, 4);
                }
            }
            if (thumbsReadable) {
                const uint8_t* tp = bankThumbPtr + static_cast<size_t>(sub) * thumbSlotStride;
                mixBytes(tp, 20); // 4-byte JPEG len + first 16 bytes of JPEG
            }
        }
    }
    return h;
}

// ---- Native Shared Slot owner getter (Tekken 8's own PolarisCustomizeManager virtual) ----
// The manager vtable contains:
//   IsSlotOwnedBy(fid, bank, sub)      -> "call [rax+XX]; test eax,eax; js; cmp eax,ebx; sete al"
//   GetSharedSlotOwner(bank, sub)      -> "add edx,-SharedStart; cmp edx,N; ja -> return -1; ..." (returns fighter id)
// Both are located by byte pattern at runtime (no hardcoded RVAs / vtable indices).
using GetSharedSlotOwnerFn = int32_t(__fastcall*)(void* self, int32_t bank, int32_t sub);
static GetSharedSlotOwnerFn g_getSharedSlotOwnerFn = nullptr;
static bool                 g_getSharedSlotOwnerResolveTried = false;
static std::atomic<bool>    g_nativeOwnersIncomplete{ false };
static uintptr_t            g_ownerObjGlobalAddr = 0;   // address of the global that holds the owner-table object
static uint32_t             g_ownerObjAddOff = 0;   // offset added to that object before the table access

static int32_t SafeCallSharedSlotOwner(GetSharedSlotOwnerFn fn, void* self, int32_t bank, int32_t sub) {
    __try {
        return fn(self, bank, sub);
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return -3;
    }
}

static GetSharedSlotOwnerFn ResolveSharedSlotOwnerGetter(uint8_t* mgr) {
    if (g_getSharedSlotOwnerFn) return g_getSharedSlotOwnerFn;
    if (g_getSharedSlotOwnerResolveTried) return nullptr;
    if (!mgr || !IsReadableMemory(mgr, 8)) return nullptr;
    g_getSharedSlotOwnerResolveTried = true;

    constexpr int kMaxEntries = 64;
    const uintptr_t imgBase = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    const uintptr_t* vtbl = *reinterpret_cast<const uintptr_t* const*>(mgr);
    if (!vtbl || !IsReadableMemory(vtbl, kMaxEntries * sizeof(uintptr_t))) {
        DebugLog("[PATH_A_OWNERS] Native owner getter: vtable unreadable");
        return nullptr;
    }
    auto inModule = [&](uintptr_t fn) -> bool {
        return fn >= imgBase && fn < imgBase + 0x20000000ull &&
            IsReadableMemory(reinterpret_cast<const void*>(fn), 48);
        };
    auto looksLikeGetter = [&](uintptr_t fn) -> bool {
        const uint8_t* p = reinterpret_cast<const uint8_t*>(fn);
        return p[0] == 0x83 && p[1] == 0xC2 && p[3] == 0x83 && p[4] == 0xFA && p[6] == 0x77;
        };

    int entries = 0;
    while (entries < kMaxEntries && inModule(vtbl[entries])) ++entries;

    // Strategy 1: follow IsSlotOwnedBy's indirect call to find the getter's vtable offset.
    int off = -1;
    for (int vi = 0; vi < entries && off < 0; ++vi) {
        const uint8_t* p = reinterpret_cast<const uint8_t*>(vtbl[vi]);
        for (int k = 0; k + 12 <= 48; ++k) {
            if (p[k] == 0xFF && p[k + 1] == 0x50 && p[k + 3] == 0x85 && p[k + 4] == 0xC0 &&
                p[k + 5] == 0x78 && p[k + 7] == 0x3B && p[k + 8] == 0xC3 &&
                p[k + 9] == 0x0F && p[k + 10] == 0x94 && p[k + 11] == 0xC0)
            {
                const int cand = p[k + 2];
                if ((cand % 8) == 0 && cand / 8 < entries) { off = cand; }
                break;
            }
        }
    }
    // Strategy 2: direct prologue match of the getter.
    if (off < 0) {
        for (int vi = 0; vi < entries; ++vi) {
            if (looksLikeGetter(vtbl[vi])) { off = vi * 8; break; }
        }
    }
    if (off < 0) {
        DebugLog("[PATH_A_OWNERS] Native owner getter NOT found (entries=%d)", entries);
        return nullptr;
    }
    g_getSharedSlotOwnerFn = reinterpret_cast<GetSharedSlotOwnerFn>(vtbl[off / 8]);
    DebugLog("[PATH_A_OWNERS] Native owner getter resolved: vtbl+0x%X (RVA 0x%llX) prologueOk=%d",
        off, static_cast<unsigned long long>(vtbl[off / 8] - imgBase), looksLikeGetter(vtbl[off / 8]) ? 1 : 0);
    // Extract the main profile save global pointer + owner-table offset from the getter's prologue.
    {
        const uint8_t* g = reinterpret_cast<const uint8_t*>(g_getSharedSlotOwnerFn);
        for (int k = 0; k + 7 <= 40; ++k) {
            if (g[k] == 0x48 && g[k + 1] == 0x8B && g[k + 2] == 0x0D) {
                int32_t rel = 0; std::memcpy(&rel, g + k + 3, 4);
                g_ownerObjGlobalAddr = reinterpret_cast<uintptr_t>(g + k + 7) + rel;
                for (int q = k; q + 7 <= 40; ++q) {
                    if (g[q] == 0x48 && g[q + 1] == 0x81 && g[q + 2] == 0xC1) {
                        std::memcpy(&g_ownerObjAddOff, g + q + 3, 4);
                        break;
                    }
                }
                break;
            }
        }
    }
    return g_getSharedSlotOwnerFn;
}

static int ScanTextForRel32Call(const uint8_t* base, size_t size, uintptr_t targetAddr, uintptr_t* out, int maxOut) {
    int n = 0;
    __try {
        const uintptr_t baseAddr = reinterpret_cast<uintptr_t>(base);
        for (size_t i = 0; i + 5 <= size && n < maxOut; ++i) {
            if (base[i] != 0xE8) continue;
            int32_t rel = 0;
            std::memcpy(&rel, base + i + 1, 4);
            if (baseAddr + i + 5 + static_cast<intptr_t>(rel) == targetAddr) {
                out[n++] = baseAddr + i;
            }
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
    return n;
}

static bool ResolveMainSaveReadParams(uint8_t* mgr) {
    if (g_pathA.mainSaveParamsTried) return g_pathA.mainSaveParamsOk;
    g_pathA.mainSaveParamsTried = true;
    g_pathA.mainSaveParamsOk = false;

    ResolveSharedSlotOwnerGetter(mgr);
    if (!g_ownerObjGlobalAddr || !g_ownerObjAddOff || !g_pathA.saveDecryptorFnAddr) return false;

    const uintptr_t imgBase = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(imgBase);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(imgBase + dos->e_lfanew);
    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    const WORD numSec = nt->FileHeader.NumberOfSections;

    uintptr_t calls[32]{};
    int nCalls = 0;
    for (WORD si = 0; si < numSec && nCalls < 32; ++si) {
        if (!(sec[si].Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        const uint8_t* sb = reinterpret_cast<const uint8_t*>(imgBase + sec[si].VirtualAddress);
        const size_t sz = sec[si].Misc.VirtualSize;
        nCalls += ScanTextForRel32Call(sb, sz, g_pathA.saveDecryptorFnAddr, calls + nCalls, 32 - nCalls);
    }

    for (int ci = 0; ci < nCalls; ++ci) {
        const uintptr_t ca = calls[ci];
        const uintptr_t winStart = (ca > imgBase + 0x180) ? (ca - 0x180) : imgBase;
        const size_t winLen = 0x240;
        if (!IsReadableMemory(reinterpret_cast<const void*>(winStart), winLen)) continue;
        const uint8_t* wp = reinterpret_cast<const uint8_t*>(winStart);

        bool refsOwnerObj = false;
        for (size_t k = 0; k + 7 <= winLen; ++k) {
            if ((wp[k] == 0x48 || wp[k] == 0x4C) && wp[k + 1] == 0x8B && (wp[k + 2] & 0xC7) == 0x05) {
                int32_t disp = 0; std::memcpy(&disp, wp + k + 3, 4);
                if (winStart + k + 7 + static_cast<intptr_t>(disp) == g_ownerObjGlobalAddr) {
                    refsOwnerObj = true;
                    break;
                }
            }
        }
        if (!refsOwnerObj) continue;

        // Parse the 48 bytes immediately before CALL SaveDecryptor:
        //   48 8D 5F <imm8>  -> lea rbx, [rdi + mainSaveNameOff]  (std::string filePrefix)
        //   41 B9 <imm32>    -> mov r9d, mainSaveBufSize
        //   4C 8D 47 <imm8>  -> lea r8,  [rdi + mainSaveDstOff]   (destination buffer inside obj)
        //   E8 <rel32> 89 44 24 28 -> call GetMainSaveFlag(rdi + dstOff); mov [rsp+0x28], eax
        if (!IsReadableMemory(reinterpret_cast<const void*>(ca - 0x38), 0x38)) continue;
        const uint8_t* bp = reinterpret_cast<const uint8_t*>(ca - 0x38);
        uint32_t bufSize = 0, dstOff = 0, nameOff = 0;
        uintptr_t flagFnAddr = 0;
        for (size_t k = 0; k + 6 <= 0x38; ++k) {
            if (bp[k] == 0x41 && bp[k + 1] == 0xB9) {
                std::memcpy(&bufSize, bp + k + 2, 4);
            }
            else if (bp[k] == 0x4C && bp[k + 1] == 0x8D && bp[k + 2] == 0x47) {
                dstOff = bp[k + 3];
            }
            else if (bp[k] == 0x4C && bp[k + 1] == 0x8D && bp[k + 2] == 0x87 && k + 7 <= 0x38) {
                std::memcpy(&dstOff, bp + k + 3, 4);
            }
            else if (bp[k] == 0x48 && bp[k + 1] == 0x8D && bp[k + 2] == 0x5F) {
                nameOff = bp[k + 3];
            }
            else if (bp[k] == 0xE8 && k + 9 <= 0x38 &&
                bp[k + 5] == 0x89 && bp[k + 6] == 0x44 && bp[k + 7] == 0x24 && bp[k + 8] == 0x28)
            {
                int32_t rel = 0;
                std::memcpy(&rel, bp + k + 1, 4);
                const uintptr_t tgt = (ca - 0x38) + k + 5 + static_cast<intptr_t>(rel);
                if (tgt >= imgBase + 0x1000 && tgt < imgBase + 0x20000000ull &&
                    IsReadableMemory(reinterpret_cast<const void*>(tgt), 16))
                {
                    flagFnAddr = tgt;
                }
            }
        }

        const uint32_t tblAbsOff = g_ownerObjAddOff + 0x280;
        if (bufSize >= 0x10000 && bufSize <= 0x2000000 &&
            dstOff > 0 && dstOff < tblAbsOff &&
            (tblAbsOff - dstOff) + 80 <= bufSize &&
            nameOff > 0 && nameOff < dstOff)
        {
            g_pathA.mainSaveBufSize = bufSize;
            g_pathA.mainSaveDstOff = dstOff;
            g_pathA.mainSaveNameOff = nameOff;
            g_pathA.mainSaveOwnerTblOff = tblAbsOff - dstOff;
            g_pathA.mainSaveFlagFnAddr = flagFnAddr;
            g_pathA.mainSaveParamsOk = true;
            DebugLog("[PATH_A_MAINSAVE] Resolved read-only main save params: callRVA=0x%llX bufSize=0x%X dstOff=0x%X nameOff=0x%X ownerTblOff=0x%X flagFnRVA=0x%llX",
                static_cast<unsigned long long>(ca - imgBase), bufSize, dstOff, nameOff, g_pathA.mainSaveOwnerTblOff,
                flagFnAddr ? static_cast<unsigned long long>(flagFnAddr - imgBase) : 0ull);
            return true;
        }
    }
    DebugLog("[PATH_A_MAINSAVE] Could not resolve main save read params (calls=%d)", nCalls);
    return false;
}

static bool SafeCallMainSaveFlagFn(uintptr_t fnAddr, const void* dstPtr, uint32_t& outFlag) {
    using FlagFn = uint32_t(__fastcall*)(const void*);
    __try {
        outFlag = reinterpret_cast<FlagFn>(fnAddr)(dstPtr);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool ReadMainSavePrefix(char* outBuf, size_t outCap) {
    if (!outBuf || outCap < 4 || !g_ownerObjGlobalAddr || !g_pathA.mainSaveParamsOk) return false;
    if (!IsReadableMemory(reinterpret_cast<const void*>(g_ownerObjGlobalAddr), 8)) return false;
    const uint8_t* obj = *reinterpret_cast<const uint8_t* const*>(g_ownerObjGlobalAddr);
    if (!obj || !IsReadableMemory(obj + g_pathA.mainSaveNameOff, 0x20)) return false;
    const uint8_t* s = obj + g_pathA.mainSaveNameOff;
    size_t len = 0, cap = 0;
    std::memcpy(&len, s + 0x10, sizeof(len));
    std::memcpy(&cap, s + 0x18, sizeof(cap));
    if (len == 0 || len >= outCap || len > 128) return false;
    const char* ptr = reinterpret_cast<const char*>(s);
    if (cap >= 0x10) {
        uintptr_t heapPtr = 0;
        std::memcpy(&heapPtr, s, sizeof(heapPtr));
        if (!heapPtr || !IsReadableMemory(reinterpret_cast<const void*>(heapPtr), len + 1)) return false;
        ptr = reinterpret_cast<const char*>(heapPtr);
    }
    for (size_t i = 0; i < len; ++i) {
        if (static_cast<unsigned char>(ptr[i]) < 0x20 || static_cast<unsigned char>(ptr[i]) >= 0x7F) return false;
    }
    std::memcpy(outBuf, ptr, len);
    outBuf[len] = '\0';
    return true;
}

static bool IsGameMainSaveOwnerTablePopulated() {
    if (!g_ownerObjGlobalAddr || !g_ownerObjAddOff) return false;
    if (!IsReadableMemory(reinterpret_cast<const void*>(g_ownerObjGlobalAddr), 8)) return false;
    const uint8_t* obj = *reinterpret_cast<const uint8_t* const*>(g_ownerObjGlobalAddr);
    if (!obj) return false;
    const uint8_t* tbl = obj + g_ownerObjAddOff + 0x280;
    if (!IsReadableMemory(tbl, 80)) return false;
    for (int i = 0; i < 80; ++i) {
        if (tbl[i] != 0) return true;
    }
    return false;
}

static bool ReadMainMenuOptionsFromBufferSEH(const uint8_t* disp, const uint8_t* slotPtr,
    int32_t& outFid, int32_t& outType, int32_t& outSlot, uint8_t& outFlags)
{
    outFid = -1;
    outType = -1;
    outSlot = -1;
    outFlags = 0;
    if (!disp || !IsReadableMemory(disp, 8)) return false;

    uint8_t rawDisp[8]{};
    uint8_t rawSlot[4]{};
    bool hasSlotBytes = false;
    int32_t fn0 = -1, fn1 = -1, typeFnVal = -1, slotFnVal = -1;

    __try {
        std::memcpy(rawDisp, disp, 8);
        if (slotPtr && IsReadableMemory(slotPtr, 4)) {
            std::memcpy(rawSlot, slotPtr, 4);
            hasSlotBytes = true;
        }
        outFlags = rawDisp[4];
        if ((outFlags & 0x01) == 0) return true; // valid read: set to Default (current DLC character)

        using GetFighterFn = uint8_t(__fastcall*)(const void*, uint8_t);
        using GetCostumeTypeFn = uint8_t(__fastcall*)(const void*);
        using GetSlotFn = int8_t(__fastcall*)(const void*);

        if (g_pathA.optGetFighterFn) {
            auto getFighter = reinterpret_cast<GetFighterFn>(g_pathA.optGetFighterFn);
            fn1 = static_cast<int32_t>(getFighter(disp, 1)); // rawFlag=1: read saved fighter without pre-login DLC check
            fn0 = static_cast<int32_t>(getFighter(disp, 0));
            outFid = fn1;
        }
        else {
            outFid = static_cast<int32_t>(rawDisp[0]);
        }

        if (g_pathA.optGetCostumeTypeFn) {
            typeFnVal = static_cast<int32_t>(reinterpret_cast<GetCostumeTypeFn>(g_pathA.optGetCostumeTypeFn)(disp));
            outType = typeFnVal;
            // If optGetFighterFn(disp, 0) hit its pre-login DLC fallback (fn0 != fn1), optGetCostumeTypeFn(disp)
            // can also fall back to 0 (Default 01). Recover the saved raw costume type byte when valid.
            if (fn0 >= 0 && fn1 >= 0 && fn0 != fn1 && outType == 0 && rawDisp[1] != 0) {
                const uint8_t rt = rawDisp[1];
                if (rt == 1 || rt == 10 || rt == 11 || rt == 20 || rt == 30 || rt == 50) {
                    outType = static_cast<int32_t>(rt);
                }
            }
        }
        else {
            outType = static_cast<int32_t>(rawDisp[1]);
        }

        if (outType == 50 && slotPtr && g_pathA.optGetSlotFn && hasSlotBytes) {
            slotFnVal = static_cast<int32_t>(reinterpret_cast<GetSlotFn>(g_pathA.optGetSlotFn)(slotPtr));
            outSlot = slotFnVal;
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }

    if constexpr (kEnableLogging) {
        static uint64_t s_lastRawHash = 0;
        uint64_t h = 14695981039346656037ull;
        for (uint8_t b : rawDisp) { h ^= b; h *= 1099511628211ull; }
        for (uint8_t b : rawSlot) { h ^= b; h *= 1099511628211ull; }
        h ^= static_cast<uint64_t>(fn0 & 0xFF) << 8;
        h ^= static_cast<uint64_t>(fn1 & 0xFF) << 16;
        h ^= static_cast<uint64_t>(typeFnVal & 0xFF) << 24;
        if (h != s_lastRawHash) {
            s_lastRawHash = h;
            DebugLog("[MAINMENU_DISP_RAW] disp=[%02X %02X %02X %02X %02X %02X %02X %02X] slot=[%02X %02X %02X %02X] fn0=%d fn1=%d typeFn=%d slotFn=%d -> fid=%d type=%d slot=%d",
                rawDisp[0], rawDisp[1], rawDisp[2], rawDisp[3], rawDisp[4], rawDisp[5], rawDisp[6], rawDisp[7],
                rawSlot[0], rawSlot[1], rawSlot[2], rawSlot[3],
                fn0, fn1, typeFnVal, slotFnVal, outFid, outType, outSlot);
        }
    }
    return true;
}

static bool ReadLiveMainMenuOptions(int32_t& outFid, int32_t& outType, int32_t& outSlot, uint8_t& outFlags) {
    outFid = -1;
    outType = -1;
    outSlot = -1;
    outFlags = 0;
    if (!g_pathA.optSystemPtrAddr || !IsReadableMemory(reinterpret_cast<const void*>(g_pathA.optSystemPtrAddr), 8)) return false;
    const uint8_t* optSys = *reinterpret_cast<const uint8_t* const*>(g_pathA.optSystemPtrAddr);
    if (!optSys || !IsReadableMemory(optSys + g_pathA.optDisplayOff, 8)) return false;
    const uint8_t* slotPtr = (g_pathA.optSlotOff && IsReadableMemory(optSys + g_pathA.optSlotOff, 4))
        ? (optSys + g_pathA.optSlotOff) : nullptr;
    return ReadMainMenuOptionsFromBufferSEH(optSys + g_pathA.optDisplayOff, slotPtr, outFid, outType, outSlot, outFlags);
}

static std::string GetFighterCodeById(int32_t fighterId);

static void ApplyMainMenuDisplayInfo(bool usesCustom, int32_t fid, int32_t slot, int32_t costumeType,
    const char* sourceTag, int32_t fallbackDefaultFid = -1)
{
    if (usesCustom && fid < 0) return;

    bool infoChanged = false;
    {
        std::lock_guard<std::mutex> lock(g_mainMenuDispMutex);
        // Never let a generic type=55 / slot=-1 poll overwrite an exact outfit from Options / global save
        if (usesCustom && costumeType == 55 && slot < 0 &&
            g_mainMenuDisp.known && g_mainMenuDisp.usesCustom &&
            g_mainMenuDisp.fighterId == fid && g_mainMenuDisp.costumeType != 55 &&
            sourceTag && std::strcmp(sourceTag, "OptionsDisplayMem") != 0 &&
            std::strcmp(sourceTag, "GlobalSaveBuf") != 0)
        {
            return;
        }
        if (!g_mainMenuDisp.known ||
            g_mainMenuDisp.usesCustom != usesCustom ||
            g_mainMenuDisp.fighterId != (usesCustom ? fid : -1) ||
            g_mainMenuDisp.slot != (usesCustom ? slot : -1) ||
            g_mainMenuDisp.costumeType != (usesCustom ? costumeType : 0))
        {
            g_mainMenuDisp.known = true;
            g_mainMenuDisp.usesCustom = usesCustom;
            g_mainMenuDisp.fighterId = usesCustom ? fid : -1;
            g_mainMenuDisp.slot = usesCustom ? slot : -1;
            g_mainMenuDisp.costumeType = usesCustom ? costumeType : 0;
            infoChanged = true;
        }
    }

    // Fresh-install pre-fill: if manual fighterId has not been initialized yet (< 0),
    // pre-fill the manual Character & Outfit dropdowns to match the player's Main Menu Character Display.
    bool prefilledManual = false;
    {
        std::lock_guard<std::mutex> lock(g_cfgMutex);
        if (g_cfg.fighterId < 0) {
            if (usesCustom && fid >= 0) {
                g_cfg.fighterId = fid;
                if (slot >= 0 && slot < kMaxCustomSlots) {
                    g_cfg.costumeCategory = static_cast<int>(CostumeCategory::CustomSlot);
                    g_cfg.customSlotIndex = slot;
                }
                else if (slot >= kMaxCustomSlots && slot < kMaxCustomSlots + kMaxSharedSlots) {
                    g_cfg.costumeCategory = static_cast<int>(CostumeCategory::SharedSlot);
                    g_cfg.sharedSlotIndex = slot - kMaxCustomSlots;
                }
                else {
                    g_cfg.costumeCategory = static_cast<int>(CostumeCategory::Preset);
                    int presetIdx = 0;
                    if (costumeType == 1) presetIdx = 1;
                    else if (costumeType == 10) presetIdx = 2;
                    else if (costumeType == 20 || costumeType == 30 || costumeType == 11) presetIdx = 3;
                    else if (costumeType >= 0 && costumeType < kMaxPresets) presetIdx = costumeType;
                    g_cfg.presetCostumeType = presetIdx;
                }
                auto& mem = g_cfg.charSlotMemory[g_cfg.fighterId];
                mem.costumeCategory = g_cfg.costumeCategory;
                mem.presetCostumeType = g_cfg.presetCostumeType;
                mem.customSlotIndex = g_cfg.customSlotIndex;
                mem.sharedSlotIndex = g_cfg.sharedSlotIndex;
                prefilledManual = true;
            }
            else if (!usesCustom && fallbackDefaultFid >= 0) {
                g_cfg.fighterId = fallbackDefaultFid;
                g_cfg.costumeCategory = static_cast<int>(CostumeCategory::Preset);
                g_cfg.presetCostumeType = 0;
                auto& mem = g_cfg.charSlotMemory[g_cfg.fighterId];
                mem.costumeCategory = g_cfg.costumeCategory;
                mem.presetCostumeType = 0;
                prefilledManual = true;
            }
        }
    }

    if (infoChanged) {
        if (usesCustom) {
            DebugLog("[MAINMENU_DISP] (%s) Main Menu Character Display: fighter=%d (%s) slot=%d type=%d",
                sourceTag ? sourceTag : "?", fid, GetFighterCodeById(fid).c_str(), slot, costumeType);
        }
        else {
            DebugLog("[MAINMENU_DISP] (%s) Main Menu Character Display: Default (Current DLC Character)",
                sourceTag ? sourceTag : "?");
        }
    }
    if (prefilledManual) {
        DebugLog("[FRESH_INIT] Pre-filled manual Character & Outfit dropdowns from Main Menu Character Display (%s).",
            sourceTag ? sourceTag : "?");
        RequestConfigSave();
    }
}

static void PruneInvalidFavorites(const PathASlotIndex& idx) {
    if (!idx.ready) return;
    int removedCount = 0;
    {
        std::lock_guard<std::mutex> lock(g_cfgMutex);
        for (auto it = g_cfg.favoriteOutfits.begin(); it != g_cfg.favoriteOutfits.end(); ) {
            bool valid = true;
            const std::string& fk = *it;
            const size_t us = fk.find('_');
            if (us != std::string::npos && us + 2 <= fk.size()) {
                try {
                    const int32_t fid = std::stoi(fk.substr(0, us));
                    const char kind = fk[us + 1];
                    const int num1 = std::stoi(fk.substr(us + 2));
                    const int slotIdx = num1 - 1;
                    if (kind == 'C') {
                        if (fid < 0 || fid >= 60 || slotIdx < 0 || slotIdx >= kMaxCustomSlots || !idx.customFilled[fid][slotIdx]) {
                            valid = false;
                        }
                    }
                    else if (kind == 'S') {
                        if (slotIdx < 0 || slotIdx >= kMaxSharedSlots || !idx.sharedFilled[slotIdx] || SharedSlotHiddenFor(idx, slotIdx, fid)) {
                            valid = false;
                        }
                    }
                }
                catch (...) {}
            }
            if (!valid) {
                DebugLog("[FAV_PRUNE] Auto-removed invalid/moved favorite outfit '%s'", fk.c_str());
                it = g_cfg.favoriteOutfits.erase(it);
                ++removedCount;
            }
            else {
                ++it;
            }
        }
    }
    if (removedCount > 0) {
        RequestConfigSave();
    }
}

static void ResolvePresetThumbMapMgr();

static void InspectLoadedCustomizeSaveData(uint8_t* mgr) {
    if (!mgr) return;

    PathASlotIndex idx{};
    idx.ready = true;
    int totalCustom = 0;
    int fightersWithCustom = 0;
    for (int f = 0; f < 60; ++f) {
        int c = 0;
        for (int s = 0; s < kMaxCustomSlots; ++s) {
            if (IsSlotPopulatedInMgr(mgr, f, s)) {
                idx.customFilled[f][s] = true;
                ++c;
            }
        }
        if (c > 0) {
            totalCustom += c;
            ++fightersWithCustom;
        }
    }
    for (int s = 0; s < kMaxSharedSlots; ++s) {
        idx.sharedOwner[s] = -1;
        const int bank = 60 + (s / 10);
        const int sub = s % 10;
        if (IsSlotPopulatedInMgr(mgr, bank, sub)) {
            idx.sharedFilled[s] = true;
            ++idx.sharedFilledCount;
        }
    }

    // Authoritative Shared Slot owner resolution:
    // (1) Live game owner table (Main Menu / Character Customization — updates live as slots change)
    // (2) Read-only "global" main profile save table (Title Screen — extracted on every boot with zero cache)
    if (idx.sharedFilledCount > 0) {
        int nativeKnown = 0, nativeMainSave = 0, nativeQueried = 0;
        const GetSharedSlotOwnerFn ownerFn = ResolveSharedSlotOwnerGetter(mgr);
        char ownersStr[512]{};
        size_t ownersLen = 0;
        if (ownerFn || g_pathA.hasMainSaveOwnerTable) {
            for (int s = 0; s < kMaxSharedSlots; ++s) {
                if (!idx.sharedFilled[s]) continue;
                ++nativeQueried;
                const int32_t o = ownerFn ? SafeCallSharedSlotOwner(ownerFn, mgr, 60 + (s / 10), s % 10) : 255;
                if (o >= 0 && o < 64) {
                    idx.sharedOwner[s] = o;
                    ++nativeKnown;
                }
                else if (g_pathA.hasMainSaveOwnerTable) {
                    const int b = s / 10;
                    const int u = s % 10;
                    const uint8_t flag = g_pathA.mainSaveOwnerTable[b * 20 + 10 + u];
                    const uint8_t owner = g_pathA.mainSaveOwnerTable[b * 20 + u];
                    if (flag != 0 && owner < 64) {
                        idx.sharedOwner[s] = static_cast<int32_t>(owner);
                        ++nativeMainSave;
                    }
                }
                if (ownersLen + 16 < sizeof(ownersStr)) {
                    const int n = std::snprintf(ownersStr + ownersLen, sizeof(ownersStr) - ownersLen, "S%d=%d ", s + 1, idx.sharedOwner[s]);
                    if (n > 0) ownersLen += static_cast<size_t>(n);
                }
            }
        }
        g_nativeOwnersIncomplete.store(ownerFn != nullptr && nativeKnown < nativeQueried, std::memory_order_release);
        DebugLog("[PATH_A_OWNERS] authoritative: getter=%s live=%d/%d mainSave=%d | %s",
            ownerFn ? "yes" : "no", nativeKnown, nativeQueried, nativeMainSave, ownersStr);
    }

    {
        std::lock_guard<std::mutex> lock(g_pathASlotIndexMutex);
        g_pathASlotIndex = idx;
    }

    PruneInvalidFavorites(idx);

    g_lastCustomizeMgrFingerprint.store(ComputeCustomizeMgrFingerprint(mgr), std::memory_order_release);
    DebugLog("[PATH_A_INDEX] Populated slots: %d personal slots across %d fighters | %d/%d shared slots filled",
        totalCustom, fightersWithCustom, idx.sharedFilledCount, kMaxSharedSlots);

    ResolvePresetThumbMapMgr();
}

// ---- Native Preset (Default 01-04) Thumbnail Map (read-only MSVC std::map walker) ----
// Tekken 8 stores exact per-character Default 01-04 thumbnail suffixes (e.g. lon_1p, lon_2p, lon_ranger, lon_sp01)
// in a nested std::map<int32_t fighterId, std::map<int32_t costumeType, std::string>> at [mgr + 0x20].
static uintptr_t g_presetThumbMgrAddr = 0;
static bool      g_presetThumbMgrIsPtr = true; // true = dereference *addr, false = addr itself is mgr
static uint32_t  g_presetThumbMgrAddOff = 0;
static uintptr_t g_presetThumbGetterFn = 0;    // void*(*)(void* parent, int32_t idx)
static int32_t   g_presetThumbGetterArg = 1;
static bool      g_presetThumbMgrTried = false;

static const uint8_t* SafeCallPresetThumbGetter(uintptr_t fnAddr, const void* parent, int32_t arg) {
    using GetSubMgrFn = const uint8_t* (__fastcall*)(const void*, int32_t);
    __try {
        return reinterpret_cast<GetSubMgrFn>(fnAddr)(parent, arg);
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

static const uint8_t* RbTreeFindInt32(const uint8_t* sentinel, int32_t key) {
    if (!sentinel || !IsReadableMemory(sentinel, 0x20)) return nullptr;
    const uint8_t* cur = *reinterpret_cast<const uint8_t* const*>(sentinel + 0x08); // _Root
    const uint8_t* best = sentinel;
    int guard = 0;
    while (cur && guard < 128 && IsReadableMemory(cur, 0x28)) {
        if (cur[0x19] != 0) break; // _Isnil
        int32_t k = 0;
        std::memcpy(&k, cur + 0x20, 4);
        if (k < key) {
            cur = *reinterpret_cast<const uint8_t* const*>(cur + 0x10); // _Right
        }
        else {
            best = cur;
            cur = *reinterpret_cast<const uint8_t* const*>(cur + 0x00); // _Left
        }
        ++guard;
    }
    if (!best || best == sentinel || !IsReadableMemory(best, 0x30) || best[0x19] != 0) return nullptr;
    int32_t bk = 0;
    std::memcpy(&bk, best + 0x20, 4);
    return (bk == key) ? best : nullptr;
}

static bool LookupPresetThumbSuffixSEH(const uint8_t* mgr, int32_t fighterId, int32_t costumeType, char* outBuf, size_t outCap) {
    if (!mgr || !outBuf || outCap < 4) return false;
    __try {
        if (!IsReadableMemory(mgr + 0x20, 8)) return false;
        const uint8_t* outerSent = *reinterpret_cast<const uint8_t* const*>(mgr + 0x20);
        const uint8_t* outerNode = RbTreeFindInt32(outerSent, fighterId);
        if (!outerNode || !IsReadableMemory(outerNode + 0x28, 8)) return false;
        const uint8_t* innerMap = *reinterpret_cast<const uint8_t* const*>(outerNode + 0x28);
        if (!innerMap || !IsReadableMemory(innerMap, 8)) return false;
        const uint8_t* innerSent = *reinterpret_cast<const uint8_t* const*>(innerMap);
        const uint8_t* innerNode = RbTreeFindInt32(innerSent, costumeType);
        if (!innerNode || !IsReadableMemory(innerNode + 0x28, 0x20)) return false;

        const uint8_t* s = innerNode + 0x28; // MSVC std::string
        size_t len = 0, cap = 0;
        std::memcpy(&len, s + 0x10, sizeof(len));
        std::memcpy(&cap, s + 0x18, sizeof(cap));
        if (len == 0 || len >= outCap || len > 120) return false;
        const char* ptr = reinterpret_cast<const char*>(s);
        if (cap >= 0x10) {
            uintptr_t heapPtr = 0;
            std::memcpy(&heapPtr, s, sizeof(heapPtr));
            if (!heapPtr || !IsReadableMemory(reinterpret_cast<const void*>(heapPtr), len + 1)) return false;
            ptr = reinterpret_cast<const char*>(heapPtr);
        }
        for (size_t i = 0; i < len; ++i) {
            if (static_cast<unsigned char>(ptr[i]) < 0x20 || static_cast<unsigned char>(ptr[i]) >= 0x7F) return false;
        }
        std::memcpy(outBuf, ptr, len);
        outBuf[len] = '\0';
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
    return false;
}

static std::string LookupPresetSlotThumbAssetPath(int32_t fighterId, int32_t presetIdx, const std::string& fighterCode, int32_t costumeTypeOverride = -1) {
    if (!g_presetThumbMgrAddr || fighterCode.empty() || presetIdx < 0 || presetIdx >= kMaxPresets) return {};
    const uint8_t* mgr = nullptr;
    if (g_presetThumbMgrIsPtr) {
        if (!IsReadableMemory(reinterpret_cast<const void*>(g_presetThumbMgrAddr), 8)) return {};
        mgr = *reinterpret_cast<const uint8_t* const*>(g_presetThumbMgrAddr);
    }
    else {
        mgr = reinterpret_cast<const uint8_t*>(g_presetThumbMgrAddr);
    }
    if (!mgr) return {};
    if (g_presetThumbGetterFn) {
        mgr = SafeCallPresetThumbGetter(g_presetThumbGetterFn, mgr, g_presetThumbGetterArg);
        if (!mgr) return {};
    }
    mgr += g_presetThumbMgrAddOff;

    static constexpr int32_t kDefaultCostumeTypes[kMaxPresets] = { 0, 1, 10, 20 };
    auto isValidSuffix = [](const char* s) -> bool {
        return s && s[0] != '\0' && !(s[0] == '-' && s[1] == '\0');
        };
    char suf[128]{};
    bool ok = false;
    if (costumeTypeOverride >= 0) {
        ok = LookupPresetThumbSuffixSEH(mgr, fighterId, costumeTypeOverride, suf, sizeof(suf)) && isValidSuffix(suf);
    }
    if (!ok) {
        const int32_t ct = kDefaultCostumeTypes[presetIdx];
        if (ct != costumeTypeOverride) {
            suf[0] = '\0';
            ok = LookupPresetThumbSuffixSEH(mgr, fighterId, ct, suf, sizeof(suf)) && isValidSuffix(suf);
        }
    }
    if (!ok && presetIdx == 3 && costumeTypeOverride != 30) {
        suf[0] = '\0';
        ok = LookupPresetThumbSuffixSEH(mgr, fighterId, 30, suf, sizeof(suf)) && isValidSuffix(suf);
    }
    if (!ok && presetIdx == 3 && costumeTypeOverride != 11) {
        suf[0] = '\0';
        ok = LookupPresetThumbSuffixSEH(mgr, fighterId, 11, suf, sizeof(suf)) && isValidSuffix(suf);
    }
    if (!ok || !isValidSuffix(suf)) return {};

    const std::string texName = std::string("T_UI_CS_Character_Slot_") + suf;
    return "/Game/UI/Rep_Texture/CS_Slot_Thumb/" + fighterCode + "/" + texName + "." + texName;
}

static void ResolvePresetThumbMapMgr() {
    if (g_presetThumbMgrTried) return;
    g_presetThumbMgrTried = true;

    const uintptr_t imgBase = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(imgBase);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(imgBase + dos->e_lfanew);
    const uintptr_t imgEnd = imgBase + nt->OptionalHeader.SizeOfImage;
    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    const WORD numSec = nt->FileHeader.NumberOfSections;

    // 1. Find "T_UI_CS_Character_Slot_" in read-only data
    uintptr_t strAddr = 0;
    for (WORD si = 0; si < numSec && !strAddr; ++si) {
        if ((sec[si].Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0) continue;
        if ((sec[si].Characteristics & IMAGE_SCN_MEM_READ) == 0) continue;
        const uintptr_t sStart = imgBase + sec[si].VirtualAddress;
        const size_t sSize = sec[si].Misc.VirtualSize;
        if (sStart < imgBase || sStart + sSize > imgEnd || sSize < 32) continue;
        const uint8_t* data = reinterpret_cast<const uint8_t*>(sStart);
        if (!IsReadableMemory(data, sSize)) continue;
        for (size_t i = 0; i + 24 <= sSize; ++i) {
            if (data[i] == 'T' && std::memcmp(data + i, "T_UI_CS_Character_Slot_", 23) == 0) {
                strAddr = sStart + i;
                break;
            }
        }
    }
    if (!strAddr) return;

    // 2. Find first .text LEA xref and walk back to function prologue (48 89 5C 24 08)
    uintptr_t builderFn = 0;
    for (WORD si = 0; si < numSec && !builderFn; ++si) {
        if (!(sec[si].Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        const uintptr_t sStart = imgBase + sec[si].VirtualAddress;
        const size_t sSize = sec[si].Misc.VirtualSize;
        const uint8_t* sb = reinterpret_cast<const uint8_t*>(sStart);
        if (!IsReadableMemory(sb, sSize)) continue;
        for (size_t i = 0; i + 7 <= sSize; ++i) {
            if ((sb[i] != 0x48 && sb[i] != 0x4C) || sb[i + 1] != 0x8D || (sb[i + 2] & 0xC7) != 0x05) continue;
            int32_t rel = 0;
            std::memcpy(&rel, sb + i + 3, 4);
            if (sStart + i + 7 + static_cast<intptr_t>(rel) != strAddr) continue;
            const size_t fStart = FindFuncStartBackwards(sb, i, 0x100);
            builderFn = sStart + fStart;
            break;
        }
    }
    if (!builderFn) return;

    // 3. Find callers of builderFn and extract rcx (mgr singleton + optional addOff)
    uintptr_t calls[16]{};
    int nCalls = 0;
    for (WORD si = 0; si < numSec && nCalls < 16; ++si) {
        if (!(sec[si].Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        const uint8_t* sb = reinterpret_cast<const uint8_t*>(imgBase + sec[si].VirtualAddress);
        const size_t sz = sec[si].Misc.VirtualSize;
        nCalls += ScanTextForRel32Call(sb, sz, builderFn, calls + nCalls, 16 - nCalls);
    }

    for (int ci = 0; ci < nCalls && !g_presetThumbMgrAddr; ++ci) {
        const uintptr_t ca = calls[ci];
        if (ca <= imgBase + 0x40 || !IsReadableMemory(reinterpret_cast<const void*>(ca - 0x40), 0x48)) continue;
        const uint8_t* bp = reinterpret_cast<const uint8_t*>(ca - 0x40);
        for (int k = 0x39; k >= 0; --k) {
            if (bp[k] == 0x48 && (bp[k + 1] == 0x8B || bp[k + 1] == 0x8D) && bp[k + 2] == 0x0D) {
                int32_t disp = 0;
                std::memcpy(&disp, bp + k + 3, 4);
                const uintptr_t tgt = (ca - 0x40) + k + 7 + static_cast<intptr_t>(disp);
                if (tgt >= imgBase && tgt + 8 <= imgEnd) {
                    g_presetThumbMgrAddr = tgt;
                    g_presetThumbMgrIsPtr = (bp[k + 1] == 0x8B);
                    // Check for BA <imm32> (mov edx, arg) right before the global load
                    for (int q = (k >= 8 ? k - 8 : 0); q + 5 <= k; ++q) {
                        if (bp[q] == 0xBA) {
                            int32_t arg = 1;
                            std::memcpy(&arg, bp + q + 1, 4);
                            if (arg >= 0 && arg <= 64) g_presetThumbGetterArg = arg;
                            break;
                        }
                    }
                    // Check for immediate CALL GetSubManager (E8 <rel32>) right after mov rcx, [rip+disp32]
                    if (k + 12 <= 0x40 && bp[k + 7] == 0xE8) {
                        int32_t crel = 0;
                        std::memcpy(&crel, bp + k + 8, 4);
                        const uintptr_t gfn = (ca - 0x40) + k + 12 + static_cast<intptr_t>(crel);
                        if (gfn >= imgBase + 0x1000 && gfn < imgEnd && IsReadableMemory(reinterpret_cast<const void*>(gfn), 16)) {
                            g_presetThumbGetterFn = gfn;
                        }
                    }
                    else {
                        for (int q = k + 7; q + 4 <= 0x40; ++q) {
                            if (bp[q] == 0x48 && bp[q + 1] == 0x83 && bp[q + 2] == 0xC1) {
                                g_presetThumbMgrAddOff = bp[q + 3];
                                break;
                            }
                            if (bp[q] == 0x48 && bp[q + 1] == 0x81 && bp[q + 2] == 0xC1 && q + 7 <= 0x40) {
                                std::memcpy(&g_presetThumbMgrAddOff, bp + q + 3, 4);
                                break;
                            }
                        }
                    }
                    break;
                }
            }
        }
    }

    if (g_presetThumbMgrAddr) {
        const std::string p1 = LookupPresetSlotThumbAssetPath(30, 0, "lon");
        const std::string p2 = LookupPresetSlotThumbAssetPath(30, 1, "lon");
        const std::string p3 = LookupPresetSlotThumbAssetPath(30, 2, "lon");
        const std::string p4 = LookupPresetSlotThumbAssetPath(30, 3, "lon");
        DebugLog("[PRESET_THUMB] Resolved mgr RVA=0x%llX (getterRVA=0x%llX arg=%d calls=%d) | lon P1=%s P2=%s P3=%s P4=%s",
            static_cast<unsigned long long>(g_presetThumbMgrAddr - imgBase),
            g_presetThumbGetterFn ? static_cast<unsigned long long>(g_presetThumbGetterFn - imgBase) : 0ull,
            g_presetThumbGetterArg, nCalls,
            p1.empty() ? "none" : p1.c_str(), p2.empty() ? "none" : p2.c_str(),
            p3.empty() ? "none" : p3.c_str(), p4.empty() ? "none" : p4.c_str());
    }
    else {
        DebugLog("[PRESET_THUMB] builderFn RVA=0x%llX had %d callers (no direct global rcx)",
            static_cast<unsigned long long>(builderFn - imgBase), nCalls);
        if (nCalls > 0 && calls[0] > imgBase + 0x40 && IsReadableMemory(reinterpret_cast<const void*>(calls[0] - 0x40), 0x48)) {
            const uint8_t* bp = reinterpret_cast<const uint8_t*>(calls[0] - 0x40);
            char hx[0x40 * 3 + 1]{};
            for (int q = 0; q < 0x40; ++q) std::snprintf(hx + q * 3, 4, "%02X ", bp[q]);
            DebugLog("[PRESET_THUMB]   caller0 RVA=0x%llX (-0x40): %s",
                static_cast<unsigned long long>(calls[0] - imgBase), hx);
        }
    }
}

static bool SanitizeSelectedOutfitAgainstLoadedSlots(const char* triggerTag, bool allowReload) {
    PathASlotIndex idxSnap{};
    {
        std::lock_guard<std::mutex> lock(g_pathASlotIndexMutex);
        idxSnap = g_pathASlotIndex;
    }
    if (!idxSnap.ready) return false;

    bool fixed = false;
    int32_t fixedFid = -1;
    int oldCat = 0, oldIdx = 0;
    {
        std::lock_guard<std::mutex> lock(g_cfgMutex);
        if (g_cfg.scopeMode == static_cast<int>(ScopeMode::StartScreenOnly) && g_cfg.fighterId >= 0) {
            if (g_cfg.costumeCategory == static_cast<int>(CostumeCategory::CustomSlot)) {
                const int sIdx = std::clamp(g_cfg.customSlotIndex, 0, kMaxCustomSlots - 1);
                const bool valid = (g_cfg.fighterId < 60 && idxSnap.customFilled[g_cfg.fighterId][sIdx]);
                if (!valid) {
                    oldCat = g_cfg.costumeCategory;
                    oldIdx = sIdx;
                    fixedFid = g_cfg.fighterId;
                    g_cfg.costumeCategory = static_cast<int>(CostumeCategory::Preset);
                    g_cfg.presetCostumeType = 0;
                    auto& mem = g_cfg.charSlotMemory[g_cfg.fighterId];
                    mem.costumeCategory = static_cast<int>(CostumeCategory::Preset);
                    mem.presetCostumeType = 0;
                    fixed = true;
                }
            }
            else if (g_cfg.costumeCategory == static_cast<int>(CostumeCategory::SharedSlot)) {
                const int sIdx = std::clamp(g_cfg.sharedSlotIndex, 0, kMaxSharedSlots - 1);
                const bool valid = (idxSnap.sharedFilled[sIdx] && !SharedSlotHiddenFor(idxSnap, sIdx, g_cfg.fighterId));
                if (!valid) {
                    oldCat = g_cfg.costumeCategory;
                    oldIdx = sIdx;
                    fixedFid = g_cfg.fighterId;
                    g_cfg.costumeCategory = static_cast<int>(CostumeCategory::Preset);
                    g_cfg.presetCostumeType = 0;
                    auto& mem = g_cfg.charSlotMemory[g_cfg.fighterId];
                    mem.costumeCategory = static_cast<int>(CostumeCategory::Preset);
                    mem.presetCostumeType = 0;
                    fixed = true;
                }
            }
        }
    }

    if (fixed) {
        DebugLog("[SLOT_FALLBACK] (%s) Saved %s %02d for fighter=%d is no longer populated -> fell back to Default 01",
            triggerTag ? triggerTag : "?",
            (oldCat == static_cast<int>(CostumeCategory::CustomSlot)) ? "Custom Slot" : "Shared Slot",
            oldIdx + 1, fixedFid);
        RequestConfigSave();
        if (allowReload && g_onTitleScreen.load(std::memory_order_acquire)) {
            g_pendingRefreshCharacter.store(true, std::memory_order_release);
        }
    }
    return fixed;
}

static bool RefreshCustomizeSlotsIfChanged(bool force, bool showToast, const char* triggerTag) {
    if (!g_pathACustomSavesReady.load(std::memory_order_acquire) || !g_pathA.customizeMgrPtrAddr) {
        if (force && showToast) {
            PushStatusToast("Custom slots are still loading...");
        }
        return false;
    }
    if (!IsReadableMemory(reinterpret_cast<const void*>(g_pathA.customizeMgrPtrAddr), 8)) return false;
    uint8_t* mgr = *reinterpret_cast<uint8_t**>(g_pathA.customizeMgrPtrAddr);
    if (!mgr) return false;

    const uint64_t fp = ComputeCustomizeMgrFingerprint(mgr);
    const uint64_t prevFp = g_lastCustomizeMgrFingerprint.load(std::memory_order_acquire);
    if (!force && fp != 0 && fp == prevFp && !g_nativeOwnersIncomplete.load(std::memory_order_acquire)) {
        return false; // Zero-cost early exit: no slots added, edited, moved, copied, or deleted
    }

    InspectLoadedCustomizeSaveData(mgr);
    SanitizeSelectedOutfitAgainstLoadedSlots(triggerTag, /*allowReload=*/true);
    g_thumbCacheDirty.store(true, std::memory_order_release);

    int totalPersonal = 0, totalShared = 0;
    {
        std::lock_guard<std::mutex> lock(g_pathASlotIndexMutex);
        for (int f = 0; f < 60; ++f) {
            for (int s = 0; s < kMaxCustomSlots; ++s) {
                if (g_pathASlotIndex.customFilled[f][s]) ++totalPersonal;
            }
        }
        totalShared = g_pathASlotIndex.sharedFilledCount;
    }

    const bool changed = (fp != prevFp);
    DebugLog("[PATH_A_REFRESH] (%s) %s -> %d personal, %d/%d shared (thumb cache invalidated)",
        triggerTag ? triggerTag : "unknown",
        changed ? "Detected slot changes" : "Manual refresh",
        totalPersonal, totalShared, kMaxSharedSlots);

    if (showToast) {
        char buf[128]{};
        if (changed) {
            std::snprintf(buf, sizeof(buf), "Custom slots updated (%d personal, %d shared)", totalPersonal, totalShared);
        }
        else {
            std::snprintf(buf, sizeof(buf), "Custom slots up to date (%d personal, %d shared)", totalPersonal, totalShared);
        }
        PushStatusToast(buf);
    }
    return changed;
}

static void TickPathACustomizeSaveLoader(bool titleOrSoloActive, bool onTitleScreen) {
    if (!g_pathA.resolved || g_pathA.done || g_pathA.failed) return;
    if (!titleOrSoloActive) return;
    if (g_pathA.earlyRetryAfterMs != 0 && !onTitleScreen && GetTickCount64() < g_pathA.earlyRetryAfterMs) return;
    g_pathA.earlyRetryAfterMs = 0;

    if (!IsReadableMemory(reinterpret_cast<const void*>(g_pathA.customizeMgrPtrAddr), 8) ||
        !IsReadableMemory(reinterpret_cast<const void*>(g_pathA.saveGameSysPtrAddr), 8))
    {
        return;
    }

    uint8_t* mgr = *reinterpret_cast<uint8_t**>(g_pathA.customizeMgrPtrAddr);
    void* saveSys = *reinterpret_cast<void**>(g_pathA.saveGameSysPtrAddr);
    if (!mgr || !saveSys) return;

    if (!IsWritableMemory(mgr, g_pathA.mgrResultFlagOff + 16)) {
        DebugLog("[PATH_A] CustomizeSaveDataManager %p failed writable bounds check -> aborting Path A safely.", mgr);
        g_pathA.failed = true;
        return;
    }

    void** saveVtbl = *reinterpret_cast<void***>(saveSys);
    if (!saveVtbl || !IsReadableMemory(saveVtbl, 0x48)) return;

    using CreateReadReqFn = void* (__fastcall*)(void* saveSys, void* outBuf, size_t bufSize, const char* filePrefix, uint32_t flag);
    using SubmitReqFn = void(__fastcall*)(void* saveSys, void* req);
    using ReleaseReqFn = void(__fastcall*)(void* saveSys, void* req);
    using IsReqDoneFn = uint8_t(__fastcall*)(void* req);

    auto createReadReq = reinterpret_cast<CreateReadReqFn>(saveVtbl[0x40 / 8]);
    auto submitReq = reinterpret_cast<SubmitReqFn>(saveVtbl[0x30 / 8]);
    auto releaseReq = reinterpret_cast<ReleaseReqFn>(saveVtbl[0x38 / 8]);
    auto isReqDone = reinterpret_cast<IsReqDoneFn>(g_pathA.isReqDoneAddr);
    if (!createReadReq || !submitReq || !releaseReq || !isReqDone) {
        g_pathA.failed = true;
        return;
    }

    if (!g_pathA.started) {
        g_pathA.started = true;
        g_pathA.curFileIdx = 0;
        DebugLog("[PATH_A] Starting non-blocking read-only load of customize_save_data_0..4 (mgr=%p, saveSys=%p)", mgr, saveSys);
    }

    // State 1: Waiting for active async read request to finish
    if (g_pathA.activeReq) {
        const uint8_t finished = isReqDone(g_pathA.activeReq);
        if (!finished) {
            if (GetTickCount64() - g_pathA.reqStartMs > 5000) {
                DebugLog("[PATH_A] Timeout waiting for customize_save_data_%d_ -> aborting Path A safely.", g_pathA.curFileIdx);
                releaseReq(saveSys, g_pathA.activeReq);
                g_pathA.activeReq = nullptr;
                g_pathA.ioBuf.clear();
                g_pathA.ioBuf.shrink_to_fit();
                g_pathA.failed = true;
            }
            return;
        }

        const uint8_t status = IsReadableMemory(static_cast<uint8_t*>(g_pathA.activeReq) + 0x38, 1)
            ? *(static_cast<uint8_t*>(g_pathA.activeReq) + 0x38)
            : 8;
        releaseReq(saveSys, g_pathA.activeReq);
        g_pathA.activeReq = nullptr;

        const int fIdx = g_pathA.curFileIdx;
        if (fIdx == 5) {
            if (status == 0 && g_pathA.mainSaveParamsOk &&
                g_pathA.mainSaveOwnerTblOff + 80 <= g_pathA.ioBuf.size())
            {
                std::memcpy(g_pathA.mainSaveOwnerTable,
                    g_pathA.ioBuf.data() + g_pathA.mainSaveOwnerTblOff, 80);
                g_pathA.hasMainSaveOwnerTable = true;
                DebugLog("[PATH_A_MAINSAVE] Completed read-only main profile save (flag=%u) status=0 -> owner table extracted!",
                    g_pathA.mainSaveAttemptFlag);

                // Also extract Options > Screen Settings > Main Menu Character Display straight from the decrypted "global" buffer!
                if (g_pathA.optDisplayOff > g_pathA.mainSaveDstOff) {
                    const size_t dispRel = static_cast<size_t>(g_pathA.optDisplayOff - g_pathA.mainSaveDstOff);
                    if (dispRel + 8 <= g_pathA.ioBuf.size()) {
                        const uint8_t* dispPtr = g_pathA.ioBuf.data() + dispRel;
                        const uint8_t* slotPtr = nullptr;
                        if (g_pathA.optSlotOff > g_pathA.mainSaveDstOff) {
                            const size_t slotRel = static_cast<size_t>(g_pathA.optSlotOff - g_pathA.mainSaveDstOff);
                            if (slotRel + 4 <= g_pathA.ioBuf.size()) {
                                slotPtr = g_pathA.ioBuf.data() + slotRel;
                            }
                        }
                        int32_t optFid = -1, optType = -1, optSlot = -1;
                        uint8_t optFlags = 0;
                        if (ReadMainMenuOptionsFromBufferSEH(dispPtr, slotPtr, optFid, optType, optSlot, optFlags)) {
                            const bool usesCustom = ((optFlags & 0x01) != 0 && optFid >= 0);
                            ApplyMainMenuDisplayInfo(usesCustom, optFid, optSlot, optType, "GlobalSaveBuf");
                        }
                    }
                }
                ++g_pathA.curFileIdx;
            }
            else if (status != 0 && g_pathA.mainSaveAttemptFlag != 0) {
                DebugLog("[PATH_A_MAINSAVE] Main profile save (flag=%u) returned status=%u -> retrying with flag=0",
                    g_pathA.mainSaveAttemptFlag, static_cast<unsigned>(status));
                g_pathA.mainSaveAttemptFlag = 0;
            }
            else {
                DebugLog("[PATH_A_MAINSAVE] Main profile save (flag=%u) status=%u -> continuing without main-save table",
                    g_pathA.mainSaveAttemptFlag, static_cast<unsigned>(status));
                ++g_pathA.curFileIdx;
            }
            return;
        }
        if (status == 0) {
            if (fIdx < 4) {
                for (int i = 0; i < 16; ++i) {
                    const size_t fighterSlotIdx = static_cast<size_t>(fIdx * 16 + i);
                    std::memcpy(
                        mgr + g_pathA.mgrSlotsOff + fighterSlotIdx * g_pathA.fighterSlotStride,
                        g_pathA.ioBuf.data() + static_cast<size_t>(i) * g_pathA.fighterSlotStride,
                        g_pathA.fighterSlotStride);
                    std::memcpy(
                        mgr + g_pathA.mgrThumbsOff + fighterSlotIdx * g_pathA.fighterThumbStride,
                        g_pathA.ioBuf.data() + g_pathA.fighterThumbSrcOff + static_cast<size_t>(i) * g_pathA.fighterThumbStride,
                        g_pathA.fighterThumbStride);
                }
            }
            else {
                std::memcpy(mgr + g_pathA.mgrFile4HdrOff, g_pathA.ioBuf.data(), 0xD0);
                std::memcpy(mgr + g_pathA.mgrFile4BodyOff, g_pathA.ioBuf.data() + 0xD0, g_pathA.file4BodySize);
            }
            mgr[g_pathA.mgrResultFlagOff + static_cast<size_t>(fIdx) * 2] = 0;
            mgr[g_pathA.mgrLoadedFlagOff + static_cast<size_t>(fIdx) * 2] = 1;
            ++g_pathA.filesLoadedCount;
        }
        if (fIdx == 0 && status != 0 && !onTitleScreen && g_pathA.earlyRetryCount < 20) {
            ++g_pathA.earlyRetryCount;
            g_pathA.earlyRetryAfterMs = GetTickCount64() + 500ull;
            DebugLog("[PATH_A] Early boot read of customize_save_data_0_ returned status=%u (retry %d/20 in 500ms)",
                static_cast<unsigned>(status), g_pathA.earlyRetryCount);
            return;
        }
        DebugLog("[PATH_A] Completed customize_save_data_%d_ status=%u", fIdx, static_cast<unsigned>(status));
        ++g_pathA.curFileIdx;
        return;
    }

    // State 2: Skip already-loaded files, or kick off the next file
    while (g_pathA.curFileIdx < 5 &&
        mgr[g_pathA.mgrLoadedFlagOff + static_cast<size_t>(g_pathA.curFileIdx) * 2] != 0)
    {
        DebugLog("[PATH_A] customize_save_data_%d_ already loaded by game -> skipping", g_pathA.curFileIdx);
        ++g_pathA.filesLoadedCount;
        ++g_pathA.curFileIdx;
    }

    if (g_pathA.curFileIdx == 5) {
        const bool alreadyLive = IsGameMainSaveOwnerTablePopulated();
        if (alreadyLive) {
            int32_t optFid = -1, optType = -1, optSlot = -1;
            uint8_t optFlags = 0;
            if (ReadLiveMainMenuOptions(optFid, optType, optSlot, optFlags)) {
                const bool usesCustom = ((optFlags & 0x01) != 0 && optFid >= 0);
                ApplyMainMenuDisplayInfo(usesCustom, optFid, optSlot, optType, "OptionsDisplayMem");
            }
        }
        if (!ResolveMainSaveReadParams(mgr) || alreadyLive) {
            ++g_pathA.curFileIdx;
        }
        else {
            if (!g_pathA.mainSaveFlagResolved) {
                g_pathA.mainSaveFlagResolved = true;
                uint32_t dynFlag = 0;
                if (g_pathA.mainSaveFlagFnAddr && g_ownerObjGlobalAddr &&
                    IsReadableMemory(reinterpret_cast<const void*>(g_ownerObjGlobalAddr), 8))
                {
                    const uint8_t* obj = *reinterpret_cast<const uint8_t* const*>(g_ownerObjGlobalAddr);
                    if (obj && SafeCallMainSaveFlagFn(g_pathA.mainSaveFlagFnAddr, obj + g_pathA.mainSaveDstOff, dynFlag)) {
                        g_pathA.mainSaveAttemptFlag = dynFlag;
                        DebugLog("[PATH_A_MAINSAVE] Flag getter returned flag=%u (0x%X)", dynFlag, dynFlag);
                    }
                }
            }
            char mainPrefix[128]{};
            if (!ReadMainSavePrefix(mainPrefix, sizeof(mainPrefix))) {
                DebugLog("[PATH_A_MAINSAVE] Main save prefix not initialized on Title Screen -> skipping");
                ++g_pathA.curFileIdx;
            }
            else {
                const size_t reqSize = g_pathA.mainSaveBufSize;
                if (g_pathA.ioBuf.size() < reqSize) {
                    g_pathA.ioBuf.assign(reqSize, 0);
                }
                else {
                    std::memset(g_pathA.ioBuf.data(), 0, reqSize);
                }
                void* req = createReadReq(saveSys, g_pathA.ioBuf.data(), reqSize, mainPrefix, g_pathA.mainSaveAttemptFlag);
                if (!req) {
                    DebugLog("[PATH_A_MAINSAVE] CreateReadRequest failed for \"%s\" (flag=%u) -> skipping",
                        mainPrefix, g_pathA.mainSaveAttemptFlag);
                    ++g_pathA.curFileIdx;
                }
                else {
                    DebugLog("[PATH_A_MAINSAVE] Starting read-only load of \"%s\" (size=0x%zX, flag=%u)",
                        mainPrefix, reqSize, g_pathA.mainSaveAttemptFlag);
                    submitReq(saveSys, req);
                    g_pathA.activeReq = req;
                    g_pathA.reqStartMs = GetTickCount64();
                    return;
                }
            }
        }
    }

    if (g_pathA.curFileIdx >= 6) {
        g_pathA.ioBuf.clear();
        g_pathA.ioBuf.shrink_to_fit();
        g_pathA.done = true;
        const bool ok = (g_pathA.filesLoadedCount > 0);
        g_pathACustomSavesReady.store(ok, std::memory_order_release);
        DebugLog("[PATH_A] Read-only customize save load finished! filesLoaded=%d/5 mainSaveOwners=%d",
            g_pathA.filesLoadedCount, g_pathA.hasMainSaveOwnerTable ? 1 : 0);
        if (ok) {
            InspectLoadedCustomizeSaveData(mgr);
            const bool sanitizedDeletedSlot = SanitizeSelectedOutfitAgainstLoadedSlots("PathALoad", /*allowReload=*/false);
            // If user already had Sync or a Custom/Shared slot configured in .ini and boot did not wait for it, refresh now
            Config cfgSnap;
            {
                std::lock_guard<std::mutex> lock(g_cfgMutex);
                cfgSnap = g_cfg;
            }
            if (onTitleScreen &&
                (sanitizedDeletedSlot ||
                    (!g_bootCustomSlotUsedReady.load(std::memory_order_acquire) &&
                        (cfgSnap.scopeMode == static_cast<int>(ScopeMode::FollowMainMenuSettings) ||
                            cfgSnap.costumeCategory != static_cast<int>(CostumeCategory::Preset)))))
            {
                g_pendingRefreshCharacter.store(true, std::memory_order_release);
            }
        }
        return;
    }

    const int fIdx = g_pathA.curFileIdx;
    const size_t reqSize = (fIdx < 4) ? g_pathA.file03BufSize : g_pathA.file4BufSize;
    if (g_pathA.ioBuf.size() < reqSize) {
        g_pathA.ioBuf.assign(reqSize, 0);
    }
    else {
        std::memset(g_pathA.ioBuf.data(), 0, reqSize);
    }

    char filePrefix[64]{};
    std::snprintf(filePrefix, sizeof(filePrefix), "customize_save_data_%d_", fIdx);
    void* req = createReadReq(saveSys, g_pathA.ioBuf.data(), reqSize, filePrefix, 1);
    if (!req) {
        DebugLog("[PATH_A] CreateReadRequest failed for %s -> skipping", filePrefix);
        ++g_pathA.curFileIdx;
        return;
    }
    submitReq(saveSys, req);
    g_pathA.activeReq = req;
    g_pathA.reqStartMs = GetTickCount64();
}

static bool FindNativeCostumeFuncsInBody(const uint8_t* body, size_t bodyLen, uintptr_t bodyAddr, uintptr_t imgBase, uintptr_t imgEnd,
    uintptr_t& outSetCostumeType, uintptr_t& outSetCustomizeSlot) {
    outSetCostumeType = 0;
    outSetCustomizeSlot = 0;
    if (!body || bodyLen < 32 || !IsReadableMemory(body, bodyLen)) return false;

    size_t afterCostumeCall = 0;

    // Pattern A: 33 D2 44 8D 42 37 48 8B C8 E8 <rel32>  (xor edx,edx; lea r8d,[rdx+0x37]; mov rcx,rax; call SetCostumeType)
    for (size_t i = 0; i + 14 <= bodyLen; ++i) {
        if (body[i] == 0x33 && body[i + 1] == 0xD2 &&
            body[i + 2] == 0x44 && body[i + 3] == 0x8D && body[i + 4] == 0x42 && body[i + 5] == 0x37 &&
            body[i + 6] == 0x48 && body[i + 7] == 0x8B && body[i + 8] == 0xC8 &&
            body[i + 9] == 0xE8)
        {
            int32_t rel = 0;
            std::memcpy(&rel, body + i + 10, sizeof(rel));
            const uintptr_t target = bodyAddr + i + 14 + static_cast<intptr_t>(rel);
            if (target >= imgBase + 0x1000 && target + 16 < imgEnd) {
                outSetCostumeType = target;
                afterCostumeCall = i + 14;
                break;
            }
        }
    }

    // Pattern B (future-compiler fallback): lea r8d,[rdx+0x37] OR mov r8d,0x37 followed within 10 bytes by E8 <rel32>
    if (!outSetCostumeType) {
        for (size_t i = 0; i + 16 <= bodyLen && !outSetCostumeType; ++i) {
            size_t afterConst = 0;
            if (body[i] == 0x44 && body[i + 1] == 0x8D && body[i + 2] == 0x42 && body[i + 3] == 0x37) {
                afterConst = i + 4;
            }
            else if (body[i] == 0x41 && body[i + 1] == 0xB8 && body[i + 2] == 0x37 && body[i + 3] == 0x00 && body[i + 4] == 0x00 && body[i + 5] == 0x00) {
                afterConst = i + 6;
            }
            if (afterConst > 0) {
                for (size_t k = afterConst; k + 5 <= bodyLen && k <= afterConst + 10; ++k) {
                    if (body[k] == 0xE8) {
                        int32_t rel = 0;
                        std::memcpy(&rel, body + k + 1, sizeof(rel));
                        const uintptr_t target = bodyAddr + k + 5 + static_cast<intptr_t>(rel);
                        if (target >= imgBase + 0x1000 && target + 16 < imgEnd) {
                            outSetCostumeType = target;
                            afterCostumeCall = k + 5;
                            break;
                        }
                    }
                }
            }
        }
    }

    if (!outSetCostumeType) return false;

    // Locate SetCustomizeSlot immediately following SetCostumeType:
    // Pattern: 33 D2 48 8B C8 E8 <rel32>  (xor edx,edx; mov rcx,rax; call SetCustomizeSlot)
    const size_t scanEnd = (afterCostumeCall + 40 <= bodyLen) ? (afterCostumeCall + 40) : bodyLen;
    for (size_t i = afterCostumeCall; i + 10 <= scanEnd; ++i) {
        if (body[i] == 0x33 && body[i + 1] == 0xD2 &&
            body[i + 2] == 0x48 && body[i + 3] == 0x8B && body[i + 4] == 0xC8 &&
            body[i + 5] == 0xE8)
        {
            int32_t rel = 0;
            std::memcpy(&rel, body + i + 6, sizeof(rel));
            const uintptr_t target = bodyAddr + i + 10 + static_cast<intptr_t>(rel);
            if (target >= imgBase + 0x1000 && target + 16 < imgEnd && target != outSetCostumeType) {
                outSetCustomizeSlot = target;
                break;
            }
        }
    }
    return true;
}

static void InstallNativeSetCostumeTypeHookOnce() {
    static bool s_attempted = false;
    if (s_attempted || !IsLiveObject(g_fnReqCharLoad)) return;
    s_attempted = true;

    const HMODULE hExe = GetModuleHandleW(nullptr);
    if (!hExe) return;
    const uintptr_t imgBase = reinterpret_cast<uintptr_t>(hExe);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(imgBase);
    if (!IsReadableMemory(dos, sizeof(IMAGE_DOS_HEADER)) || dos->e_magic != IMAGE_DOS_SIGNATURE) return;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(imgBase + dos->e_lfanew);
    if (!IsReadableMemory(nt, sizeof(IMAGE_NT_HEADERS)) || nt->Signature != IMAGE_NT_SIGNATURE) return;
    const uintptr_t imgEnd = imgBase + nt->OptionalHeader.SizeOfImage;

    const uint8_t* execPtr = reinterpret_cast<const uint8_t*>(g_fnReqCharLoad->ExecFunction);
    const uintptr_t execAddr = reinterpret_cast<uintptr_t>(execPtr);
    if (!execPtr || execAddr < imgBase || execAddr >= imgEnd) return;

    const size_t scanMax = (execAddr + 0x300 <= imgEnd) ? 0x300 : static_cast<size_t>(imgEnd - execAddr);
    if (!IsReadableMemory(execPtr, scanMax)) return;

    uintptr_t foundSetCostumeAddr = 0;
    uintptr_t foundSetSlotAddr = 0;
    size_t ccRun = 0;
    for (size_t i = 0; i + 5 <= scanMax && !foundSetCostumeAddr; ++i) {
        if (i >= 32) {
            if (execPtr[i] == 0xCC) {
                if (++ccRun >= 6) break;
            }
            else {
                ccRun = 0;
            }
        }
        if (execPtr[i] == 0xE8 || execPtr[i] == 0xE9) {
            int32_t rel = 0;
            std::memcpy(&rel, execPtr + i + 1, sizeof(rel));
            uintptr_t callee = execAddr + i + 5 + static_cast<intptr_t>(rel);
            if (callee < imgBase + 0x1000 || callee + 32 >= imgEnd) continue;

            // Follow 1-hop JMP trampoline if present
            const uint8_t* cPtr = reinterpret_cast<const uint8_t*>(callee);
            if (IsReadableMemory(cPtr, 5) && cPtr[0] == 0xE9) {
                int32_t jrel = 0;
                std::memcpy(&jrel, cPtr + 1, sizeof(jrel));
                const uintptr_t jumped = callee + 5 + static_cast<intptr_t>(jrel);
                if (jumped >= imgBase + 0x1000 && jumped + 32 < imgEnd) {
                    callee = jumped;
                    cPtr = reinterpret_cast<const uint8_t*>(callee);
                }
            }

            const size_t bodyLen = (callee + 0x300 <= imgEnd) ? 0x300 : static_cast<size_t>(imgEnd - callee);
            FindNativeCostumeFuncsInBody(cPtr, bodyLen, callee, imgBase, imgEnd, foundSetCostumeAddr, foundSetSlotAddr);
        }
    }

    ResolvePathACustomizeSaveLoader(imgBase, imgEnd, nt, foundSetSlotAddr);

    if (!foundSetCostumeAddr) {
        DebugLog("[COSTUME_HOOK] Could not locate native SetCostumeType inside RequestCharacterLoad.");
        return;
    }

    HANDLE initMutex = OpenHookInitMutex();
    if (initMutex) WaitForSingleObject(initMutex, 5000);
    MH_Initialize();

    void* targetType = reinterpret_cast<void*>(foundSetCostumeAddr);
    const MH_STATUS s1 = MH_CreateHook(targetType, reinterpret_cast<void*>(&hkNativeSetCostumeType), reinterpret_cast<void**>(&oNativeSetCostumeType));
    const MH_STATUS s2 = (s1 == MH_OK || s1 == MH_ERROR_ALREADY_CREATED) ? MH_EnableHook(targetType) : s1;

    MH_STATUS s3 = MH_UNKNOWN, s4 = MH_UNKNOWN;
    if (foundSetSlotAddr) {
        void* targetSlot = reinterpret_cast<void*>(foundSetSlotAddr);
        s3 = MH_CreateHook(targetSlot, reinterpret_cast<void*>(&hkNativeSetCustomizeSlot), reinterpret_cast<void**>(&oNativeSetCustomizeSlot));
        s4 = (s3 == MH_OK || s3 == MH_ERROR_ALREADY_CREATED) ? MH_EnableHook(targetSlot) : s3;
        if (s4 == MH_OK || s4 == MH_ERROR_ENABLED) {
            g_nativeSetCustomizeSlotAddr = targetSlot;
        }
    }

    if (g_pathA.titleSetupBodyAddr) {
        void* targetSetup = reinterpret_cast<void*>(g_pathA.titleSetupBodyAddr);
        const MH_STATUS s5 = MH_CreateHook(targetSetup, reinterpret_cast<void*>(&hkNativeTitleSetupData), reinterpret_cast<void**>(&oNativeTitleSetupData));
        const MH_STATUS s6 = (s5 == MH_OK || s5 == MH_ERROR_ALREADY_CREATED) ? MH_EnableHook(targetSetup) : s5;
        if (s6 == MH_OK || s6 == MH_ERROR_ENABLED) {
            g_nativeTitleSetupDataAddr = targetSetup;
        }
    }

    if (initMutex) {
        ReleaseMutex(initMutex);
        CloseHandle(initMutex);
    }

    if (s2 == MH_OK || s2 == MH_ERROR_ENABLED) {
        DebugLog("[COSTUME_HOOK] Hooked native SetCostumeType at rva=0x%llX (OK) | SetCustomizeSlot at rva=0x%llX (%s) | TitleSetupData at rva=0x%llX (%s)",
            static_cast<unsigned long long>(foundSetCostumeAddr - imgBase),
            foundSetSlotAddr ? static_cast<unsigned long long>(foundSetSlotAddr - imgBase) : 0ull,
            g_nativeSetCustomizeSlotAddr ? "OK" : "SKIP",
            g_pathA.titleSetupBodyAddr ? static_cast<unsigned long long>(g_pathA.titleSetupBodyAddr - imgBase) : 0ull,
            g_nativeTitleSetupDataAddr ? "OK" : "SKIP");
    }
    else {
        DebugLog("[COSTUME_HOOK] Failed to hook SetCostumeType at rva=0x%llX (s1=%d s2=%d)",
            static_cast<unsigned long long>(foundSetCostumeAddr - imgBase), static_cast<int>(s1), static_cast<int>(s2));
    }
}

static void ResolveRuntimeRefsOnce() {
    if (g_runtimeRefsResolved || !g_gobjects) return;
    g_runtimeRefsResolved = true;

    const int32_t total = g_gobjects->Num();
    for (int32_t i = 0; i < total; ++i) {
        SDK::UObject* obj = g_gobjects->GetByIndex(i);
        if (!IsLikelyValidUObjectPtr(obj) || !IsLikelyValidUObjectPtr(obj->Class)) continue;
        if ((static_cast<uint32_t>(obj->Flags) & kDestroyedObjFlags) != 0) continue;

        if (ObjNameEquals(obj->Class, "Class")) {
            if (!g_clsTitleWidget && ObjNameEquals(obj, "PolarisUMGTitle"))
                g_clsTitleWidget = static_cast<SDK::UClass*>(obj);
            else if (!g_clsMainMenuWidget && ObjNameEquals(obj, "PolarisUMGMainMenu"))
                g_clsMainMenuWidget = static_cast<SDK::UClass*>(obj);
            else if (!g_clsTitleSwitcher && ObjNameEquals(obj, "PolarisTitleCharacterSwithcer"))
                g_clsTitleSwitcher = static_cast<SDK::UClass*>(obj);
            else if (!g_clsSoloCharLoad && ObjNameEquals(obj, "PolarisSoloCharacterLoadActor"))
                g_clsSoloCharLoad = static_cast<SDK::UClass*>(obj);
            else if (!g_clsMoviePlayer && ObjNameEquals(obj, "PolarisMoviePlayer"))
                g_clsMoviePlayer = static_cast<SDK::UClass*>(obj);
            else if (!g_clsSkyLight && ObjNameEquals(obj, "SkyLight"))
                g_clsSkyLight = static_cast<SDK::UClass*>(obj);
            else if (!g_clsPostProcessVol && ObjNameEquals(obj, "PostProcessVolume"))
                g_clsPostProcessVol = static_cast<SDK::UClass*>(obj);
            else if (!g_clsPolarisNiagara && ObjNameEquals(obj, "PolarisNiagaraActor"))
                g_clsPolarisNiagara = static_cast<SDK::UClass*>(obj);
            else if (!g_clsCustomizeSlotSel && ObjNameEquals(obj, "PolarisUMGCustomizeSlotSelect"))
                g_clsCustomizeSlotSel = static_cast<SDK::UClass*>(obj);
            else if (!g_clsPolarisCharActor && ObjNameEquals(obj, "PolarisCharacterActor"))
                g_clsPolarisCharActor = static_cast<SDK::UClass*>(obj);
        }
        else if (IsLikelyValidUObjectPtr(obj->Outer) && ObjNameEquals(obj->Class, "Function")) {
            if (ObjNameEquals(obj->Outer, "KismetSystemLibrary")) {
                if (ObjNameEquals(obj, "MakeSoftObjectPath")) g_fnMakeSoftObjectPath = static_cast<SDK::UFunction*>(obj);
                else if (ObjNameEquals(obj, "Conv_SoftObjPathToSoftObjRef")) g_fnConvSoftObjToRef = static_cast<SDK::UFunction*>(obj);
                else if (ObjNameEquals(obj, "LoadAsset_Blocking")) g_fnLoadAssetBlocking = static_cast<SDK::UFunction*>(obj);
            }
            else if (ObjNameEquals(obj->Outer, "KismetTextLibrary")) {
                if (ObjNameEquals(obj, "Conv_TextToString")) g_fnConvTextToString = static_cast<SDK::UFunction*>(obj);
            }
            else if (ObjNameEquals(obj->Outer, "PolarisUMGFunctionLibrary")) {
                if (ObjNameEquals(obj, "GetLocalizeText")) g_fnGetLocalizeText = static_cast<SDK::UFunction*>(obj);
            }
            else if (ObjNameEquals(obj->Outer, "ProfileBlueprintFunctionLibrary")) {
                if (ObjNameEquals(obj, "GetCharacterStringIdentifier")) g_fnGetCharStrId = static_cast<SDK::UFunction*>(obj);
                else if (ObjNameEquals(obj, "GetStringFighterId")) g_fnGetStringFighterId = static_cast<SDK::UFunction*>(obj);
                else if (ObjNameEquals(obj, "GetCharacterShortNameTextId")) g_fnGetCharShortName = static_cast<SDK::UFunction*>(obj);
                else if (ObjNameEquals(obj, "GetCharacterCustomizeSlotText")) g_fnGetSlotText = static_cast<SDK::UFunction*>(obj);
            }
            else if (ObjNameEquals(obj->Outer, "PolarisTitleCharacterSwithcer")) {
                if (ObjNameEquals(obj, "SetupData")) g_fnTitleSwitcherSetup = static_cast<SDK::UFunction*>(obj);
            }
            else if (ObjNameEquals(obj->Outer, "PolarisSoloCharacterLoadActor")) {
                if (ObjNameEquals(obj, "RequestCharacterLoad")) g_fnReqCharLoad = static_cast<SDK::UFunction*>(obj);
                else if (ObjNameEquals(obj, "RequestCharacterUnload")) g_fnReqCharUnload = static_cast<SDK::UFunction*>(obj);
                else if (ObjNameEquals(obj, "InMainMenu")) g_fnSoloInMainMenu = static_cast<SDK::UFunction*>(obj);
                else if (ObjNameEquals(obj, "IsLoaded")) g_fnSoloIsLoaded = static_cast<SDK::UFunction*>(obj);
                else if (ObjNameEquals(obj, "IsUnLoaded")) g_fnSoloIsUnLoaded = static_cast<SDK::UFunction*>(obj);
            }
            else if (ObjNameEquals(obj->Outer, "Actor")) {
                if (ObjNameEquals(obj, "K2_GetActorLocation")) g_fnActorGetLoc = static_cast<SDK::UFunction*>(obj);
                else if (ObjNameEquals(obj, "K2_SetActorLocation")) g_fnActorSetLoc = static_cast<SDK::UFunction*>(obj);
                else if (ObjNameEquals(obj, "K2_GetActorRotation")) g_fnActorGetRot = static_cast<SDK::UFunction*>(obj);
                else if (ObjNameEquals(obj, "K2_SetActorLocationAndRotation")) g_fnActorSetLocRot = static_cast<SDK::UFunction*>(obj);
            }
            else if (ObjNameEquals(obj->Outer, "CineCameraActor")) {
                if (ObjNameEquals(obj, "GetCineCameraComponent")) g_fnCineGetComp = static_cast<SDK::UFunction*>(obj);
            }
            else if (ObjNameEquals(obj->Outer, "CineCameraComponent")) {
                if (ObjNameEquals(obj, "SetCurrentAperture")) g_fnCineSetAperture = static_cast<SDK::UFunction*>(obj);
            }
            else if (ObjNameEquals(obj->Outer, "SkyLightComponent")) {
                if (ObjNameEquals(obj, "SetIntensity")) g_fnSkyLightSetInt = static_cast<SDK::UFunction*>(obj);
            }
            else if (ObjNameEquals(obj->Outer, "Widget")) {
                if (ObjNameEquals(obj, "IsInViewport")) g_fnWidgetIsInViewport = static_cast<SDK::UFunction*>(obj);
            }
        }
        else if (obj->IsDefaultObject()) {
            if (!g_cdoKismetSysLib && ObjNameEquals(obj->Class, "KismetSystemLibrary"))
                g_cdoKismetSysLib = obj;
            else if (!g_cdoKismetTextLib && ObjNameEquals(obj->Class, "KismetTextLibrary"))
                g_cdoKismetTextLib = obj;
            else if (!g_cdoProfileLib && ObjNameEquals(obj->Class, "ProfileBlueprintFunctionLibrary"))
                g_cdoProfileLib = obj;
            else if (!g_cdoPolarisUmgLib && ObjNameEquals(obj->Class, "PolarisUMGFunctionLibrary"))
                g_cdoPolarisUmgLib = obj;
        }
    }

    DebugLog("[RESOLVER] Classes: Title=%p MainMenu=%p Switcher=%p SoloLoad=%p CharActor=%p Movie=%p SkyLight=%p PPV=%p Niagara=%p SlotSel=%p",
        g_clsTitleWidget, g_clsMainMenuWidget, g_clsTitleSwitcher, g_clsSoloCharLoad, g_clsPolarisCharActor,
        g_clsMoviePlayer, g_clsSkyLight, g_clsPostProcessVol, g_clsPolarisNiagara, g_clsCustomizeSlotSel);
    DebugLog("[RESOLVER] CDOs: KismetSys=%p KismetText=%p ProfileLib=%p PolarisUmgLib=%p",
        g_cdoKismetSysLib, g_cdoKismetTextLib, g_cdoProfileLib, g_cdoPolarisUmgLib);
    DebugLog("[RESOLVER] Funcs: GetCharStrId=%p GetLocalizeText=%p GetCharShort=%p GetSlotText=%p LoadAsset=%p ReqCharLoad=%p ReqUnload=%p IsLoaded=%p IsUnLoaded=%p TitleSetup=%p SetAperture=%p SkySetInt=%p",
        g_fnGetCharStrId, g_fnGetLocalizeText, g_fnGetCharShortName, g_fnGetSlotText,
        g_fnLoadAssetBlocking, g_fnReqCharLoad, g_fnReqCharUnload, g_fnSoloIsLoaded, g_fnSoloIsUnLoaded,
        g_fnTitleSwitcherSetup, g_fnCineSetAperture, g_fnSkyLightSetInt);

    InstallNativeSetCostumeTypeHookOnce();
}

// ------------------------- Shared ProcessEvent Bus (TK8_ASI_PE_BUS_V1) -------------------------

static constexpr wchar_t  kPeBusPropName[] = L"TK8_ASI_PE_BUS_V1";
static constexpr uint32_t kPeBusMagic = 0x544B3850u;
static constexpr uint32_t kPeBusVersion = 1u;

using SharedPeCallbackFn = bool(__fastcall*)(SDK::UObject*, SDK::UFunction*, void*, ProcessEventFn);

struct SharedProcessEventBus {
    uint32_t           magic;
    uint32_t           version;
    ProcessEventFn     originalProcessEvent;
    volatile LONG      callbackCount;
    SharedPeCallbackFn callbacks[32];
};

static SharedProcessEventBus* g_peBus = nullptr;

static void InvokeRawPE(SDK::UObject* obj, SDK::UFunction* fn, void* params) {
    if (!IsLikelyValidUObjectPtr(obj) || !IsLikelyValidUObjectPtr(fn)) return;
    ProcessEventFn pe = (g_peBus && g_peBus->originalProcessEvent) ? g_peBus->originalProcessEvent : oProcessEvent;
    if (pe) pe(obj, fn, params);
}

static void __fastcall SharedProcessEventDispatch(SDK::UObject* obj, SDK::UFunction* fn, void* params) {
    SharedProcessEventBus* bus = g_peBus;
    if (!bus || !bus->originalProcessEvent) return;

    const LONG count = ReadAcquire(&bus->callbackCount);
    for (LONG i = 0; i < count && i < 32; ++i) {
        SharedPeCallbackFn cb = bus->callbacks[i];
        if (cb && cb(obj, fn, params, bus->originalProcessEvent))
            return;
    }
    bus->originalProcessEvent(obj, fn, params);
}

static bool AttachToSharedProcessEventBus(HWND hwnd, void* peAddr, HANDLE initMutex, SharedPeCallbackFn cb) {
    if (!hwnd || !peAddr || !cb) return false;

    bool locked = false;
    if (initMutex) {
        const DWORD wr = WaitForSingleObject(initMutex, 15000);
        if (wr == WAIT_OBJECT_0 || wr == WAIT_ABANDONED) locked = true;
        else return false;
    }

    bool ok = false;
    auto* bus = reinterpret_cast<SharedProcessEventBus*>(GetPropW(hwnd, kPeBusPropName));
    const bool validExisting = bus && IsReadableMemory(bus, sizeof(SharedProcessEventBus)) &&
        bus->magic == kPeBusMagic && bus->version == kPeBusVersion && bus->originalProcessEvent != nullptr;

    if (!validExisting) {
        bus = static_cast<SharedProcessEventBus*>(
            HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(SharedProcessEventBus)));
        if (bus) {
            bus->magic = kPeBusMagic;
            bus->version = kPeBusVersion;
            g_peBus = bus;

            bool hookCreated = false;
            MH_STATUS st = MH_CreateHook(peAddr, reinterpret_cast<void*>(&SharedProcessEventDispatch),
                reinterpret_cast<void**>(&bus->originalProcessEvent));
            if (st == MH_OK) {
                hookCreated = true;
                st = MH_EnableHook(peAddr);
            }

            if (st == MH_OK && SetPropW(hwnd, kPeBusPropName, reinterpret_cast<HANDLE>(bus))) {
                oProcessEvent = bus->originalProcessEvent;
                ok = true;
            }
            else {
                if (hookCreated) {
                    MH_DisableHook(peAddr);
                    MH_RemoveHook(peAddr);
                }
                g_peBus = nullptr;
                HeapFree(GetProcessHeap(), 0, bus);
                bus = nullptr;
            }
        }
    }
    else {
        g_peBus = bus;
        oProcessEvent = bus->originalProcessEvent;
        ok = true;
    }

    if (ok && bus) {
        const LONG count = bus->callbackCount;
        if (count >= 0 && count < 32) {
            bus->callbacks[count] = cb;
            MemoryBarrier();
            InterlockedIncrement(&bus->callbackCount);
        }
        else {
            ok = false;
        }
    }

    if (locked) ReleaseMutex(initMutex);
    return ok;
}

// ------------------------- Dynamic UE5 Helper Wrappers (GameThread ONLY) -------------------------

static SDK::UFunction* FindFunctionOnStruct(SDK::UStruct* st, const char* funcName) {
    if (!IsLikelyValidUObjectPtr(st) || !funcName) return nullptr;
    const size_t nameLen = std::strlen(funcName);
    SDK::UStruct* cur = st;
    for (int depth = 0; depth < 16 && IsLikelyValidUObjectPtr(cur); ++depth) {
        SDK::UField* child = cur->Children;
        for (int guard = 0; guard < 512 && IsLikelyValidUObjectPtr(child); ++guard) {
            if (g_namePool && FNameEquals(child->Name, funcName, nameLen)) {
                return static_cast<SDK::UFunction*>(child);
            }
            child = child->Next;
        }
        cur = cur->SuperStruct;
    }
    return nullptr;
}

static SDK::UObject* LoadAssetByPath(const std::wstring& assetPathW) {
    if (assetPathW.empty() || !g_cdoKismetSysLib || !g_fnMakeSoftObjectPath ||
        !g_fnConvSoftObjToRef || !g_fnLoadAssetBlocking) {
        return nullptr;
    }

    struct MakeSoftPathParams {
        SDK::FString         PathString;
        SDK::FSoftObjectPath ReturnValue;
        uint8_t              ExtraPad[0x20]{};
    } p1{};
    p1.PathString = SDK::FString(assetPathW.c_str());
    InvokeRawPE(g_cdoKismetSysLib, g_fnMakeSoftObjectPath, &p1);

    struct ConvSoftRefParams {
        SDK::FSoftObjectPath              SoftObjectPath;
        SDK::TSoftObjectPtr<SDK::UObject> ReturnValue;
        uint8_t                           ExtraPad[0x20]{};
    } p2{};
    p2.SoftObjectPath = p1.ReturnValue;
    InvokeRawPE(g_cdoKismetSysLib, g_fnConvSoftObjToRef, &p2);

    struct LoadAssetParams {
        SDK::TSoftObjectPtr<SDK::UObject> Asset;
        SDK::UObject* ReturnValue;
        uint8_t                           ExtraPad[0x20]{};
    } p3{};
    p3.Asset = p2.ReturnValue;
    p3.ReturnValue = nullptr;
    InvokeRawPE(g_cdoKismetSysLib, g_fnLoadAssetBlocking, &p3);

    return IsLiveObject(p3.ReturnValue) ? p3.ReturnValue : nullptr;
}

static SDK::UObject* LoadSoftObjectPtrBlocking(const SDK::TSoftObjectPtr<SDK::UObject>& softPtr) {
    if (!g_cdoKismetSysLib || !g_fnLoadAssetBlocking) return nullptr;
    struct LoadAssetParams {
        SDK::TSoftObjectPtr<SDK::UObject> Asset;
        SDK::UObject* ReturnValue;
        uint8_t                           ExtraPad[0x20]{};
    } p3{};
    p3.Asset = softPtr;
    p3.ReturnValue = nullptr;
    InvokeRawPE(g_cdoKismetSysLib, g_fnLoadAssetBlocking, &p3);
    return IsLiveObject(p3.ReturnValue) ? p3.ReturnValue : nullptr;
}

static std::string CallConvTextToString(const SDK::FText& txt) {
    if (!g_cdoKismetTextLib || !g_fnConvTextToString) return {};
    struct {
        SDK::FText   InText;
        SDK::FString ReturnValue;
    } p{};
    p.InText = txt;
    InvokeRawPE(g_cdoKismetTextLib, g_fnConvTextToString, &p);
    return p.ReturnValue.ToString();
}

static std::string CallGetLocalizeText(const std::string& textId) {
    if (textId.empty() || !g_cdoPolarisUmgLib || !g_fnGetLocalizeText) return {};
    const std::wstring idW = Utf8ToWide(textId);
    struct {
        SDK::FString ID;
        SDK::FText   ReturnValue;
        uint8_t      ExtraPad[0x18]{};
    } p{};
    p.ID = SDK::FString(idW.c_str());
    InvokeRawPE(g_cdoPolarisUmgLib, g_fnGetLocalizeText, &p);
    return CallConvTextToString(p.ReturnValue);
}

static bool IsAlphaFolderCode(const std::string& s) {
    if (s.size() < 2 || s.size() > 8) return false;
    for (char ch : s) {
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z'))) return false;
    }
    return true;
}

static bool CallGetFighterString(int32_t fighterId, std::string& outName, std::string& outCode) {
    outName.clear();
    outCode.clear();
    if (!g_cdoProfileLib) return false;

    std::string strIdRes;
    std::string strFighterRes;
    std::string shortNameId;

    // 1. Shipping-safe fighter folder identifiers (e.g. "grl", "zbr", "lon")
    if (g_fnGetCharStrId) {
        struct {
            int32_t      fighter_id;
            bool         is_upper;
            uint8_t      Pad_5[3];
            SDK::FString ReturnValue;
            uint8_t      ExtraPad[0x10]{};
        } idp{};
        idp.fighter_id = fighterId;
        idp.is_upper = false;
        InvokeRawPE(g_cdoProfileLib, g_fnGetCharStrId, &idp);
        strIdRes = idp.ReturnValue.ToString();
    }

    if (g_fnGetStringFighterId) {
        struct {
            int32_t      fighter_id;
            bool         is_upper;
            uint8_t      Pad_5[3];
            SDK::FString ReturnValue;
            uint8_t      ExtraPad[0x10]{};
        } idp{};
        idp.fighter_id = fighterId;
        idp.is_upper = false;
        InvokeRawPE(g_cdoProfileLib, g_fnGetStringFighterId, &idp);
        strFighterRes = idp.ReturnValue.ToString();
    }

    if (g_fnGetCharShortName) {
        struct {
            int32_t      fighter_id;
            uint8_t      Pad_4[4];
            SDK::FString ReturnValue;
            uint8_t      ExtraPad[0x10]{};
        } snp{};
        snp.fighter_id = fighterId;
        InvokeRawPE(g_cdoProfileLib, g_fnGetCharShortName, &snp);
        shortNameId = snp.ReturnValue.ToString();
    }

    // Prefer a pure alphabetic 3-letter folder code (e.g. "grl", "zbr", "lon")
    if (IsAlphaFolderCode(strIdRes)) outCode = strIdRes;
    else if (IsAlphaFolderCode(strFighterRes)) outCode = strFighterRes;
    else if (!strIdRes.empty()) outCode = strIdRes;
    else outCode = strFighterRes;

    // Filter out invalid / dummy / unplayable / placeholder IDs
    std::string lowerCode = outCode;
    for (char& ch : lowerCode) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    if (lowerCode.empty() || lowerCode == "unknown" || lowerCode == "none" ||
        lowerCode == "null" || lowerCode == "invalid" || lowerCode == "0" || lowerCode.size() < 2) {
        return false;
    }

    // Playable fighters always have a valid localization text ID starting with "TEXT_" (filters out NPC/boss placeholders like htj, dek, xxa..xxg)
    if (shortNameId.rfind("TEXT_", 0) != 0) {
        return false;
    }

    // Convert Tekken 8 localization key (e.g. "TEXT_000_UI_CHARACTER_053") -> localized fighter name (e.g. "VICTOR")
    std::string localized = CallGetLocalizeText(shortNameId);
    if (fighterId == 0 || fighterId == 8 || fighterId == 30) {
        DebugLog("[ROSTER_PROBE] id=%d code='%s' shortId='%s' localized='%s'",
            fighterId, lowerCode.c_str(), shortNameId.c_str(), localized.c_str());
    }

    if (!localized.empty() && localized != shortNameId) {
        outName = localized;
    }
    else {
        // Fallback if localization table wasn't ready yet
        outName = lowerCode;
        for (char& ch : outName) if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
    }

    outCode = lowerCode;
    return true;
}

static std::string CallGetCharacterCustomizeSlotText(int32_t fighterId, int32_t costumeType, int32_t slotNo) {
    if (!g_cdoProfileLib || !g_fnGetSlotText) return {};
    struct {
        int32_t    fighter_id;
        int32_t    costume_type;
        int32_t    slot_no;
        uint8_t    Pad_C[4];
        SDK::FText ReturnValue;
    } p{};
    p.fighter_id = fighterId;
    p.costume_type = costumeType;
    p.slot_no = slotNo;
    InvokeRawPE(g_cdoProfileLib, g_fnGetSlotText, &p);
    return CallConvTextToString(p.ReturnValue);
}

static bool CallSoloInMainMenu(SDK::UObject* soloLoadActor) {
    if (!IsLiveObject(soloLoadActor) || !g_fnSoloInMainMenu) return false;
    struct { bool ReturnValue; } p{ false };
    InvokeRawPE(soloLoadActor, g_fnSoloInMainMenu, &p);
    return p.ReturnValue;
}

static bool CallSoloIsLoaded(SDK::UObject* soloLoadActor) {
    if (!IsLiveObject(soloLoadActor) || !g_fnSoloIsLoaded) return false;
    struct { bool ReturnValue; } p{ false };
    InvokeRawPE(soloLoadActor, g_fnSoloIsLoaded, &p);
    return p.ReturnValue;
}

static bool CallSoloIsUnLoaded(SDK::UObject* soloLoadActor) {
    if (!IsLiveObject(soloLoadActor) || !g_fnSoloIsUnLoaded) return false;
    struct { bool ReturnValue; } p{ false };
    InvokeRawPE(soloLoadActor, g_fnSoloIsUnLoaded, &p);
    return p.ReturnValue;
}

static bool CallWidgetIsInViewport(SDK::UObject* w) {
    if (!IsLiveObject(w) || !g_fnWidgetIsInViewport) return false;
    struct { bool ReturnValue; } p{ false };
    InvokeRawPE(w, g_fnWidgetIsInViewport, &p);
    return p.ReturnValue;
}

static SDK::FVector CallGetActorLocation(SDK::AActor* actor) {
    SDK::FVector zero{};
    if (!IsLiveObject(actor) || !g_fnActorGetLoc) return zero;
    struct { SDK::FVector ReturnValue; } p{};
    InvokeRawPE(actor, g_fnActorGetLoc, &p);
    return p.ReturnValue;
}

static SDK::FRotator CallGetActorRotation(SDK::AActor* actor) {
    SDK::FRotator zero{};
    if (!IsLiveObject(actor) || !g_fnActorGetRot) return zero;
    struct { SDK::FRotator ReturnValue; } p{};
    InvokeRawPE(actor, g_fnActorGetRot, &p);
    return p.ReturnValue;
}

static void CallSetActorLocation(SDK::AActor* actor, const SDK::FVector& loc) {
    if (!IsLiveObject(actor) || !g_fnActorSetLoc) return;
    struct {
        SDK::FVector    NewLocation;
        bool            bSweep;
        uint8_t         Pad_19[7];
        SDK::FHitResult SweepHitResult;
        bool            bTeleport;
        bool            ReturnValue;
        uint8_t         Pad_10A[6];
    } p{};
    p.NewLocation = loc;
    p.bSweep = false;
    p.bTeleport = true;
    InvokeRawPE(actor, g_fnActorSetLoc, &p);
}

static void CallSetActorLocationAndRotation(SDK::AActor* actor, const SDK::FVector& loc, const SDK::FRotator& rot) {
    if (!IsLiveObject(actor) || !g_fnActorSetLocRot) return;
    struct {
        SDK::FVector    NewLocation;
        SDK::FRotator   NewRotation;
        bool            bSweep;
        uint8_t         Pad_31[7];
        SDK::FHitResult SweepHitResult;
        bool            bTeleport;
        bool            ReturnValue;
        uint8_t         Pad_122[6];
    } p{};
    p.NewLocation = loc;
    p.NewRotation = rot;
    p.bSweep = false;
    p.bTeleport = true;
    InvokeRawPE(actor, g_fnActorSetLocRot, &p);
}

static SDK::UCineCameraComponent* CallGetCineCameraComponent(SDK::AActor* cineCam) {
    if (!IsLiveObject(cineCam) || !g_fnCineGetComp) return nullptr;
    struct { SDK::UCineCameraComponent* ReturnValue; } p{ nullptr };
    InvokeRawPE(cineCam, g_fnCineGetComp, &p);
    return IsLiveObject(p.ReturnValue) ? p.ReturnValue : nullptr;
}

static void CallSetCurrentAperture(SDK::UCineCameraComponent* comp, float aperture) {
    if (!IsLiveObject(comp) || !g_fnCineSetAperture) return;
    struct { float NewCurrentAperture; } p{ aperture };
    InvokeRawPE(comp, g_fnCineSetAperture, &p);
}

static void CallSkyLightSetIntensity(SDK::USkyLightComponent* comp, float intensity) {
    if (!IsLiveObject(comp) || !g_fnSkyLightSetInt) return;
    struct { float NewIntensity; } p{ intensity };
    InvokeRawPE(comp, g_fnSkyLightSetInt, &p);
}

// ------------------------- Dynamic Fighter Roster Discovery -------------------------

struct FighterEntry {
    int32_t     id = 0;
    std::string name;
    std::string code; // 3-letter folder codename (e.g. "zbr", "grl", "wlf")
    std::string label;
};

static std::mutex                g_rosterMutex;
static std::vector<FighterEntry> g_roster;
static bool                      g_rosterScanned = false;

static std::string GetFighterCodeById(int32_t id) {
    std::lock_guard<std::mutex> lock(g_rosterMutex);
    for (const auto& f : g_roster) {
        if (f.id == id) return f.code;
    }
    return {};
}

static std::string GetFighterLabelById(int32_t id) {
    std::lock_guard<std::mutex> lock(g_rosterMutex);
    for (const auto& f : g_roster) {
        if (f.id == id) return f.label;
    }
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "Fighter ID %d", id);
    return buf;
}

static void DiscoverFightersOnGameThread() {
    ResolveRuntimeRefsOnce();
    if (!g_cdoProfileLib || (!g_fnGetCharStrId && !g_fnGetStringFighterId)) {
        DebugLog("[ROSTER] ProfileLibrary fighter functions unavailable (cdo=%p strId=%p strFighter=%p)",
            g_cdoProfileLib, g_fnGetCharStrId, g_fnGetStringFighterId);
        return;
    }

    std::vector<FighterEntry> found;
    found.reserve(64);
    int skippedCount = 0;

    // Probe 0..127 so all current AND future DLC playable fighters are auto-discovered (unplayable/unknown filtered out)
    for (int32_t id = 0; id <= 127; ++id) {
        // ID 32 (got = Azazel) is a non-playable Story Mode boss that still has a HUD short-name text ID
        if (id == 32) {
            ++skippedCount;
            continue;
        }
        std::string displayName;
        std::string code;
        if (!CallGetFighterString(id, displayName, code) || code == "got") {
            ++skippedCount;
            continue;
        }

        FighterEntry e{};
        e.id = id;
        e.name = displayName;
        e.code = code;
        if constexpr (kIsTestBuild) {
            char buf[128]{};
            std::snprintf(buf, sizeof(buf), "%s (%s) [ID %d]", e.name.c_str(), e.code.c_str(), e.id);
            e.label = buf;
        }
        else {
            e.label = e.name;
        }
        found.push_back(std::move(e));
    }

    // Sort all playable fighters (base roster + DLC) alphabetically by character name.
    std::sort(found.begin(), found.end(), [](const FighterEntry& a, const FighterEntry& b) {
        if (a.name != b.name) return a.name < b.name;
        return a.id < b.id;
        });

    {
        std::lock_guard<std::mutex> lock(g_rosterMutex);
        g_roster = found;
        g_rosterScanned = !found.empty();
    }

    DebugLog("[ROSTER] Discovered %zu playable fighters dynamically (filtered out %d non-playable/unknown IDs):",
        found.size(), skippedCount);
    for (const auto& f : found) {
        DebugLog("  ID=%3d  code=%-5s  name=%s", f.id, f.code.c_str(), f.name.c_str());
    }
}

// ------------------------- Dynamic Slot Availability & Shared-Slot Auto-Filter -------------------------

struct ProbedSlotInfo {
    bool        available = false;
    int32_t     costumeType = -1;
    std::string label;
};

struct ProbedFighterSlots {
    int32_t        fighterId = -1;
    bool           probed = false;
    ProbedSlotInfo presets[kMaxPresets]{};
};

static std::mutex         g_slotsMutex;
static ProbedFighterSlots g_probedSlots;
// Confirmed Tekken 8 costume_type enum IDs: Presets = {0, 1, 10, 30}, Custom/Shared = 50 (slot 0..9 = Custom, 10..39 = Shared)
static int32_t            g_presetCostumeTypeIds[kMaxPresets] = { 0, 1, 10, 30 };
static int32_t            g_customSlotCostumeType = 50;
static int32_t            g_presetAssetFighterId = -1;
static std::string        g_presetAssetPaths[kMaxPresets];

static void ProbeFighterSlotsOnGameThread(int32_t fighterId) {
    ResolveRuntimeRefsOnce();
    if (fighterId < 0 || !g_cdoProfileLib || !g_fnGetSlotText) return;

    ProbedFighterSlots res{};
    res.fighterId = fighterId;
    res.probed = true;

    // Auto-verify Tekken 8's Preset (0,1,10,30) and Custom/Shared (50) enum IDs dynamically
    int32_t discoveredPresets[kMaxPresets] = { 0, 1, 10, 30 };
    int32_t discoveredCustomType = 50;
    {
        for (int t = 0; t <= 60; ++t) {
            std::string v0 = CallGetCharacterCustomizeSlotText(fighterId, t, 0);
            std::string v1 = CallGetCharacterCustomizeSlotText(fighterId, t, 1);
            std::string v10 = CallGetCharacterCustomizeSlotText(fighterId, t, 10);

            if (v0 == "Default 01") discoveredPresets[0] = t;
            else if (v0 == "Default 02") discoveredPresets[1] = t;
            else if (v0 == "Default 03") discoveredPresets[2] = t;
            else if (v0 == "Default 04") discoveredPresets[3] = t;

            if (v0 != v1 && (v0.rfind("Custom ", 0) == 0 || v10.rfind("Shared ", 0) == 0)) {
                discoveredCustomType = t;
            }
        }
        DebugLog("[SLOTS] Fighter %d (%s) enums: P1=%d P2=%d P3=%d P4=%d | Custom/Shared=%d",
            fighterId, GetFighterCodeById(fighterId).c_str(),
            discoveredPresets[0], discoveredPresets[1], discoveredPresets[2], discoveredPresets[3],
            discoveredCustomType);
    }

    // 1. 4 Presets using the real Tekken 8 costume_type enum values (0, 1, 10, 30 / 20 / 11)
    for (int i = 0; i < kMaxPresets; ++i) {
        res.presets[i].available = true;
        res.presets[i].costumeType = discoveredPresets[i];
        char buf[32]{};
        std::snprintf(buf, sizeof(buf), "Default %02d", i + 1);
        res.presets[i].label = buf;
    }

    // Probe real Preset CustomizeSet assets: /Game/Character/Item/Customize_Set/<code>/CS_<code>_<suffix>.CS_<code>_<suffix>
    // Verified from Customize_Set: base roster uses 1p, 2p, 1p_v1, 1p_v2; DLCs also use 1p_p / sp01.
    std::string discoveredPresetPaths[kMaxPresets];
    const std::string fCode = GetFighterCodeById(fighterId);
    if (!fCode.empty()) {
        static const char* kPresetSuffixes[kMaxPresets][5] = {
            { "1p",    nullptr, nullptr, nullptr, nullptr },
            { "2p",    "1p_p",  nullptr, nullptr, nullptr },
            { "1p_v1", "1p_p",  "sp01",  "3p",    nullptr },
            { "1p_v2", "1p_p",  "sp01",  "4p",    nullptr }
        };
        std::string foundSummary;
        for (int pIdx = 0; pIdx < kMaxPresets; ++pIdx) {
            for (int c = 0; c < 5 && kPresetSuffixes[pIdx][c]; ++c) {
                const std::string suf = kPresetSuffixes[pIdx][c];
                const std::string assetPath = "/Game/Character/Item/Customize_Set/" + fCode + "/CS_" + fCode + "_" + suf + ".CS_" + fCode + "_" + suf;
                bool alreadyUsed = false;
                for (int prev = 0; prev < pIdx; ++prev) {
                    if (discoveredPresetPaths[prev] == assetPath) { alreadyUsed = true; break; }
                }
                if (alreadyUsed) continue;
                SDK::UObject* obj = LoadAssetByPath(Utf8ToWide(assetPath));
                if (obj) {
                    discoveredPresetPaths[pIdx] = assetPath;
                    if (!foundSummary.empty()) foundSummary += ", ";
                    foundSummary += "P" + std::to_string(pIdx + 1) + "=" + suf;
                    break;
                }
            }
        }
        DebugLog("[COSTUME_PROBE] Fighter %d (%s) CustomizeSet presets: [%s]",
            fighterId, fCode.c_str(), foundSummary.empty() ? "none" : foundSummary.c_str());
    }

    // Diagnostic (test builds only): log loaded UCustomizeSet objects currently in memory
    if constexpr (kIsTestBuild) {
        if (g_gobjects) {
            std::string csList;
            int csCount = 0;
            const int32_t total = g_gobjects->Num();
            for (int32_t i = 0; i < total && csCount < 10; ++i) {
                SDK::UObject* obj = g_gobjects->GetByIndex(i);
                if (!IsLikelyValidUObjectPtr(obj) || !IsLikelyValidUObjectPtr(obj->Class)) continue;
                if ((static_cast<uint32_t>(obj->Flags) & kDestroyedObjFlags) != 0) continue;
                if (obj->IsDefaultObject()) continue;
                if (!ObjNameEquals(obj->Class, "CustomizeSet")) continue;
                std::string pkg = IsLikelyValidUObjectPtr(obj->Outer) ? GetObjNameSafe(obj->Outer) : "";
                std::string nm = GetObjNameSafe(obj);
                if (csCount > 0) csList += " | ";
                csList += pkg + "." + nm;
                ++csCount;
            }
            if (csCount > 0) {
                DebugLog("[COSTUME_PROBE] Loaded CustomizeSet assets (%d): %s", csCount, csList.c_str());
            }
        }
    }

    {
        std::lock_guard<std::mutex> lock(g_slotsMutex);
        for (int i = 0; i < kMaxPresets; ++i) {
            g_presetCostumeTypeIds[i] = discoveredPresets[i];
            g_presetAssetPaths[i] = discoveredPresetPaths[i];
        }
        g_presetAssetFighterId = fighterId;
        g_customSlotCostumeType = discoveredCustomType;
        g_probedSlots = std::move(res);
    }
}

// ------------------------- Title Screen Scene State & Live Overrides -------------------------

static std::atomic<bool> g_inMainMenu{ false };
static std::atomic<int>  g_lastActiveSeqNo{ -1 };

// Cached live MainMenu_PL / Sublevel actors (GameThread ONLY)
static SafeObjRef<SDK::UObject>           g_titleWidget;
static SafeObjRef<SDK::UObject>           g_charSwitchActor;    // BP_CharacterSwitch_C (BP_LevelSwitch_5)
static SafeObjRef<SDK::UObject>           g_soloCharBpActor;    // BP_PolarisSoloCharacter_C
static SafeObjRef<SDK::UObject>           g_soloCharLoadActor;  // APolarisSoloCharacterLoadActor
static SafeObjRef<SDK::UObject>           g_seqControlActor;    // BP_SequenceControl_C
static SafeObjRef<SDK::UObject>           g_seqSelectActor;     // SequenceSelect_C
static SafeObjRef<SDK::UObject>           g_camControlActor;    // BP_CameraControl_C
static SafeObjRef<SDK::AActor>            g_mainCineCamActor;   // CineCameraActor_main
static SafeObjRef<SDK::ASkyLight>         g_skyLightActor;      // SkyLight_1

struct CapturedSmokeActor {
    SafeObjRef<SDK::AActor> actor;
    SDK::FVector            baseLoc{};
    bool                    hasBase = false;
};
static std::vector<CapturedSmokeActor> g_smokeActors;
static bool g_smokeActorsScanned = false;

// Captured vanilla baselines so exiting the Title Screen or resetting restores 100% cleanly
static bool         g_hasSkyLightBaseline = false;
static float        g_vanillaSkyLightIntensity = 30.0f;

// Vanilla boot character snapshot (captured BEFORE our first Title override so Title Screen Only restores Default DLC cleanly)
static bool                 g_bootVanillaCaptured = false;
static std::atomic<int32_t> g_bootVanillaFighterId{ -1 };
static int32_t              g_bootVanillaSlot = -1;
static int32_t              g_bootVanillaCostumeType = 55;
static std::string          g_bootVanillaOverridePath;

// Drift-proof camera baseline tracking (handles both animated sequencer frames and static frames)
static bool          g_hasLastCamWrite = false;
static SDK::AActor* g_lastCamActorPtr = nullptr;
static SDK::FVector  g_camBaseLoc{};
static SDK::FRotator g_camBaseRot{};
static SDK::FVector  g_lastWrittenCamLoc{};
static SDK::FRotator g_lastWrittenCamRot{};
static bool          g_hasApertureBaseline = false;
static float         g_vanillaAperture = 2.8f;
static bool          g_loggedCamTick = false;

struct RawTArray {
    void* Data;
    int32_t Num;
    int32_t Max;
};

struct CapturedPointLight {
    SafeObjRef<SDK::AActor> actor;
    SDK::FVector            baseLoc{};
    bool                    hasBase = false;
};
static std::vector<CapturedPointLight> g_capturedLights;
static int g_capturedLightsSeqNo = -999;

struct CapturedPPV {
    SafeObjRef<SDK::APostProcessVolume> actor;
    float                               baseBias = 0.0f;
    bool                                baseOverride = false;
};
static std::vector<CapturedPPV> g_capturedPPVs;
static int g_capturedPPVsSeqNo = -999;

static bool    g_syntheticReloadInProgress = false;
static bool    g_overrodeCharacterOnTitle = false;
static bool    g_sceneOverridesApplied = false;
static int32_t g_activeSubLevelFighterId = -1;

enum class SceneTransitionMode : int {
    None = 0,
    Hold = 1, // Cam 00..06: hold custom framing & lighting steady during "Connecting to servers..."
    FadeOut = 2  // Smoothly ease camera & lighting slider offsets from 1.0 -> 0.0 into vanilla Main Menu
};
static SceneTransitionMode   g_sceneTransMode = SceneTransitionMode::None;
static ULONGLONG             g_sceneTransStartMs = 0;
static ULONGLONG             g_sceneTransDurationMs = 850ull;
static CameraLightingProfile g_sceneTransProfile{};
static ULONGLONG             g_sceneHoldMainMenuStartMs = 0;
static ULONGLONG             g_suppressFadePpvUntilMs = 0;

static CameraLightingProfile ScaleProfileTowardVanilla(const CameraLightingProfile& src, float alpha) {
    const float a = std::clamp(alpha, 0.0f, 1.0f);
    CameraLightingProfile out{};
    out.camHeight = src.camHeight * a;
    out.camRotation = src.camRotation * a;
    out.camDistance = src.camDistance * a;
    out.camHorizontal = src.camHorizontal * a;
    out.aperture = (src.aperture > 0.05f && a > 0.001f)
        ? (g_vanillaAperture + (src.aperture - g_vanillaAperture) * a)
        : 0.0f;
    out.lightRotation = src.lightRotation * a;
    out.lightHeight = src.lightHeight * a;
    out.lightDistance = src.lightDistance * a;
    out.sceneBrightness = src.sceneBrightness * a;
    const float vanillaSky = g_hasSkyLightBaseline ? g_vanillaSkyLightIntensity : 30.0f;
    out.skyLightIntensity = vanillaSky + (src.skyLightIntensity - vanillaSky) * a;
    out.smokeOffset = src.smokeOffset * a;
    return out;
}

static void BeginSceneTransitionFadeOutIfHolding(ULONGLONG durationMs = 850ull, const char* reason = "MainMenu") {
    if (g_sceneTransMode == SceneTransitionMode::Hold) {
        const ULONGLONG now = GetTickCount64();
        g_sceneTransMode = SceneTransitionMode::FadeOut;
        g_sceneTransStartMs = now;
        g_sceneTransDurationMs = durationMs;
        g_sceneHoldMainMenuStartMs = 0;
        // Keep FadePostProcessVolume pinned for 1600 ms so Tekken 8's 1.0s post-transition fade tail cannot blink black.
        g_suppressFadePpvUntilMs = now + 1600ull;
        DebugLog("[SCENE] (%s) Main Menu camera glide started -> smoothly easing custom sliders to vanilla over %llu ms",
            reason ? reason : "?", static_cast<unsigned long long>(durationMs));
    }
}

static void ComputeEffectiveTargetLoad(const Config& cfg, int32_t& outFighterId, int32_t& outCustomizeSlot, int32_t& outCostumeType, std::string& outOverridePath, bool& outShouldOverride, bool allowPendingCustomSaves = false) {
    outShouldOverride = false;
    outOverridePath.clear();

    if (cfg.scopeMode == static_cast<int>(ScopeMode::FollowMainMenuSettings)) {
        const MainMenuDisplayInfo mm = GetMainMenuDisplayInfoCopy();
        if (mm.known && mm.usesCustom && mm.fighterId >= 0) {
            outFighterId = mm.fighterId;
            outCustomizeSlot = mm.slot;
            outCostumeType = mm.costumeType;
            outShouldOverride = true;
        }
        return;
    }

    // ScopeMode::StartScreenOnly
    if (cfg.fighterId < 0) return;
    outFighterId = cfg.fighterId;
    int32_t presetEnumIds[kMaxPresets]{ 0, 1, 10, 30 };
    std::string presetPaths[kMaxPresets];
    bool hasProbedPaths = false;
    int32_t customType = 50;
    {
        std::lock_guard<std::mutex> lock(g_slotsMutex);
        for (int i = 0; i < kMaxPresets; ++i) presetEnumIds[i] = g_presetCostumeTypeIds[i];
        if (g_presetAssetFighterId == cfg.fighterId) {
            hasProbedPaths = true;
            for (int i = 0; i < kMaxPresets; ++i) presetPaths[i] = g_presetAssetPaths[i];
        }
        customType = g_customSlotCostumeType;
    }

    const bool customSavesReady = allowPendingCustomSaves || g_pathACustomSavesReady.load(std::memory_order_acquire);
    PathASlotIndex idxSnap{};
    if (g_pathACustomSavesReady.load(std::memory_order_acquire)) {
        std::lock_guard<std::mutex> lock(g_pathASlotIndexMutex);
        idxSnap = g_pathASlotIndex;
    }

    bool forceDefault01Fallback = false;
    if (customSavesReady && cfg.costumeCategory == static_cast<int>(CostumeCategory::CustomSlot)) {
        const int sIdx = std::clamp(cfg.customSlotIndex, 0, kMaxCustomSlots - 1);
        const bool slotValid = !idxSnap.ready || (cfg.fighterId >= 0 && cfg.fighterId < 60 && idxSnap.customFilled[cfg.fighterId][sIdx]);
        if (slotValid) {
            outCustomizeSlot = sIdx;
            outCostumeType = customType; // 50
            outOverridePath.clear();
            outShouldOverride = true;
            return;
        }
        forceDefault01Fallback = true;
    }
    if (customSavesReady && cfg.costumeCategory == static_cast<int>(CostumeCategory::SharedSlot)) {
        const int sIdx = std::clamp(cfg.sharedSlotIndex, 0, kMaxSharedSlots - 1);
        const bool slotValid = !idxSnap.ready || (idxSnap.sharedFilled[sIdx] && !SharedSlotHiddenFor(idxSnap, sIdx, cfg.fighterId));
        if (slotValid) {
            outCustomizeSlot = kMaxCustomSlots + sIdx; // 10..39
            outCostumeType = customType; // 50
            outOverridePath.clear();
            outShouldOverride = true;
            return;
        }
        forceDefault01Fallback = true;
    }

    // Preset Costumes (01-04)
    const int pIdx = forceDefault01Fallback ? 0 : std::clamp(cfg.presetCostumeType, 0, kMaxPresets - 1);
    outCustomizeSlot = -1;
    outCostumeType = presetEnumIds[pIdx];
    if (hasProbedPaths && !presetPaths[pIdx].empty()) {
        outOverridePath = presetPaths[pIdx];
    }
    else {
        const std::string code = GetFighterCodeById(cfg.fighterId);
        if (!code.empty()) {
            static const char* kFallbackSuf[kMaxPresets] = { "1p", "2p", "1p_v1", "1p_v2" };
            outOverridePath = "/Game/Character/Item/Customize_Set/" + code + "/CS_" + code + "_" + kFallbackSuf[pIdx] + ".CS_" + code + "_" + kFallbackSuf[pIdx];
        }
    }
    outShouldOverride = true;
}

static void RefreshSceneActorCaches() {
    if (!g_gobjects) return;
    const int32_t total = g_gobjects->Num();

    const bool needMainCam = !g_mainCineCamActor.IsAliveFast();
    const bool needSkyLight = !g_skyLightActor.IsAliveFast();
    const bool needSmoke = !g_smokeActorsScanned || (!g_smokeActors.empty() && !g_smokeActors[0].actor.IsAliveFast());
    const bool needSoloBp = !g_soloCharBpActor.IsAliveFast();
    const bool needSoloLoad = !g_soloCharLoadActor.IsAliveFast();
    const bool needSeqCtrl = !g_seqControlActor.IsAliveFast();
    const bool needSeqSel = !g_seqSelectActor.IsAliveFast();
    const bool needCamCtrl = !g_camControlActor.IsAliveFast();
    const bool needCharSw = !g_charSwitchActor.IsAliveFast();

    if (needSkyLight || needSmoke || needSoloBp ||
        needSoloLoad || needSeqCtrl || needSeqSel || needCamCtrl || needCharSw) {
        if (needSmoke) {
            g_smokeActors.clear();
            g_smokeActorsScanned = true;
        }
        for (int32_t i = 0; i < total; ++i) {
            SDK::UObject* obj = g_gobjects->GetByIndex(i);
            if (!IsLikelyValidUObjectPtr(obj) || !IsLikelyValidUObjectPtr(obj->Class)) continue;
            if ((static_cast<uint32_t>(obj->Flags) & kDestroyedObjFlags) != 0) continue;
            if (obj->IsDefaultObject()) continue;

            if (needSkyLight && !g_skyLightActor.IsAliveFast() && g_clsSkyLight && IsObjectA(obj, g_clsSkyLight)) {
                auto* sky = static_cast<SDK::ASkyLight*>(obj);
                g_skyLightActor.Set(sky);
                if (IsLiveObject(sky->LightComponent)) {
                    g_vanillaSkyLightIntensity = sky->LightComponent->Intensity;
                    g_hasSkyLightBaseline = true;
                    DebugLog("[SCENE] Cached SkyLight=%p (%s) vanillaIntensity=%.2f",
                        sky, GetObjNameSafe(sky).c_str(), g_vanillaSkyLightIntensity);
                }
            }
            else if (needSmoke &&
                ((g_clsPolarisNiagara && IsObjectA(obj, g_clsPolarisNiagara) && obj != g_clsPolarisNiagara) ||
                    ObjNameEquals(obj->Class, "BP_NiagaraWrapper_C"))) {
                auto* smoke = static_cast<SDK::AActor*>(obj);
                CapturedSmokeActor cs{};
                cs.actor.Set(smoke);
                cs.baseLoc = CallGetActorLocation(smoke);
                cs.hasBase = true;
                g_smokeActors.push_back(cs);
                DebugLog("[SCENE] Cached Smoke/Niagara actor[%zu]=%p (%s / %s) vanillaLoc=(%.1f, %.1f, %.1f)",
                    g_smokeActors.size() - 1, smoke, GetObjNameSafe(smoke).c_str(),
                    GetObjNameSafe(smoke->Class).c_str(), cs.baseLoc.X, cs.baseLoc.Y, cs.baseLoc.Z);
            }
            else if (needSoloLoad && !g_soloCharLoadActor.IsAliveFast() && g_clsSoloCharLoad && IsObjectA(obj, g_clsSoloCharLoad)) {
                g_soloCharLoadActor.Set(obj);
                DebugLog("[SCENE] Cached SoloCharLoadActor=%p (%s)", obj, GetObjNameSafe(obj).c_str());
            }
            else if (needSoloBp && !g_soloCharBpActor.IsAliveFast() && ObjNameEquals(obj->Class, "BP_PolarisSoloCharacter_C")) {
                g_soloCharBpActor.Set(obj);
                DebugLog("[SCENE] Cached BP_PolarisSoloCharacter_C=%p (%s)", obj, GetObjNameSafe(obj).c_str());
            }
            else if (needCharSw && !g_charSwitchActor.IsAliveFast() && ObjNameEquals(obj->Class, "BP_CharacterSwitch_C")) {
                g_charSwitchActor.Set(obj);
                DebugLog("[SCENE] Cached BP_CharacterSwitch_C=%p (%s)", obj, GetObjNameSafe(obj).c_str());
            }
            else if (needSeqCtrl && !g_seqControlActor.IsAliveFast() && ObjNameEquals(obj->Class, "BP_SequenceControl_C")) {
                g_seqControlActor.Set(obj);
                DebugLog("[SCENE] Cached BP_SequenceControl_C=%p (%s)", obj, GetObjNameSafe(obj).c_str());
            }
            else if (needSeqSel && !g_seqSelectActor.IsAliveFast() && ObjNameEquals(obj->Class, "SequenceSelect_C")) {
                g_seqSelectActor.Set(obj);
                DebugLog("[SCENE] Cached SequenceSelect_C=%p (%s)", obj, GetObjNameSafe(obj).c_str());
            }
            else if (needCamCtrl && !g_camControlActor.IsAliveFast() && ObjNameEquals(obj->Class, "BP_CameraControl_C")) {
                g_camControlActor.Set(obj);
                DebugLog("[SCENE] Cached BP_CameraControl_C=%p (%s)", obj, GetObjNameSafe(obj).c_str());
            }
        }
    }

    // Resolve the actual rendered camera (CineCameraActorLast = CineCameraActor_main) directly from BP_CameraControl_C
    // (GObjects name matching on "CineCameraActor_main" collides with CineCameraActor_main_0 / CineCameraActorBase!)
    if (needMainCam || !g_mainCineCamActor.IsAliveFast()) {
        if (auto* cc = g_camControlActor.Resolve()) {
            SDK::AActor* camLast = nullptr;
            SDK::AActor* camBase = nullptr;
            SDK::AActor* camTarget = nullptr;
            ReadProp<SDK::AActor*>(cc, "CineCameraActorLast", camLast);
            ReadProp<SDK::AActor*>(cc, "CineCameraActorBase", camBase);
            ReadProp<SDK::AActor*>(cc, "Camera_CurrentTarget", camTarget);
            if (IsLiveObject(camLast)) {
                g_mainCineCamActor.Set(camLast);
                SDK::FVector locL = CallGetActorLocation(camLast);
                SDK::FVector locB = IsLiveObject(camBase) ? CallGetActorLocation(camBase) : SDK::FVector{};
                DebugLog("[SCENE] Cached CineCameraActorLast=%p (loc=%.1f,%.1f,%.1f) | Base=%p (loc=%.1f,%.1f,%.1f) | Target=%p",
                    camLast, locL.X, locL.Y, locL.Z,
                    camBase, locB.X, locB.Y, locB.Z,
                    camTarget);
            }
        }
    }
}

static void RestoreLightingAndSceneBaselines() {
    g_sceneTransMode = SceneTransitionMode::None;
    g_sceneHoldMainMenuStartMs = 0;
    if (!g_sceneOverridesApplied) return;
    g_sceneOverridesApplied = false;

    if (auto* cam = g_mainCineCamActor.Resolve()) {
        if (g_hasLastCamWrite && g_lastCamActorPtr == cam) {
            CallSetActorLocationAndRotation(cam, g_camBaseLoc, g_camBaseRot);
        }
        if (g_hasApertureBaseline) {
            if (auto* comp = CallGetCineCameraComponent(cam)) {
                CallSetCurrentAperture(comp, g_vanillaAperture);
            }
        }
    }
    g_hasLastCamWrite = false;
    g_lastCamActorPtr = nullptr;

    if (auto* sky = g_skyLightActor.Resolve()) {
        if (g_hasSkyLightBaseline && IsLiveObject(sky->LightComponent)) {
            CallSkyLightSetIntensity(sky->LightComponent, g_vanillaSkyLightIntensity);
        }
    }
    for (auto& sm : g_smokeActors) {
        if (sm.hasBase) {
            if (auto* a = sm.actor.Resolve()) {
                CallSetActorLocation(a, sm.baseLoc);
            }
        }
    }
    for (auto& pl : g_capturedLights) {
        if (pl.hasBase) {
            if (auto* a = pl.actor.Resolve()) {
                CallSetActorLocation(a, pl.baseLoc);
            }
        }
    }
    for (auto& pp : g_capturedPPVs) {
        if (auto* ppv = pp.actor.Resolve()) {
            ppv->Settings.bOverride_AutoExposureBias = pp.baseOverride ? 1 : 0;
            ppv->Settings.AutoExposureBias = pp.baseBias;
        }
    }
    g_capturedLights.clear();
    g_capturedLightsSeqNo = -999;
    g_capturedPPVs.clear();
    g_capturedPPVsSeqNo = -999;

    DebugLog("[SCENE] Restored vanilla camera/lighting/smoke/PPV baselines.");
}

static void CaptureActiveLightsAndPPVsForSeq(int seqNo) {
    if (!g_gobjects) return;

    auto* ss = g_seqSelectActor.Resolve();

    if (g_capturedLightsSeqNo != seqNo) {
        // Restore previous lights only when switching away from an active captured seq (never after an external Apply/ReplaceLight invalidation!)
        if (g_capturedLightsSeqNo >= 0) {
            for (auto& pl : g_capturedLights) {
                if (pl.hasBase) {
                    if (auto* a = pl.actor.Resolve()) CallSetActorLocation(a, pl.baseLoc);
                }
            }
        }
        g_capturedLights.clear();
        g_capturedLightsSeqNo = seqNo;

        auto appendLightArray = [&](const char* propName) -> bool {
            if (!ss) return false;
            RawTArray arr{};
            if (!ReadProp<RawTArray>(ss, propName, arr)) return false;
            if (!arr.Data || arr.Num <= 0 || arr.Num > 256) return false;
            if (!IsReadableMemory(arr.Data, static_cast<size_t>(arr.Num) * sizeof(void*))) return false;
            auto** elems = reinterpret_cast<SDK::AActor**>(arr.Data);
            for (int32_t i = 0; i < arr.Num; ++i) {
                SDK::AActor* a = elems[i];
                if (!IsLiveObject(a)) continue;
                CapturedPointLight c{};
                c.actor.Set(a);
                c.baseLoc = CallGetActorLocation(a);
                c.hasBase = true;
                g_capturedLights.push_back(c);
                DebugLog("[LIGHT] Captured (%s[%d]) %s=%p baseLoc=(%.1f, %.1f, %.1f)",
                    propName, i, GetObjNameSafe(a).c_str(), a, c.baseLoc.X, c.baseLoc.Y, c.baseLoc.Z);
            }
            return !g_capturedLights.empty();
            };

        // SequenceSelect_C holds the active point lights in PointLIght_ON (note Namco's capital 'I')
        if (!appendLightArray("PointLIght_ON")) {
            appendLightArray("PointLIght_All");
        }
    }

    if (g_capturedPPVsSeqNo != seqNo) {
        if (g_capturedPPVsSeqNo >= 0) {
            for (auto& pp : g_capturedPPVs) {
                if (auto* ppv = pp.actor.Resolve()) {
                    ppv->Settings.bOverride_AutoExposureBias = pp.baseOverride ? 1 : 0;
                    ppv->Settings.AutoExposureBias = pp.baseBias;
                }
            }
        }
        g_capturedPPVs.clear();
        g_capturedPPVsSeqNo = seqNo;

        bool capturedFromSeqSelect = false;
        if (ss) {
            RawTArray arr{};
            if (ReadProp<RawTArray>(ss, "PostProcessVolume_ON", arr) &&
                arr.Data && arr.Num > 0 && arr.Num <= 64 &&
                IsReadableMemory(arr.Data, static_cast<size_t>(arr.Num) * sizeof(void*))) {
                auto** elems = reinterpret_cast<SDK::APostProcessVolume**>(arr.Data);
                for (int32_t i = 0; i < arr.Num; ++i) {
                    SDK::APostProcessVolume* ppv = elems[i];
                    if (!IsLiveObject(ppv)) continue;
                    // Skip fade-to-black curtains (baseBias <= -9.0)
                    if (ppv->Settings.bOverride_AutoExposureBias && ppv->Settings.AutoExposureBias <= -9.0f) continue;
                    CapturedPPV c{};
                    c.actor.Set(ppv);
                    c.baseBias = ppv->Settings.AutoExposureBias;
                    c.baseOverride = ppv->Settings.bOverride_AutoExposureBias != 0;
                    g_capturedPPVs.push_back(c);
                    capturedFromSeqSelect = true;
                    DebugLog("[PPV] Captured (PostProcessVolume_ON[%d]) %s baseOverride=%d baseBias=%.3f",
                        i, GetObjNameSafe(ppv).c_str(), c.baseOverride ? 1 : 0, c.baseBias);
                }
            }
        }

        if (!capturedFromSeqSelect) {
            char ppPrefix[32]{};
            std::snprintf(ppPrefix, sizeof(ppPrefix), "PostProcessVolume%d", seqNo);
            const size_t ppLen = std::strlen(ppPrefix);

            const int32_t total = g_gobjects->Num();
            for (int32_t i = 0; i < total; ++i) {
                SDK::UObject* obj = g_gobjects->GetByIndex(i);
                if (!IsLikelyValidUObjectPtr(obj) || !IsLikelyValidUObjectPtr(obj->Class)) continue;
                if ((static_cast<uint32_t>(obj->Flags) & kDestroyedObjFlags) != 0) continue;
                if (obj->IsDefaultObject()) continue;
                if (g_clsPostProcessVol && IsObjectA(obj, g_clsPostProcessVol)) {
                    const bool matchSeq = g_namePool && FNameStartsWith(obj->Name, ppPrefix, ppLen);
                    const bool matchGlobal = ObjNameEquals(obj, "GlobalPostProcessVolume");
                    if (matchSeq || matchGlobal) {
                        auto* ppv = static_cast<SDK::APostProcessVolume*>(obj);
                        if (ppv->Settings.bOverride_AutoExposureBias && ppv->Settings.AutoExposureBias <= -9.0f) continue;
                        CapturedPPV c{};
                        c.actor.Set(ppv);
                        c.baseBias = ppv->Settings.AutoExposureBias;
                        c.baseOverride = ppv->Settings.bOverride_AutoExposureBias != 0;
                        g_capturedPPVs.push_back(c);
                        DebugLog("[PPV] Captured (fallback) %s baseOverride=%d baseBias=%.3f",
                            GetObjNameSafe(ppv).c_str(), c.baseOverride ? 1 : 0, c.baseBias);
                    }
                }
            }
        }
    }
}

static void ApplyLiveCameraAndLightingOverrides(int activeSeqNo) {
    const bool onTitle = g_onTitleScreen.load(std::memory_order_acquire);
    CameraLightingProfile prof{};
    int camIdx = 0;

    if (onTitle) {
        Config cfgSnap;
        {
            std::lock_guard<std::mutex> lock(g_cfgMutex);
            cfgSnap = g_cfg;
        }
        RefreshSceneActorCaches();
        camIdx = std::clamp(cfgSnap.selectedCamera, 0, kNumCameras - 1);
        const int32_t profFighterId = GetActiveProfileFighterId(cfgSnap);
        const std::string profSlotTag = GetActiveOutfitSlotTag(cfgSnap);
        const int cam00Var = (camIdx == 0) ? g_activeCam00Variant.load(std::memory_order_acquire) : 0;
        prof = GetCameraProfileCopy(cfgSnap, profFighterId, profSlotTag, camIdx, cam00Var);
    }
    else if (g_sceneTransMode != SceneTransitionMode::None) {
        if (g_sceneTransMode == SceneTransitionMode::Hold && g_inMainMenu.load(std::memory_order_acquire)) {
            const ULONGLONG now = GetTickCount64();
            if (g_sceneHoldMainMenuStartMs == 0) {
                g_sceneHoldMainMenuStartMs = now;
            }
            else if (now - g_sceneHoldMainMenuStartMs >= 4000ull) {
                BeginSceneTransitionFadeOutIfHolding(850ull, "MainMenuTimeout");
            }
        }
        float alpha = 1.0f;
        if (g_sceneTransMode == SceneTransitionMode::FadeOut) {
            const ULONGLONG now = GetTickCount64();
            const ULONGLONG elapsed = (now >= g_sceneTransStartMs) ? (now - g_sceneTransStartMs) : 0ull;
            const double u = (g_sceneTransDurationMs > 0)
                ? (std::min)(1.0, static_cast<double>(elapsed) / static_cast<double>(g_sceneTransDurationMs))
                : 1.0;
            if (u >= 1.0) {
                // Camera was already restored to pure vanilla before origPE(CameraUpdate), so leave its fresh vanilla transform untouched.
                g_hasLastCamWrite = false;
                RestoreLightingAndSceneBaselines();
                return;
            }
            const double smooth = u * u * (3.0 - 2.0 * u);
            alpha = static_cast<float>(1.0 - smooth);
        }
        prof = ScaleProfileTowardVanilla(g_sceneTransProfile, alpha);
    }
    else {
        RestoreLightingAndSceneBaselines();
        return;
    }

    g_sceneOverridesApplied = true;

    // 1. Camera Transform & Aperture on CineCameraActorLast (CineCameraActor_main)
    if (auto* cam = g_mainCineCamActor.Resolve()) {
        const SDK::FVector curLoc = CallGetActorLocation(cam);
        const SDK::FRotator curRot = CallGetActorRotation(cam);

        if (!g_loggedCamTick) {
            g_loggedCamTick = true;
            DebugLog("[CAM_TICK] First override tick on CineCameraActorLast=%p loc=(%.1f,%.1f,%.1f) rot=(P=%.1f,Y=%.1f,R=%.1f)",
                cam, curLoc.X, curLoc.Y, curLoc.Z, curRot.Pitch, curRot.Yaw, curRot.Roll);
        }

        const bool locChangedSinceWrite =
            !g_hasLastCamWrite || g_lastCamActorPtr != cam ||
            std::fabs(curLoc.X - g_lastWrittenCamLoc.X) > 0.05 ||
            std::fabs(curLoc.Y - g_lastWrittenCamLoc.Y) > 0.05 ||
            std::fabs(curLoc.Z - g_lastWrittenCamLoc.Z) > 0.05 ||
            std::fabs(curRot.Pitch - g_lastWrittenCamRot.Pitch) > 0.05 ||
            std::fabs(curRot.Yaw - g_lastWrittenCamRot.Yaw) > 0.05 ||
            std::fabs(curRot.Roll - g_lastWrittenCamRot.Roll) > 0.05;

        if (locChangedSinceWrite) {
            g_camBaseLoc = curLoc;
            g_camBaseRot = curRot;
        }

        const bool hasTransformOffset =
            std::fabs(prof.camHeight) > 0.001f ||
            std::fabs(prof.camRotation) > 0.001f ||
            std::fabs(prof.camDistance) > 0.001f ||
            std::fabs(prof.camHorizontal) > 0.001f;

        if (hasTransformOffset) {
            SDK::FVector loc = g_camBaseLoc;
            SDK::FRotator rot = g_camBaseRot;

            // Orbit around character origin (0, 0) in XY plane
            if (std::fabs(prof.camRotation) > 0.001f) {
                const double rad = static_cast<double>(prof.camRotation) * (kPi / 180.0);
                const double c = std::cos(rad);
                const double s = std::sin(rad);
                const double nx = loc.X * c - loc.Y * s;
                const double ny = loc.X * s + loc.Y * c;
                loc.X = nx;
                loc.Y = ny;
                rot.Yaw += static_cast<double>(prof.camRotation);
            }

            // Compute UE forward/right basis from Yaw/Pitch
            const double yawRad = rot.Yaw * (kPi / 180.0);
            const double pitchRad = rot.Pitch * (kPi / 180.0);
            const double cp = std::cos(pitchRad);
            const double sp = std::sin(pitchRad);
            const double cy = std::cos(yawRad);
            const double sy = std::sin(yawRad);

            const double fwdX = cp * cy;
            const double fwdY = cp * sy;
            const double fwdZ = sp;

            const double rightX = -sy;
            const double rightY = cy;

            // Positive camDistance pulls camera back (-forward), positive camHorizontal moves right, positive camHeight moves +Z
            loc.X += (-fwdX * prof.camDistance) + (rightX * prof.camHorizontal);
            loc.Y += (-fwdY * prof.camDistance) + (rightY * prof.camHorizontal);
            loc.Z += (-fwdZ * prof.camDistance) + static_cast<double>(prof.camHeight);

            CallSetActorLocationAndRotation(cam, loc, rot);
            g_lastWrittenCamLoc = loc;
            g_lastWrittenCamRot = rot;
            g_lastCamActorPtr = cam;
            g_hasLastCamWrite = true;
        }
        else if (g_hasLastCamWrite && g_lastCamActorPtr == cam) {
            CallSetActorLocationAndRotation(cam, g_camBaseLoc, g_camBaseRot);
            g_hasLastCamWrite = false;
        }

        if (auto* comp = CallGetCineCameraComponent(cam)) {
            if (!g_hasApertureBaseline) {
                float curAp = 2.8f;
                if (ReadProp<float>(comp, "CurrentAperture", curAp) && curAp > 0.5f && curAp < 64.0f) {
                    g_vanillaAperture = curAp;
                }
                g_hasApertureBaseline = true;
            }
            if (prof.aperture > 0.05f) {
                CallSetCurrentAperture(comp, std::clamp(prof.aperture, 1.2f, 22.0f));
            }
            else if (g_hasApertureBaseline) {
                CallSetCurrentAperture(comp, g_vanillaAperture);
            }
        }
    }

    // 2. Point Lights & PostProcessVolume Brightness for active camera sequence
    // Only recapture active lights/PPVs while on the Title Screen; during Title -> Main Menu transition,
    // keep easing only the already-captured Title Screen actors so Main Menu lighting is never altered.
    if (onTitle) {
        const int effSeq = (activeSeqNo >= 0 && activeSeqNo < kNumCameras) ? activeSeqNo : camIdx;
        CaptureActiveLightsAndPPVsForSeq(effSeq);
    }

    for (auto& pl : g_capturedLights) {
        if (!pl.hasBase) continue;
        auto* a = pl.actor.Resolve();
        if (!a) continue;

        SDK::FVector loc = pl.baseLoc;
        // Scale radial distance in XY from origin (0,0)
        const double r = std::hypot(loc.X, loc.Y);
        if (r > 1.0 && std::fabs(prof.lightDistance) > 0.001f) {
            const double newR = (std::max)(10.0, r + static_cast<double>(prof.lightDistance));
            const double scale = newR / r;
            loc.X *= scale;
            loc.Y *= scale;
        }
        // Orbit around character origin in XY
        if (std::fabs(prof.lightRotation) > 0.001f) {
            const double rad = static_cast<double>(prof.lightRotation) * (kPi / 180.0);
            const double c = std::cos(rad);
            const double s = std::sin(rad);
            const double nx = loc.X * c - loc.Y * s;
            const double ny = loc.X * s + loc.Y * c;
            loc.X = nx;
            loc.Y = ny;
        }
        loc.Z += static_cast<double>(prof.lightHeight);
        CallSetActorLocation(a, loc);
    }

    for (auto& pp : g_capturedPPVs) {
        if (auto* ppv = pp.actor.Resolve()) {
            if (std::fabs(prof.sceneBrightness) > 0.001f) {
                ppv->Settings.bOverride_AutoExposureBias = 1;
                ppv->Settings.AutoExposureBias = pp.baseBias + prof.sceneBrightness;
            }
            else {
                ppv->Settings.bOverride_AutoExposureBias = pp.baseOverride ? 1 : 0;
                ppv->Settings.AutoExposureBias = pp.baseBias;
            }
        }
    }

    // 3. SkyLight Intensity (30.0 = Vanilla)
    if (auto* sky = g_skyLightActor.Resolve()) {
        if (IsLiveObject(sky->LightComponent)) {
            if (std::fabs(prof.skyLightIntensity - 30.0f) > 0.05f) {
                CallSkyLightSetIntensity(sky->LightComponent, prof.skyLightIntensity);
            }
            else if (g_hasSkyLightBaseline) {
                CallSkyLightSetIntensity(sky->LightComponent, g_vanillaSkyLightIntensity);
            }
        }
    }

    // 4. Background Smoke Offset (PolarisNiagaraActor_1 + BP_NiagaraWrapper_C)
    for (auto& sm : g_smokeActors) {
        if (!sm.hasBase) continue;
        if (auto* smoke = sm.actor.Resolve()) {
            SDK::FVector sloc = sm.baseLoc;
            sloc.Z += static_cast<double>(prof.smokeOffset);
            CallSetActorLocation(smoke, sloc);
        }
    }
}

static bool ApplyMenuDataAssetForFighter(int32_t fighterId, SDK::UObject** outPoseAnim = nullptr) {
    if (outPoseAnim) *outPoseAnim = nullptr;
    const std::string code = GetFighterCodeById(fighterId);
    if (code.empty()) {
        DebugLog("[ASSET] No codename found for FighterId=%d", fighterId);
        return false;
    }

    const std::wstring codeW = Utf8ToWide(code);
    const std::wstring daPath = L"/Game/Stage/UI_Stage/MainMenu/character/" + codeW + L"/DA_MainMenu_" + codeW + L".DA_MainMenu_" + codeW;
    SDK::UObject* da = LoadAssetByPath(daPath);
    DebugLog("[ASSET] LoadAsset(%s) -> %p", WideToUtf8(daPath).c_str(), da);
    if (!da) return false;

    if (auto* cs = g_charSwitchActor.Resolve()) {
        WriteProp<SDK::UObject*>(cs, "MenuDataSet", da);
        WriteProp<SDK::UObject*>(cs, "MenuPrimaryDataSet", da);
    }

    if (auto* ss = g_seqSelectActor.Resolve()) {
        if (fighterId != g_activeSubLevelFighterId) {
            if (g_onTitleScreen.load(std::memory_order_acquire)) {
                // SwitchSubLevel() only spawns Sequencer_First (menu_demo_<code>_00_fadeIn) when SequenceNo/UseSequenceNo == 0.
                // If we were on Cam 01..06, resetting to 0 before SwitchSubLevel() ensures 00_fadeIn is always spawned so
                // Cam 00 never falls back to raw 00_title (zoomed-in + overblown intro flash light).
                WriteProp<int32_t>(ss, "UseSequenceNo", 0);
                if (auto* sc = g_seqControlActor.Resolve()) {
                    WriteProp<int32_t>(sc, "SequenceNo", 0);
                    WriteProp<bool>(sc, "bFromTitleSequence", true);
                }
            }
            if (SDK::UFunction* fnSetDA = FindFunctionOnStruct(ss->Class, "SetMenuDataAttase")) {
                struct { SDK::UObject* MenuDataSet; } p{ da };
                InvokeRawPE(ss, fnSetDA, &p);
                DebugLog("[ASSET] Called SequenceSelect::SetMenuDataAttase(%p)", da);
            }
            if (SDK::UFunction* fnSwitchSub = FindFunctionOnStruct(ss->Class, "SwitchSubLevel")) {
                InvokeRawPE(ss, fnSwitchSub, nullptr);
                DebugLog("[ASSET] Called SequenceSelect::SwitchSubLevel() (fighter %d -> %d)", g_activeSubLevelFighterId, fighterId);
            }
            g_activeSubLevelFighterId = fighterId;
        }
        else {
            DebugLog("[ASSET] Sublevel already active for fighter=%d -> skipped redundant SwitchSubLevel()", fighterId);
        }
    }

    if (outPoseAnim) {
        SDK::UObject* anim = nullptr;
        // 1. Best source: read PoseAnimSequence directly from DA_MainMenu_<code> (handles every fighter/DLC naming convention!)
        const int32_t poseOff = FindPropertyOffset(da->Class, "PoseAnimSequence");
        if (poseOff >= 0) {
            const uint8_t* ptr = reinterpret_cast<const uint8_t*>(da) + poseOff;
            if (IsReadableMemory(ptr, sizeof(SDK::TSoftObjectPtr<SDK::UObject>))) {
                SDK::TSoftObjectPtr<SDK::UObject> softPose{};
                std::memcpy(&softPose, ptr, sizeof(softPose));
                anim = LoadSoftObjectPtrBlocking(softPose);
                DebugLog("[ASSET] PoseAnim from DA.PoseAnimSequence(%s) -> %p", code.c_str(), anim);
            }
        }
        // 2. Fallbacks if soft ref didn't resolve
        if (!anim) {
            const std::wstring animPath = L"/Game/Stage/UI_Stage/MainMenu/character/" + codeW + L"/" + codeW + L"_mainmenu01." + codeW + L"_mainmenu01";
            anim = LoadAssetByPath(animPath);
        }
        if (!anim) {
            const std::wstring altPath = L"/Game/Stage/UI_Stage/MainMenu/character/" + codeW + L"/" + codeW + L"_mainmenu_select01." + codeW + L"_mainmenu_select01";
            anim = LoadAssetByPath(altPath);
        }
        *outPoseAnim = anim;
        DebugLog("[ASSET] Final PoseAnim(%s) -> %p", code.c_str(), anim);
    }
    return true;
}

static std::string ReadFStringPropSafe(SDK::UObject* obj, const char* propName) {
    RawTArray raw{};
    if (!ReadProp<RawTArray>(obj, propName, raw)) return {};
    if (!raw.Data || raw.Num <= 1 || raw.Num > 2048) return {};
    if (!IsReadableMemory(raw.Data, static_cast<size_t>(raw.Num) * sizeof(wchar_t))) return {};
    const wchar_t* ws = reinterpret_cast<const wchar_t*>(raw.Data);
    size_t len = static_cast<size_t>(raw.Num);
    while (len > 0 && ws[len - 1] == L'\0') --len;
    if (len == 0) return {};
    return WideToUtf8(std::wstring(ws, len));
}

static void SnapshotBootVanillaCharacterIfNeeded() {
    if (g_bootVanillaCaptured) return;
    RefreshSceneActorCaches();

    SDK::UObject* solo = g_soloCharBpActor.Resolve();
    if (!solo) solo = g_soloCharLoadActor.Resolve();
    const bool soloLoaded = solo ? CallSoloIsLoaded(solo) : false;

    int32_t fId = -1, defId = -1, slot = -1, cType = 55, soloFid = -1;
    std::string ovPath;
    if (auto* cs = g_charSwitchActor.Resolve()) {
        ReadProp<int32_t>(cs, "Fighter ID", fId);
        ReadProp<int32_t>(cs, "DefaultFighterId", defId);
        ReadProp<int32_t>(cs, "Customize Slot", slot);
        ReadProp<int32_t>(cs, "Costume Type", cType);
        ovPath = ReadFStringPropSafe(cs, "Override Path");
    }
    if (auto* soloBp = g_soloCharBpActor.Resolve()) {
        ReadProp<int32_t>(soloBp, "FighterID", soloFid);
    }

    // Do NOT snapshot before BP_CharacterSwitch finishes SetupData() — before load completes,
    // FighterID and SoloBP default to 0 (Paul Phoenix), which would flash Paul on Press Start!
    if (!soloLoaded && !g_onTitleScreen.load(std::memory_order_acquire)) {
        return;
    }
    if (!soloLoaded && fId == 0 && soloFid == 0 && defId > 0) {
        return;
    }

    int32_t effectiveBootFid = (fId > 0) ? fId : ((soloFid > 0) ? soloFid : ((defId >= 0) ? defId : fId));
    if (effectiveBootFid >= 0) {
        g_bootVanillaCaptured = true;
        g_bootVanillaFighterId.store(effectiveBootFid, std::memory_order_release);
        g_bootVanillaSlot = slot;
        g_bootVanillaCostumeType = cType;
        g_bootVanillaOverridePath = ovPath;
        DebugLog("[VANILLA_BOOT] Snapshotted vanilla boot character: fighter=%d (FighterID=%d, DefaultFighterId=%d, SoloBP=%d, loaded=%d) slot=%d type=%d ov='%s'",
            effectiveBootFid, fId, defId, soloFid, soloLoaded ? 1 : 0, slot, cType, ovPath.c_str());
    }
}

static void PollMainMenuCharacterSwitch() {
    const bool onTitle = g_onTitleScreen.load(std::memory_order_acquire);
    const bool inMain = !onTitle && g_inMainMenu.load(std::memory_order_acquire);
    if (!inMain || g_syntheticReloadInProgress) return;

    // 1. Primary source: Tekken 8's live Options > Screen Settings > Main Menu Character Display Settings
    static int32_t s_lastOptFid = -999, s_lastOptSlot = -999, s_lastOptType = -999, s_lastOptFlags = -999;
    bool handledByOptionsMem = false;
    {
        int32_t optFid = -1, optType = -1, optSlot = -1;
        uint8_t flags = 0;
        if (ReadLiveMainMenuOptions(optFid, optType, optSlot, flags)) {
            handledByOptionsMem = true;
            if ((flags & 0x01) != 0) {
                if (optFid != s_lastOptFid || optSlot != s_lastOptSlot || optType != s_lastOptType || flags != s_lastOptFlags) {
                    s_lastOptFid = optFid;
                    s_lastOptSlot = optSlot;
                    s_lastOptType = optType;
                    s_lastOptFlags = flags;
                    DebugLog("[OPT_SYNC] Captured MainMenu Display Options: fighter=%d type=%d slot=%d (flags=0x%02X)",
                        optFid, optType, optSlot, flags);
                    ApplyMainMenuDisplayInfo(true, optFid, optSlot, optType, "OptionsDisplayMem", g_bootVanillaFighterId.load(std::memory_order_acquire));
                }
            }
            else if (s_lastOptFlags != static_cast<int32_t>(flags)) {
                s_lastOptFlags = static_cast<int32_t>(flags);
                s_lastOptFid = s_lastOptSlot = s_lastOptType = -999;
                DebugLog("[OPT_SYNC] MainMenu Display Options set to Default (flags=0x%02X)", flags);
                ApplyMainMenuDisplayInfo(false, -1, -1, 0, "OptionsDisplayDefault", g_bootVanillaFighterId.load(std::memory_order_acquire));
            }
        }
    }

    int32_t fId = -1, defId = -1, slot = -1, cType = 0, soloFid = -1;
    std::string ovPath;
    bool gotCharSwitch = false;
    if (auto* cs = g_charSwitchActor.Resolve()) {
        gotCharSwitch = ReadProp<int32_t>(cs, "Fighter ID", fId);
        ReadProp<int32_t>(cs, "DefaultFighterId", defId);
        ReadProp<int32_t>(cs, "Customize Slot", slot);
        ReadProp<int32_t>(cs, "Costume Type", cType);
        ovPath = ReadFStringPropSafe(cs, "Override Path");
    }
    if (auto* solo = g_soloCharBpActor.Resolve()) {
        ReadProp<int32_t>(solo, "FighterID", soloFid);
    }

    static int32_t s_lastPollFid = -999;
    static int32_t s_lastPollSlot = -999;
    static int32_t s_lastPollType = -999;
    static std::string s_lastPollOv;

    const int32_t effFid = (gotCharSwitch && fId >= 0) ? fId : soloFid;
    if (!handledByOptionsMem && effFid >= 0 && (effFid != s_lastPollFid || slot != s_lastPollSlot || cType != s_lastPollType || ovPath != s_lastPollOv)) {
        s_lastPollFid = effFid;
        s_lastPollSlot = slot;
        s_lastPollType = cType;
        s_lastPollOv = ovPath;
        DebugLog("[MAINMENU_POLL] Live MainMenu actor state: FighterID=%d DefaultFighterId=%d SoloBP=%d Slot=%d Type=%d ov='%s'",
            fId, defId, soloFid, slot, cType, ovPath.c_str());
        ApplyMainMenuDisplayInfo(true, effFid, slot, cType, "MainMenuPoll", g_bootVanillaFighterId.load(std::memory_order_acquire));
    }
}

// 2-stage Camera 00 lighting refresh:
// Stage 1 (WaitCharLoaded): wait until SoloCharacter::IsLoaded() == true (so character/DA streaming finishes!)
// Stage 2 (WaitSettle): brief 250 ms settle, then switch SetSequenceNo(1, true)
// Stage 3 (WaitTimeline): wait 450 ms, then snap SetSequenceNo(0, true) — exact match to manual 01 -> 00!
enum class Cam00FixStage { Idle, WaitCharLoaded, WaitSettle, WaitTimeline };
static Cam00FixStage g_cam00FixStage = Cam00FixStage::Idle;
static ULONGLONG     g_cam00FixTargetMs = 0;
static int           g_camFixTargetSeqNo = 0;

static void DumpTitleLightingState(const char* tag) {
    if constexpr (!kIsTestBuild) return;
    if (!g_gobjects) return;
    std::string sublevels;
    std::string ppvs;
    std::string darkPpvs;
    std::string lights;
    std::string pointLights;
    std::string activeSeqs;
    const int32_t total = g_gobjects->Num();
    for (int32_t i = 0; i < total; ++i) {
        SDK::UObject* obj = g_gobjects->GetByIndex(i);
        if (!IsLiveObject(obj) || obj->IsDefaultObject()) continue;
        const std::string clsName = GetObjNameSafe(obj->Class);
        if (clsName.find("LevelStreaming") != std::string::npos) {
            bool vis = false;
            if (SDK::UFunction* fnVis = FindFunctionOnStruct(obj->Class, "IsLevelVisible")) {
                struct { bool Ret; } p{};
                InvokeRawPE(obj, fnVis, &p);
                vis = p.Ret;
            }
            if (vis) {
                SDK::UObject* lvl = nullptr;
                if (SDK::UFunction* fnLvl = FindFunctionOnStruct(obj->Class, "GetLoadedLevel")) {
                    struct { SDK::UObject* Ret; } p{};
                    InvokeRawPE(obj, fnLvl, &p);
                    lvl = p.Ret;
                }
                std::string pkg = (lvl && IsLiveObject(lvl->Outer)) ? GetObjNameSafe(lvl->Outer) : GetObjNameSafe(obj);
                if (!sublevels.empty()) sublevels += ", ";
                sublevels += pkg;
            }
        }
        else if (g_clsPostProcessVol && IsObjectA(obj, g_clsPostProcessVol)) {
            auto* ppv = static_cast<SDK::APostProcessVolume*>(obj);
            if (ppv->bEnabled && ppv->BlendWeight > 0.001f) {
                char b[160]{};
                std::snprintf(b, sizeof(b), "%s(w=%.2f,ov=%d,bias=%.2f)",
                    GetObjNameSafe(obj).c_str(), ppv->BlendWeight,
                    ppv->Settings.bOverride_AutoExposureBias ? 1 : 0,
                    ppv->Settings.AutoExposureBias);
                if (!ppvs.empty()) ppvs += " | ";
                ppvs += b;
            }
            if (ppv->Settings.bOverride_AutoExposureBias && ppv->Settings.AutoExposureBias <= -9.0f) {
                std::string pkg = (IsLiveObject(obj->Outer) && IsLiveObject(obj->Outer->Outer))
                    ? GetObjNameSafe(obj->Outer->Outer)
                    : (IsLiveObject(obj->Outer) ? GetObjNameSafe(obj->Outer) : "?");
                char b[200]{};
                std::snprintf(b, sizeof(b), "%s:%s(en=%d,w=%.2f,p=%.1f,bias=%.2f)",
                    pkg.c_str(), GetObjNameSafe(obj).c_str(),
                    ppv->bEnabled ? 1 : 0, ppv->BlendWeight, ppv->Priority, ppv->Settings.AutoExposureBias);
                if (!darkPpvs.empty()) darkPpvs += " | ";
                darkPpvs += b;
            }
        }
        else if (clsName == "SkyLightComponent" || clsName == "DirectionalLightComponent") {
            float intensity = 0.0f;
            ReadProp<float>(obj, "Intensity", intensity);
            bool visible = true;
            if (SDK::UFunction* fnVis = FindFunctionOnStruct(obj->Class, "IsVisible")) {
                struct { bool Ret; } p{};
                InvokeRawPE(obj, fnVis, &p);
                visible = p.Ret;
            }
            if (visible && intensity > 0.001f) {
                char b[160]{};
                std::string owner = IsLiveObject(obj->Outer) ? GetObjNameSafe(obj->Outer) : GetObjNameSafe(obj);
                std::snprintf(b, sizeof(b), "%s.%s(I=%.2f)", owner.c_str(), clsName == "SkyLightComponent" ? "Sky" : "Dir", intensity);
                if (!lights.empty()) lights += " | ";
                lights += b;
            }
        }
        else if (clsName.find("PointLightComponent") != std::string::npos) {
            float intensity = 0.0f;
            ReadProp<float>(obj, "Intensity", intensity);
            bool visible = false;
            if (SDK::UFunction* fnVis = FindFunctionOnStruct(obj->Class, "IsVisible")) {
                struct { bool Ret; } p{};
                InvokeRawPE(obj, fnVis, &p);
                visible = p.Ret;
            }
            if (visible && intensity > 0.001f) {
                float pScale = -1.0f;
                ReadProp<float>(obj, "PolarisIntensityScale", pScale);
                std::string owner = IsLiveObject(obj->Outer) ? GetObjNameSafe(obj->Outer) : GetObjNameSafe(obj);
                char b[160]{};
                std::snprintf(b, sizeof(b), "%s(I=%.2f,s=%.2f)", owner.c_str(), intensity, pScale);
                if (!pointLights.empty()) pointLights += " | ";
                pointLights += b;
            }
        }
        else if (clsName.find("LevelSequenceActor") != std::string::npos) {
            SDK::UObject* player = nullptr;
            if (SDK::UFunction* fnGetPlayer = FindFunctionOnStruct(obj->Class, "GetSequencePlayer")) {
                struct { SDK::UObject* Ret; } p{};
                InvokeRawPE(obj, fnGetPlayer, &p);
                player = p.Ret;
            }
            if (IsLiveObject(player)) {
                bool playing = false, paused = false;
                if (SDK::UFunction* fnPlay = FindFunctionOnStruct(player->Class, "IsPlaying")) {
                    struct { bool Ret; } p{}; InvokeRawPE(player, fnPlay, &p); playing = p.Ret;
                }
                if (!playing) {
                    if (SDK::UFunction* fnPause = FindFunctionOnStruct(player->Class, "IsPaused")) {
                        struct { bool Ret; } p{}; InvokeRawPE(player, fnPause, &p); paused = p.Ret;
                    }
                }
                if (playing || paused) {
                    SDK::UObject* seqAsset = nullptr;
                    if (SDK::UFunction* fnGetSeq = FindFunctionOnStruct(obj->Class, "GetSequence")) {
                        struct { SDK::UObject* Ret; } p{}; InvokeRawPE(obj, fnGetSeq, &p); seqAsset = p.Ret;
                    }
                    std::string sn = IsLiveObject(seqAsset) ? GetObjNameSafe(seqAsset) : GetObjNameSafe(obj);
                    if (!activeSeqs.empty()) activeSeqs += " | ";
                    activeSeqs += sn + (playing ? "(play)" : "(pause)");
                }
            }
        }
    }
    DebugLog("[LIGHT_DUMP:%s] VisibleSublevels=[%s]", tag ? tag : "?", sublevels.c_str());
    DebugLog("[LIGHT_DUMP:%s] EnabledPPVs=[%s]", tag ? tag : "?", ppvs.c_str());
    DebugLog("[LIGHT_DUMP:%s] DarkPPVs=[%s]", tag ? tag : "?", darkPpvs.c_str());
    DebugLog("[LIGHT_DUMP:%s] VisibleSkyDir=[%s]", tag ? tag : "?", lights.c_str());
    DebugLog("[LIGHT_DUMP:%s] ActivePointLights=[%s]", tag ? tag : "?", pointLights.c_str());
    DebugLog("[LIGHT_DUMP:%s] ActiveSeqs=[%s]", tag ? tag : "?", activeSeqs.c_str());
}

static uint64_t g_dualTitleFixUntilMs = 0;

// Fixes a Tekken 8 bug on characters with 50/50 random Title Screen sequences (e.g. Roger Jr.'s
// menu_demo_inu_00_title + menu_demo_inu_00_title_01, and any future DLC with the same setup):
// switching back to Cam 00 via SetSequenceNo(0, true) erroneously starts *_00_title_01 (15s) on
// top of an already-playing *_00_title, dragging the camera to the chest until *_00_title_01 ends.
static bool FixDualCam00TitleConflict() {
    if (!g_gobjects) return false;
    std::string code = GetFighterCodeById(g_activeTitleFighterIdFast.load(std::memory_order_relaxed));
    if (code.empty()) return false;
    for (char& ch : code) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));

    const std::string primaryName = "menu_demo_" + code + "_00_title";
    const std::string secondaryName = primaryName + "_01";

    bool primaryPlaying = false;
    std::vector<SDK::UObject*> playingSecondaryPlayers;

    const int32_t total = g_gobjects->Num();
    for (int32_t i = 0; i < total; ++i) {
        SDK::UObject* obj = g_gobjects->GetByIndex(i);
        if (!IsLiveObject(obj) || obj->IsDefaultObject()) continue;
        const std::string clsName = GetObjNameSafe(obj->Class);
        if (clsName.find("LevelSequenceActor") == std::string::npos) continue;

        SDK::UObject* seqAsset = nullptr;
        if (SDK::UFunction* fnGetSeq = FindFunctionOnStruct(obj->Class, "GetSequence")) {
            struct { SDK::UObject* Ret; } p{};
            InvokeRawPE(obj, fnGetSeq, &p);
            seqAsset = p.Ret;
        }
        if (!IsLiveObject(seqAsset)) continue;
        std::string seqName = GetObjNameSafe(seqAsset);
        for (char& ch : seqName) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if (seqName != primaryName && seqName != secondaryName) continue;

        SDK::UObject* player = nullptr;
        if (SDK::UFunction* fnGetPlayer = FindFunctionOnStruct(obj->Class, "GetSequencePlayer")) {
            struct { SDK::UObject* Ret; } p{};
            InvokeRawPE(obj, fnGetPlayer, &p);
            player = p.Ret;
        }
        if (!IsLiveObject(player)) continue;

        bool isPlaying = false;
        if (SDK::UFunction* fnPlay = FindFunctionOnStruct(player->Class, "IsPlaying")) {
            struct { bool Ret; } p{};
            InvokeRawPE(player, fnPlay, &p);
            isPlaying = p.Ret;
        }
        if (!isPlaying) continue;

        if (seqName == primaryName) {
            primaryPlaying = true;
        }
        else if (seqName == secondaryName) {
            playingSecondaryPlayers.push_back(player);
        }
    }

    if (!primaryPlaying || playingSecondaryPlayers.empty()) return false;

    bool stoppedAny = false;
    for (SDK::UObject* secPlayer : playingSecondaryPlayers) {
        if (SDK::UFunction* fnStop = FindFunctionOnStruct(secPlayer->Class, "Stop")) {
            g_syntheticReloadInProgress = true;
            InvokeRawPE(secPlayer, fnStop, nullptr);
            g_syntheticReloadInProgress = false;
            stoppedAny = true;
        }
    }
    if (stoppedAny) {
        DebugLog("[CAM] Fixed dual Cam 00 title conflict (%s): stopped overlapping %s while %s is active",
            code.c_str(), secondaryName.c_str(), primaryName.c_str());
    }
    return stoppedAny;
}

static void ArmDualCam00TitleFix() {
    FixDualCam00TitleConflict();
    // Also check briefly over the next 250 ms in case the conflicting *_00_title_01 starts on a subsequent tick
    g_dualTitleFixUntilMs = GetTickCount64() + 250ull;
}

// Universally detects the active Cam 00 variant index (0, 1, 2, ...) for any fighter with
// multiple Title Screen camera sequences (e.g. Roger Jr.'s 50/50 menu_demo_inu_00_fadeIn vs
// menu_demo_inu_00_fadeIn_01, or any future DLC with 2, 3, or N Cam 00 angles).
static void RefreshActiveCam00Variant() {
    auto* ss = g_seqSelectActor.Resolve();
    if (!ss) return;

    const int32_t fid = g_activeTitleFighterIdFast.load(std::memory_order_relaxed);
    std::string code = GetFighterCodeById(fid);
    if (code.empty()) return;
    for (char& ch : code) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));

    const std::string fadeBase = "menu_demo_" + code + "_00_fadein";
    const std::string titleBase = "menu_demo_" + code + "_00_title";

    auto parseSuffix = [](const std::string& lowerName, const std::string& base) -> int {
        if (lowerName == base) return 0;
        if (lowerName.size() > base.size() + 1 &&
            lowerName.compare(0, base.size(), base) == 0 &&
            lowerName[base.size()] == '_')
        {
            const char* numStr = lowerName.c_str() + base.size() + 1;
            char* endPtr = nullptr;
            const long v = std::strtol(numStr, &endPtr, 10);
            if (endPtr && *endPtr == '\0' && v > 0 && v < 100) {
                return static_cast<int>(v);
            }
        }
        return -1;
        };

    auto inspectSeqActor = [&](SDK::UObject* actor, int& outVar, bool& outPlaying) {
        outVar = -1;
        outPlaying = false;
        if (!IsLiveObject(actor)) return;
        SDK::UObject* seqAsset = nullptr;
        if (SDK::UFunction* fnGetSeq = FindFunctionOnStruct(actor->Class, "GetSequence")) {
            struct { SDK::UObject* Ret; } sp{};
            InvokeRawPE(actor, fnGetSeq, &sp);
            seqAsset = sp.Ret;
        }
        if (!IsLiveObject(seqAsset)) return;
        std::string nm = GetObjNameSafe(seqAsset);
        for (char& ch : nm) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        int v = parseSuffix(nm, fadeBase);
        if (v < 0) v = parseSuffix(nm, titleBase);
        if (v < 0) return;
        outVar = v;
        if (SDK::UFunction* fnGetPl = FindFunctionOnStruct(actor->Class, "GetSequencePlayer")) {
            struct { SDK::UObject* Ret; } pp{};
            InvokeRawPE(actor, fnGetPl, &pp);
            if (IsLiveObject(pp.Ret)) {
                if (SDK::UFunction* fnPlay = FindFunctionOnStruct(pp.Ret->Class, "IsPlaying")) {
                    struct { bool Ret; } r{};
                    InvokeRawPE(pp.Ret, fnPlay, &r);
                    outPlaying = r.Ret;
                }
            }
        }
        };

    int  firstVar = -1;
    bool firstPlaying = false;
    int  seq0Var = -1;
    bool seq0Playing = false;

    RawTArray firstArr{};
    if (ReadProp<RawTArray>(ss, "SequenceActor_First", firstArr) &&
        firstArr.Data && firstArr.Num > 0 && firstArr.Num <= 64 &&
        IsReadableMemory(firstArr.Data, static_cast<size_t>(firstArr.Num) * sizeof(void*)))
    {
        auto** elems = reinterpret_cast<SDK::UObject**>(firstArr.Data);
        for (int32_t i = 0; i < firstArr.Num; ++i) {
            int v = -1; bool pl = false;
            inspectSeqActor(elems[i], v, pl);
            if (v >= 0) {
                if (firstVar < 0 || pl) { firstVar = v; firstPlaying = pl; }
                if (pl) break;
            }
        }
    }

    RawTArray seqArr{};
    if (ReadProp<RawTArray>(ss, "SequenceActor", seqArr) &&
        seqArr.Data && seqArr.Num > 0 && seqArr.Num <= 64 &&
        IsReadableMemory(seqArr.Data, static_cast<size_t>(seqArr.Num) * sizeof(void*)))
    {
        auto** elems = reinterpret_cast<SDK::UObject**>(seqArr.Data);
        inspectSeqActor(elems[0], seq0Var, seq0Playing);
    }

    int activeVar = 0;
    if (firstVar >= 0 && firstPlaying)      activeVar = firstVar;
    else if (seq0Var >= 0 && seq0Playing)   activeVar = seq0Var;
    else if (firstVar >= 0)                 activeVar = firstVar;
    else if (seq0Var >= 0)                  activeVar = seq0Var;

    const bool hasMulti = (activeVar > 0) ||
        (firstVar >= 0 && seq0Var >= 0 && firstVar != seq0Var);

    const int  prevVar = g_activeCam00Variant.exchange(activeVar, std::memory_order_acq_rel);
    const bool prevMulti = g_activeCam00HasVariants.exchange(hasMulti, std::memory_order_acq_rel);
    if (activeVar != prevVar || (hasMulti && !prevMulti)) {
        DebugLog("[CAM00_VAR] Fighter %d (%s): Cam 00 Variant %d (multi=%d, first=%d[play=%d], seq0=%d[play=%d])",
            fid, code.c_str(), activeVar + 1, hasMulti ? 1 : 0,
            firstVar, firstPlaying ? 1 : 0, seq0Var, seq0Playing ? 1 : 0);
    }
}

// Stops any leftover playing/paused menu_demo_<otherFighter>_* sequence actors from a previously
// loaded character so their animated PointLight / PPV tracks can never bleed onto the new fighter.
static void StopStaleOtherFighterSequences() {
    if (!g_gobjects) return;
    std::string curCode = GetFighterCodeById(g_activeTitleFighterIdFast.load(std::memory_order_relaxed));
    if (curCode.empty()) return;
    for (char& ch : curCode) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));

    int stoppedCount = 0;
    const int32_t total = g_gobjects->Num();
    for (int32_t i = 0; i < total; ++i) {
        SDK::UObject* obj = g_gobjects->GetByIndex(i);
        if (!IsLiveObject(obj) || obj->IsDefaultObject()) continue;
        const std::string clsName = GetObjNameSafe(obj->Class);
        if (clsName.find("LevelSequenceActor") == std::string::npos) continue;

        SDK::UObject* seqAsset = nullptr;
        if (SDK::UFunction* fnGetSeq = FindFunctionOnStruct(obj->Class, "GetSequence")) {
            struct { SDK::UObject* Ret; } p{};
            InvokeRawPE(obj, fnGetSeq, &p);
            seqAsset = p.Ret;
        }
        if (!IsLiveObject(seqAsset)) continue;
        std::string seqName = GetObjNameSafe(seqAsset);
        for (char& ch : seqName) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        // Match "menu_demo_<3-letter-code>" or "menu_demo_<3-letter-code>_..."
        constexpr const char* kPrefix = "menu_demo_";
        constexpr size_t kPrefixLen = 10;
        if (seqName.size() < kPrefixLen + 3 || seqName.compare(0, kPrefixLen, kPrefix) != 0) continue;
        const bool isThreeLetters =
            (seqName[kPrefixLen] >= 'a' && seqName[kPrefixLen] <= 'z') &&
            (seqName[kPrefixLen + 1] >= 'a' && seqName[kPrefixLen + 1] <= 'z') &&
            (seqName[kPrefixLen + 2] >= 'a' && seqName[kPrefixLen + 2] <= 'z');
        if (!isThreeLetters) continue;
        if (seqName.size() > kPrefixLen + 3 && seqName[kPrefixLen + 3] != '_') continue;
        const std::string seqCode = seqName.substr(kPrefixLen, 3);
        if (seqCode == curCode) continue;

        SDK::UObject* player = nullptr;
        if (SDK::UFunction* fnGetPlayer = FindFunctionOnStruct(obj->Class, "GetSequencePlayer")) {
            struct { SDK::UObject* Ret; } p{};
            InvokeRawPE(obj, fnGetPlayer, &p);
            player = p.Ret;
        }
        if (!IsLiveObject(player)) continue;

        bool active = false;
        if (SDK::UFunction* fnPlay = FindFunctionOnStruct(player->Class, "IsPlaying")) {
            struct { bool Ret; } p{}; InvokeRawPE(player, fnPlay, &p); if (p.Ret) active = true;
        }
        if (!active) {
            if (SDK::UFunction* fnPause = FindFunctionOnStruct(player->Class, "IsPaused")) {
                struct { bool Ret; } p{}; InvokeRawPE(player, fnPause, &p); if (p.Ret) active = true;
            }
        }
        if (!active) continue;

        if (SDK::UFunction* fnStop = FindFunctionOnStruct(player->Class, "Stop")) {
            g_syntheticReloadInProgress = true;
            InvokeRawPE(player, fnStop, nullptr);
            g_syntheticReloadInProgress = false;
            ++stoppedCount;
        }
    }
    if (stoppedCount > 0) {
        DebugLog("[CAM] Stopped %d stale sequence(s) from previous fighter before Apply (active=%s)",
            stoppedCount, curCode.c_str());
    }
}

static void TriggerSequenceCameraChange(int camIndex, bool scheduleLightingRefresh = false) {
    RefreshSceneActorCaches();
    auto* sc = g_seqControlActor.Resolve();
    if (!sc) {
        DebugLog("[CAM] TriggerSequenceCameraChange(%d): BP_SequenceControl not found yet.", camIndex);
        return;
    }
    if (SDK::UFunction* fnSetSeq = FindFunctionOnStruct(sc->Class, "SetSequenceNo")) {
        if (scheduleLightingRefresh) {
            // Do NOT call SetSequenceNo() while SwitchSubLevel() is mid-swap — doing so runs on the
            // previous character's unloading sublevel (e.g. Roger Jr. Cam 04 -> Victor Cam 00 locks
            // Roger Jr.'s Cam 00 PointLights and drops dark PPVs). WaitSettle applies the camera &
            // lighting cleanly once the new character and sublevel have finished loading.
            g_cam00FixStage = Cam00FixStage::WaitCharLoaded;
            g_camFixTargetSeqNo = camIndex;
            g_cam00FixTargetMs = GetTickCount64() + 10000ull; // 10s safety timeout
            DebugLog("[CAM] Armed Cam %02d lighting refresh: waiting for SoloCharacter::IsLoaded() == true", camIndex);
            return;
        }

        g_cam00FixStage = Cam00FixStage::Idle;
        g_cam00FixTargetMs = 0;
        struct { int32_t SequenceNo; bool bForce; uint8_t Pad[3]; } p{ camIndex, true, {} };
        g_syntheticReloadInProgress = true;
        InvokeRawPE(sc, fnSetSeq, &p);
        g_syntheticReloadInProgress = false;

        if (auto* ss = g_seqSelectActor.Resolve()) {
            if (SDK::UFunction* fnReplace = FindFunctionOnStruct(ss->Class, "ReplaceLight")) {
                g_syntheticReloadInProgress = true;
                InvokeRawPE(ss, fnReplace, nullptr);
                g_syntheticReloadInProgress = false;
            }
        }
        if (camIndex == 0) {
            ArmDualCam00TitleFix();
            RefreshActiveCam00Variant();
        }
        else {
            g_dualTitleFixUntilMs = 0;
        }
        g_lastActiveSeqNo.store(camIndex, std::memory_order_relaxed);
        g_capturedLightsSeqNo = -999;
        g_capturedPPVsSeqNo = -999;
        g_hasLastCamWrite = false;
        DebugLog("[CAM] Called BP_SequenceControl::SetSequenceNo(%d, true) + ReplaceLight()", camIndex);
        DumpTitleLightingState("ManualCam");
    }
}

struct PendingAsyncReload {
    bool        active = false;
    bool        unloadSent = false;
    int32_t     fighterId = 0;
    int32_t     customizeSlot = -1;
    int32_t     costumeType = 0;
    std::string overridePath;
    int         targetCam = -1;
    int         waitTicks = 0;
};
static PendingAsyncReload g_asyncReload;

static int32_t   g_loadedTitleFighterId = -1;
static int32_t   g_loadedTitleSlot = -1;
static int32_t   g_loadedTitleCostumeType = -1;
static bool      g_pendingPropDiag = false;
static bool      g_prevSoloIsLoaded = false;
static bool      g_bootRandomRolled = false;
static bool      g_charLoadInFlight = false;
static ULONGLONG g_charLoadInFlightStartMs = 0;

static bool RollRandomTitleCharacterOnGameThread(bool triggerReload, bool showToastMsg);

static void OnTitleSetupDataPost(SDK::UObject* self) {
    if (!IsLiveObject(self)) return;
    g_charSwitchActor.Set(self);

    // Kick off Path A immediately if not started yet so customize_save_data_0..4 + "global" finishes well before SetCustomizeSlot!
    TickPathACustomizeSaveLoader(true, false);

    int32_t origDefId = -1;
    ReadProp<int32_t>(self, "DefaultFighterId", origDefId);
    if (!g_bootVanillaCaptured && !g_inMainMenu.load(std::memory_order_acquire) && origDefId >= 0) {
        g_bootVanillaCaptured = true;
        g_bootVanillaFighterId.store(origDefId, std::memory_order_release);
        g_bootVanillaSlot = -1;
        g_bootVanillaCostumeType = 55;
        g_bootVanillaOverridePath.clear();
        DebugLog("[VANILLA_BOOT] Captured vanilla DLC fighter inside SetupData: DefaultFighterId=%d", origDefId);
    }

    if (g_hasEnteredMainMenuEver.load(std::memory_order_acquire) ||
        g_inMainMenu.load(std::memory_order_acquire) ||
        g_syntheticReloadInProgress) return;

    Config cfgSnap;
    {
        std::lock_guard<std::mutex> lock(g_cfgMutex);
        cfgSnap = g_cfg;
    }

    // Wait briefly (up to 3s, typically <100ms) for Path A (customize_save_data_0..4 + "global") when needed on boot:
    // - Sync with Main Menu Character Display Settings (reads Main Menu pick directly from "global" on Title Screen!)
    // - Fresh install (fighterId < 0, to pre-fill manual dropdowns with the player's Main Menu character)
    // - Randomize on Boot with Custom/Shared pools enabled
    const bool needSyncGlobal = (cfgSnap.scopeMode == static_cast<int>(ScopeMode::FollowMainMenuSettings));
    const bool needFreshInit = (cfgSnap.fighterId < 0);
    const bool needRandSaves = (!g_bootRandomRolled && cfgSnap.randomizeOnBoot &&
        cfgSnap.scopeMode == static_cast<int>(ScopeMode::StartScreenOnly) &&
        (cfgSnap.randomizeIncludeCustom || cfgSnap.randomizeIncludeShared));
    if ((needSyncGlobal || needFreshInit || needRandSaves) &&
        !g_pathACustomSavesReady.load(std::memory_order_acquire) &&
        g_pathA.resolved && !g_pathA.done && !g_pathA.failed)
    {
        const ULONGLONG waitStart = GetTickCount64();
        while (!g_pathACustomSavesReady.load(std::memory_order_acquire) && !g_pathA.done && !g_pathA.failed) {
            TickPathACustomizeSaveLoader(true, false);
            if (g_pathACustomSavesReady.load(std::memory_order_acquire) || g_pathA.done || g_pathA.failed) break;
            if (GetTickCount64() - waitStart >= 3000ull) break;
            Sleep(2);
        }
        DebugLog("[BOOT_EARLY] Waited %llu ms inside SetupData for Path A saves + global (ready=%d, sync=%d, fresh=%d, rand=%d)",
            static_cast<unsigned long long>(GetTickCount64() - waitStart),
            g_pathACustomSavesReady.load(std::memory_order_acquire) ? 1 : 0,
            needSyncGlobal ? 1 : 0, needFreshInit ? 1 : 0, needRandSaves ? 1 : 0);
        std::lock_guard<std::mutex> lock(g_cfgMutex);
        cfgSnap = g_cfg;
    }

    // Fresh install fallback: if Main Menu Display is set to Default (or global wasn't readable),
    // pre-fill manual Character & Outfit dropdowns with the game's current vanilla DefaultFighterId.
    if (cfgSnap.fighterId < 0 && origDefId >= 0) {
        {
            std::lock_guard<std::mutex> lock(g_cfgMutex);
            if (g_cfg.fighterId < 0) {
                g_cfg.fighterId = origDefId;
                g_cfg.costumeCategory = static_cast<int>(CostumeCategory::Preset);
                g_cfg.presetCostumeType = 0;
                auto& mem = g_cfg.charSlotMemory[g_cfg.fighterId];
                mem.costumeCategory = g_cfg.costumeCategory;
                mem.presetCostumeType = 0;
            }
            cfgSnap = g_cfg;
        }
        DebugLog("[FRESH_INIT] Pre-filled manual Character & Outfit dropdowns with vanilla DefaultFighterId=%d", origDefId);
        RequestConfigSave();
    }

    // Instant Randomize on Boot: roll BEFORE Tekken 8 starts its first boot character load
    // whenever presets-only is used or Path A saves are already ready.
    if (!g_bootRandomRolled && cfgSnap.randomizeOnBoot &&
        cfgSnap.scopeMode == static_cast<int>(ScopeMode::StartScreenOnly))
    {
        if (!g_rosterScanned) DiscoverFightersOnGameThread();
        const bool needSaves = cfgSnap.randomizeIncludeCustom || cfgSnap.randomizeIncludeShared;
        if (g_rosterScanned && (!needSaves || g_pathACustomSavesReady.load(std::memory_order_acquire))) {
            g_bootRandomRolled = true;
            if (RollRandomTitleCharacterOnGameThread(/*triggerReload=*/false, /*showToastMsg=*/false)) {
                std::lock_guard<std::mutex> lock(g_cfgMutex);
                cfgSnap = g_cfg;
            }
        }
    }

    // Ensure g_presetCostumeTypeIds reflects the exact target fighter (e.g. Clive P4=11, Victor P4=30, Paul P4=20)
    // before ComputeEffectiveTargetLoad overrides SetCostumeType; otherwise an invalid enum hangs boot loading!
    if (cfgSnap.scopeMode == static_cast<int>(ScopeMode::StartScreenOnly) && cfgSnap.fighterId >= 0) {
        int32_t probedFid = -1;
        {
            std::lock_guard<std::mutex> lock(g_slotsMutex);
            probedFid = g_probedSlots.probed ? g_probedSlots.fighterId : -1;
        }
        if (probedFid != cfgSnap.fighterId) {
            ProbeFighterSlotsOnGameThread(cfgSnap.fighterId);
        }
    }

    int32_t tFighter = 0, tSlot = -1, tType = 0;
    std::string tOv;
    bool shouldOverride = false;
    ComputeEffectiveTargetLoad(cfgSnap, tFighter, tSlot, tType, tOv, shouldOverride, /*allowPendingCustomSaves=*/true);
    if (!shouldOverride || tFighter < 0) {
        if (origDefId >= 0) {
            g_activeSubLevelFighterId = origDefId;
            g_loadedTitleFighterId = origDefId;
            g_activeTitleFighterIdFast.store(origDefId, std::memory_order_relaxed);
            g_loadedTitleSlot = -1;
            g_activeTitleSlotFast.store(-1, std::memory_order_relaxed);
            g_loadedTitleCostumeType = 55;
            g_activeTitleCostumeTypeFast.store(55, std::memory_order_relaxed);
        }
        return;
    }

    std::string code = GetFighterCodeById(tFighter);
    if (code.empty() && g_cdoProfileLib && g_fnGetCharStrId) {
        struct {
            int32_t      fighter_id;
            bool         is_upper;
            uint8_t      Pad_5[3];
            SDK::FString ReturnValue;
            uint8_t      ExtraPad[0x10]{};
        } idp{};
        idp.fighter_id = tFighter;
        idp.is_upper = false;
        InvokeRawPE(g_cdoProfileLib, g_fnGetCharStrId, &idp);
        code = idp.ReturnValue.ToString();
        for (char& ch : code) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    if (code.empty()) {
        DebugLog("[BOOT_EARLY] Could not resolve codename for fighter=%d -> deferring to OnPlayAnimIn", tFighter);
        return;
    }

    const std::wstring codeW = Utf8ToWide(code);
    const std::wstring daPath = L"/Game/Stage/UI_Stage/MainMenu/character/" + codeW + L"/DA_MainMenu_" + codeW + L".DA_MainMenu_" + codeW;
    SDK::UObject* da = LoadAssetByPath(daPath);
    if (!da) {
        DebugLog("[BOOT_EARLY] Failed to load %s -> deferring to OnPlayAnimIn", WideToUtf8(daPath).c_str());
        return;
    }

    WriteProp<int32_t>(self, "DefaultFighterId", tFighter);
    WriteProp<SDK::UObject*>(self, "MenuPrimaryDataSet", da);

    g_overrideNativeCostumeType.store(tType, std::memory_order_release);
    g_overrideNativeCustomizeSlot.store(tSlot, std::memory_order_release);
    g_bootCustomSlotUsedReady.store(false, std::memory_order_release);

    g_bootEarlyApplied = true;
    g_activeSubLevelFighterId = tFighter;
    g_loadedTitleFighterId = tFighter;
    g_activeTitleFighterIdFast.store(tFighter, std::memory_order_relaxed);
    g_loadedTitleSlot = tSlot;
    g_activeTitleSlotFast.store(tSlot, std::memory_order_relaxed);
    g_loadedTitleCostumeType = tType;
    g_activeTitleCostumeTypeFast.store(tType, std::memory_order_relaxed);
    g_overrodeCharacterOnTitle = (tFighter != origDefId || tType != 55);
    g_charLoadInFlight = true;
    g_charLoadInFlightStartMs = GetTickCount64();

    DebugLog("[BOOT_EARLY] SetupData intercepted: vanilla=%d -> fighter=%d (%s) slot=%d type=%d da=%p",
        origDefId, tFighter, code.c_str(), tSlot, tType, da);
}

static void SyncCharacterExtraItemsOnGameThread(const char* tag, bool showProps) {
    if (!showProps) {
        // Immediately clear any spawned BP_TitleCharacterProp_C (e.g. Lee's rose) when unloading/reloading
        // so props never float in mid-air while switching characters or outfits.
        if (auto* cs = g_charSwitchActor.Resolve()) {
            if (SDK::UFunction* fnClearProp = FindFunctionOnStruct(cs->Class, "ClearPropMesh")) {
                g_syntheticReloadInProgress = true;
                InvokeRawPE(cs, fnClearProp, nullptr);
                g_syntheticReloadInProgress = false;
                DebugLog("[PROP_SYNC] (%s) Called BP_CharacterSwitch::ClearPropMesh()", tag ? tag : "?");
            }
        }
        return;
    }

    const bool isLoadedPhase = (tag && std::strcmp(tag, "Loaded") == 0);
    if (!isLoadedPhase) return;

    auto* ss = g_seqSelectActor.Resolve();
    if (!ss) return;

    // Generic Title/Main Menu character prop sync (spawns/updates BP_TitleCharacterProp_C, e.g. Lee's rose,
    // and cleans up previous character props automatically for every current & future DLC fighter).
    // Note: Do NOT manually play Sequencer_First (*_00_fadeIn) here — on Roger Jr. (inu), menu_demo_inu_00_fadeIn_01
    // fights Camera 00 framing and snaps the camera onto the chest/pouch during live character switches.
    SDK::UObject* da = nullptr;
    if (ReadProp<SDK::UObject*>(ss, "MainMenuDataAsset", da) && IsLiveObject(da)) {
        if (auto* cs = g_charSwitchActor.Resolve()) {
            if (SDK::UFunction* fnSetProp = FindFunctionOnStruct(cs->Class, "SetPropMesh")) {
                struct { SDK::UObject* Data; } p{ da };
                g_syntheticReloadInProgress = true;
                InvokeRawPE(cs, fnSetProp, &p);
                g_syntheticReloadInProgress = false;
                DebugLog("[PROP_SYNC] Called BP_CharacterSwitch::SetPropMesh(%s)", GetObjNameSafe(da).c_str());
            }
        }
    }
}

static bool      g_swapHideActive = false;
static bool      g_swapHideIsOutfitSwap = false;
static int       g_swapHidePostTicks = 0;
static ULONGLONG g_swapHideRevealMs = 0;
static ULONGLONG g_swapHideDeadlineMs = 0;
static std::vector<SafeObjRef<SDK::UObject>> g_swapHiddenActors;

// Smooth fade-out -> load -> fade-in for same-fighter outfit swaps (hardware-independent)
enum class OutfitSwapFadeStage : int {
    None = 0,
    FadeToBlack = 1, // Smoothly ease FadePostProcessVolume 0.0 -> 1.0 (220 ms) before unloading old outfit
    HoldBlack = 2, // Hold FadePostProcessVolume at 1.0 while new outfit loads
    FadeIn = 3  // Smoothly ease FadePostProcessVolume 1.0 -> 0.0 (550 ms) after revealing new outfit
};
static OutfitSwapFadeStage g_outfitFadeStage = OutfitSwapFadeStage::None;
static ULONGLONG           g_outfitFadeStartMs = 0;
static float               g_outfitFadeFromW = 0.0f;
static float               g_outfitFadeCurrentW = 0.0f;

static void ResetOutfitSwapFade(bool clearFadePpv = false) {
    g_outfitFadeStage = OutfitSwapFadeStage::None;
    g_outfitFadeStartMs = 0;
    g_outfitFadeFromW = 0.0f;
    g_outfitFadeCurrentW = 0.0f;
    if (clearFadePpv) {
        if (auto* sc = g_seqControlActor.Resolve()) {
            SDK::APostProcessVolume* fadePpv = nullptr;
            if (ReadProp<SDK::APostProcessVolume*>(sc, "FadePostProcessVolume", fadePpv) && IsLiveObject(fadePpv)) {
                fadePpv->BlendWeight = 0.0f;
            }
        }
    }
}

static void CallActorSetHiddenInGame(SDK::UObject* actor, bool hidden) {
    if (!IsLiveObject(actor)) return;
    if (SDK::UFunction* fn = FindFunctionOnStruct(actor->Class, "SetActorHiddenInGame")) {
        struct { bool bNewHidden; } p{ hidden };
        g_syntheticReloadInProgress = true;
        InvokeRawPE(actor, fn, &p);
        g_syntheticReloadInProgress = false;
    }
}

static void TrackAndHideSwapCharActor(SDK::UObject* actor) {
    if (!IsLiveObject(actor) || actor->IsDefaultObject()) return;
    CallActorSetHiddenInGame(actor, true);
    for (auto& ref : g_swapHiddenActors) {
        if (ref.Resolve() == actor) return;
    }
    SafeObjRef<SDK::UObject> r;
    r.Set(actor);
    g_swapHiddenActors.push_back(r);
}

static void HideLiveTitleCharActorsForSwap() {
    if (!g_clsPolarisCharActor) return;
    auto* arr = SDK::UObject::GObjects.GetTypedPtr();
    if (!arr) return;
    const int32_t count = arr->Num();
    for (int32_t i = 0; i < count; ++i) {
        SDK::UObject* obj = arr->GetByIndex(i);
        if (!IsLiveObject(obj) || obj->IsDefaultObject()) continue;
        if (!IsObjectA(obj, g_clsPolarisCharActor)) continue;
        TrackAndHideSwapCharActor(obj);
    }
}

static void RevealSwapHiddenTitleCharActors(const char* reason) {
    if (!g_swapHideActive && g_swapHiddenActors.empty()) return;
    int unhidden = 0;
    for (auto& ref : g_swapHiddenActors) {
        if (SDK::UObject* obj = ref.Resolve()) {
            CallActorSetHiddenInGame(obj, false);
            ++unhidden;
        }
    }
    if (g_clsPolarisCharActor) {
        if (auto* arr = SDK::UObject::GObjects.GetTypedPtr()) {
            const int32_t count = arr->Num();
            for (int32_t i = 0; i < count; ++i) {
                SDK::UObject* obj = arr->GetByIndex(i);
                if (!IsLiveObject(obj) || obj->IsDefaultObject()) continue;
                if (IsObjectA(obj, g_clsPolarisCharActor)) {
                    CallActorSetHiddenInGame(obj, false);
                }
            }
        }
    }
    g_swapHiddenActors.clear();
    g_swapHideActive = false;
    g_swapHideIsOutfitSwap = false;
    g_swapHidePostTicks = 0;
    g_swapHideRevealMs = 0;
    g_swapHideDeadlineMs = 0;
    DebugLog("[SWAP_HIDE] Revealed character actor(s) (%s, tracked=%d)", reason ? reason : "?", unhidden);
}

static void ExecuteCharacterReloadNow(int32_t fighterId, int32_t customizeSlot, int32_t costumeType, const std::string& overridePath, int targetCam) {
    RefreshSceneActorCaches();
    SyncCharacterExtraItemsOnGameThread("PreLoad", false);

    const bool sublevelChanged = (fighterId != g_activeSubLevelFighterId);
    if (sublevelChanged) {
        ResetOutfitSwapFade(true);
        g_activeCam00Variant.store(0, std::memory_order_release);
        g_activeCam00HasVariants.store(false, std::memory_order_release);
    }
    else if (g_onTitleScreen.load(std::memory_order_acquire) && g_outfitFadeStage == OutfitSwapFadeStage::None) {
        g_outfitFadeStage = OutfitSwapFadeStage::HoldBlack;
        g_outfitFadeStartMs = GetTickCount64();
    }
    SDK::UObject* poseAnim = nullptr;
    ApplyMenuDataAssetForFighter(fighterId, &poseAnim);

    // Update BP_CharacterSwitch_C display fields WITHOUT overwriting DefaultFighterId (preserve DLC default!)
    if (auto* cs = g_charSwitchActor.Resolve()) {
        WriteProp<int32_t>(cs, "Fighter ID", fighterId);
        WriteProp<int32_t>(cs, "Customize Slot", customizeSlot);
        WriteProp<int32_t>(cs, "Costume Type", costumeType);
        if (poseAnim) WriteProp<SDK::UObject*>(cs, "TargetAnimSequence", poseAnim);
    }

    const std::wstring ovW = Utf8ToWide(overridePath);

    bool invoked = false;
    if (auto* soloBp = g_soloCharBpActor.Resolve()) {
        if (SDK::UFunction* fnReq = FindFunctionOnStruct(soloBp->Class, "RequestCharacter")) {
            DumpFunctionParamsOnce(fnReq, "BP_PolarisSoloCharacter::RequestCharacter");

            static const char* kFighterNames[] = { "FighterID", "Fighter ID", "fighter_id" };
            static const char* kAnimNames[] = { "AnimSequence", "Anim Sequence", "TargetAnimSequence" };
            static const char* kOvNames[] = { "OverrideCustomizeSetPath", "Override Path", "overridePathToCustomizeSet" };
            static const char* kSlotNames[] = { "CustomizeSlot", "Customize Slot", "customizeslot_id" };
            static const char* kTypeNames[] = { "CostumeType", "Costume Type", "costumetype_id" };

            const int32_t offFighter = FindAnyPropertyOffset(fnReq, kFighterNames, std::size(kFighterNames));
            const int32_t offAnim = FindAnyPropertyOffset(fnReq, kAnimNames, std::size(kAnimNames));
            const int32_t offOvPath = FindAnyPropertyOffset(fnReq, kOvNames, std::size(kOvNames));
            const int32_t offSlot = FindAnyPropertyOffset(fnReq, kSlotNames, std::size(kSlotNames));
            const int32_t offType = FindAnyPropertyOffset(fnReq, kTypeNames, std::size(kTypeNames));

            if (offFighter >= 0) {
                alignas(16) uint8_t paramBuf[256]{};
                SDK::FString ovFStr = ovW.empty() ? SDK::FString() : SDK::FString(ovW.c_str());

                const int32_t bpCostumeType = -1;
                if (offFighter + 4 <= static_cast<int32_t>(sizeof(paramBuf)))
                    std::memcpy(paramBuf + offFighter, &fighterId, sizeof(fighterId));
                if (offAnim >= 0 && offAnim + 8 <= static_cast<int32_t>(sizeof(paramBuf)))
                    std::memcpy(paramBuf + offAnim, &poseAnim, sizeof(poseAnim));
                if (offOvPath >= 0 && offOvPath + static_cast<int32_t>(sizeof(SDK::FString)) <= static_cast<int32_t>(sizeof(paramBuf)))
                    std::memcpy(paramBuf + offOvPath, &ovFStr, sizeof(SDK::FString));
                if (offSlot >= 0 && offSlot + 4 <= static_cast<int32_t>(sizeof(paramBuf)))
                    std::memcpy(paramBuf + offSlot, &customizeSlot, sizeof(customizeSlot));
                if (offType >= 0 && offType + 4 <= static_cast<int32_t>(sizeof(paramBuf)))
                    std::memcpy(paramBuf + offType, &bpCostumeType, sizeof(bpCostumeType));

                const bool preLoaded = CallSoloIsLoaded(soloBp);
                const bool preUnLoaded = CallSoloIsUnLoaded(soloBp);

                g_overrideNativeCostumeType.store(costumeType, std::memory_order_release);
                g_overrideNativeCustomizeSlot.store(customizeSlot, std::memory_order_release);
                g_syntheticReloadInProgress = true;
                InvokeRawPE(soloBp, fnReq, paramBuf);
                g_syntheticReloadInProgress = false;
                invoked = true;

                const bool postLoaded = CallSoloIsLoaded(soloBp);
                const bool postUnLoaded = CallSoloIsUnLoaded(soloBp);
                DebugLog("[RELOAD] BP_PolarisSoloCharacter::RequestCharacter(fighter=%d, anim=%p, slot=%d, nativeType=%d, ov='%s') pre(L=%d,U=%d) post(L=%d,U=%d)",
                    fighterId, poseAnim, customizeSlot, costumeType, overridePath.c_str(),
                    preLoaded ? 1 : 0, preUnLoaded ? 1 : 0, postLoaded ? 1 : 0, postUnLoaded ? 1 : 0);
            }
        }
    }

    if (!invoked) {
        if (auto* soloLoad = g_soloCharLoadActor.Resolve()) {
            if (g_fnReqCharLoad) {
                struct {
                    int32_t      fighter_id;
                    int32_t      customizeslot_id;
                    int32_t      costumetype_id;
                    uint8_t      Pad_C[4];
                    SDK::FString overridePathToCustomizeSet;
                    bool         ReturnValue;
                    uint8_t      Pad_21[7];
                } p{};
                p.fighter_id = fighterId;
                p.customizeslot_id = customizeSlot;
                p.costumetype_id = costumeType;
                p.overridePathToCustomizeSet = ovW.empty() ? SDK::FString() : SDK::FString(ovW.c_str());

                g_overrideNativeCostumeType.store(costumeType, std::memory_order_release);
                g_overrideNativeCustomizeSlot.store(customizeSlot, std::memory_order_release);
                g_syntheticReloadInProgress = true;
                InvokeRawPE(soloLoad, g_fnReqCharLoad, &p);
                g_syntheticReloadInProgress = false;
                invoked = p.ReturnValue;
                DebugLog("[RELOAD] Fallback C++ RequestCharacterLoad(fighter=%d, slot=%d, nativeType=%d) -> %d",
                    fighterId, customizeSlot, costumeType, p.ReturnValue ? 1 : 0);
            }
        }
        else {
            DebugLog("[RELOAD] No SoloCharacter actor alive yet!");
        }
    }

    if (invoked) {
        g_loadedTitleFighterId = fighterId;
        g_activeTitleFighterIdFast.store(fighterId, std::memory_order_relaxed);
        g_loadedTitleSlot = customizeSlot;
        g_activeTitleSlotFast.store(customizeSlot, std::memory_order_relaxed);
        g_loadedTitleCostumeType = costumeType;
        g_activeTitleCostumeTypeFast.store(costumeType, std::memory_order_relaxed);
        g_pendingPropDiag = true;
        g_prevSoloIsLoaded = false;
        g_charLoadInFlight = true;
        g_charLoadInFlightStartMs = GetTickCount64();
        if (g_onTitleScreen.load(std::memory_order_acquire)) {
            g_swapHideActive = true;
            g_swapHideIsOutfitSwap = !sublevelChanged;
            g_swapHidePostTicks = 0;
            g_swapHideRevealMs = 0;
            g_swapHideDeadlineMs = GetTickCount64() + 12000ull;
            HideLiveTitleCharActorsForSwap();
        }
    }

    if (targetCam >= 0) {
        const int curSeq = g_lastActiveSeqNo.load(std::memory_order_relaxed);
        if (sublevelChanged || curSeq != targetCam) {
            TriggerSequenceCameraChange(targetCam, true);
        }
        else {
            DebugLog("[CAM] Same fighter & camera (Cam %02d) -> skipped redundant SetSequenceNo/ReplaceLight refresh", targetCam);
        }
    }
}

static void TriggerCharacterReloadOnGameThread(int32_t fighterId, int32_t customizeSlot, int32_t costumeType, const std::string& overridePath, int targetCam) {
    RefreshSceneActorCaches();

    SDK::UObject* soloActor = g_soloCharBpActor.Resolve();
    if (!soloActor) soloActor = g_soloCharLoadActor.Resolve();

    const bool isLoaded = soloActor ? CallSoloIsLoaded(soloActor) : false;
    const bool isUnLoaded = soloActor ? CallSoloIsUnLoaded(soloActor) : true;
    const ULONGLONG now = GetTickCount64();
    if (g_charLoadInFlight && (isLoaded || (now - g_charLoadInFlightStartMs > 10000ull))) {
        g_charLoadInFlight = false;
    }
    const bool inFlight = soloActor && !isLoaded && (g_charLoadInFlight || !isUnLoaded);
    const bool lightingBusy = (g_cam00FixStage != Cam00FixStage::Idle) ||
        (g_lightingSettleUntilMs != 0 && now < g_lightingSettleUntilMs);

    // If a character is currently loaded, mid-load, lighting-settling, or an async reload is already queued,
    // coalesce to the latest selection and wait for Apply(0) + lighting settle + clean unload before calling RequestCharacter.
    // This prevents back-to-back SwitchSubLevel calls from dropping the -10 EV GlobalPostProcessVolume.
    if (soloActor && g_fnReqCharUnload && (g_asyncReload.active || isLoaded || inFlight || lightingBusy)) {
        const bool wasAlreadyWaiting = g_asyncReload.active;
        const bool isSameFighterOutfitSwap =
            g_onTitleScreen.load(std::memory_order_acquire) &&
            (fighterId >= 0) &&
            (fighterId == g_activeSubLevelFighterId);
        if (isSameFighterOutfitSwap &&
            g_outfitFadeStage != OutfitSwapFadeStage::FadeToBlack &&
            g_outfitFadeStage != OutfitSwapFadeStage::HoldBlack)
        {
            g_outfitFadeFromW = (g_outfitFadeStage == OutfitSwapFadeStage::FadeIn)
                ? (std::max)(0.0f, (std::min)(1.0f, g_outfitFadeCurrentW))
                : 0.0f;
            g_outfitFadeStage = OutfitSwapFadeStage::FadeToBlack;
            g_outfitFadeStartMs = now;
        }
        else if (!isSameFighterOutfitSwap && g_outfitFadeStage != OutfitSwapFadeStage::None) {
            ResetOutfitSwapFade(true);
        }

        g_asyncReload.active = true;
        g_asyncReload.fighterId = fighterId;
        g_asyncReload.customizeSlot = customizeSlot;
        g_asyncReload.costumeType = costumeType;
        g_asyncReload.overridePath = overridePath;
        g_asyncReload.targetCam = targetCam;
        if (!wasAlreadyWaiting) {
            g_asyncReload.waitTicks = 0;
            if (isLoaded && !lightingBusy && g_outfitFadeStage != OutfitSwapFadeStage::FadeToBlack) {
                SyncCharacterExtraItemsOnGameThread("Unload", false);
                g_asyncReload.unloadSent = true;
                g_syntheticReloadInProgress = true;
                InvokeRawPE(soloActor, g_fnReqCharUnload, nullptr);
                g_syntheticReloadInProgress = false;
                DebugLog("[RELOAD] Actor loaded -> called RequestCharacterUnload(), waiting for IsUnLoaded() before loading fighter=%d slot=%d type=%d",
                    fighterId, customizeSlot, costumeType);
            }
            else {
                g_asyncReload.unloadSent = false;
                DebugLog("[RELOAD] Actor busy/fading (inFlight=%d lightingBusy=%d fade=%d L=%d U=%d) -> queued coalesced reload for fighter=%d slot=%d type=%d",
                    g_charLoadInFlight ? 1 : 0, lightingBusy ? 1 : 0, static_cast<int>(g_outfitFadeStage), isLoaded ? 1 : 0, isUnLoaded ? 1 : 0,
                    fighterId, customizeSlot, costumeType);
            }
        }
        else {
            DebugLog("[RELOAD] Updated pending async reload target -> fighter=%d slot=%d type=%d",
                fighterId, customizeSlot, costumeType);
        }
        return;
    }

    g_asyncReload.active = false;
    g_asyncReload.unloadSent = false;
    ExecuteCharacterReloadNow(fighterId, customizeSlot, costumeType, overridePath, targetCam);
}

static bool IsSameCharacterAndCostume(int32_t fA, int32_t slotA, int32_t typeA, int32_t fB, int32_t slotB, int32_t typeB) {
    if (fA < 0 || fA != fB) return false;
    if (slotA == slotB && typeA == typeB) return true;
    // Vanilla Main Menu passes (slot=-1, type=55) for Default costume (Preset 1 = type 0).
    if (slotA == -1 && slotB == -1 &&
        ((typeA == 55 && typeB == 0) || (typeB == 55 && typeA == 0)))
    {
        return true;
    }
    return false;
}

static void RestoreVanillaCharacterIfOverridden(const Config& cfgSnap, const char* reasonTag) {
    if (!g_overrodeCharacterOnTitle) return;

    int32_t rFighter = -1, rSlot = -1, rType = 55;
    std::string rOv;

    const bool isDefaultRestore = (reasonTag && (std::strcmp(reasonTag, "OnInitMenus") == 0 ||
        std::strcmp(reasonTag, "SyncToDefault") == 0));
    const MainMenuDisplayInfo mm = GetMainMenuDisplayInfoCopy();
    const int32_t bootVanillaFid = g_bootVanillaFighterId.load(std::memory_order_acquire);
    if (isDefaultRestore && g_bootVanillaCaptured && bootVanillaFid >= 0) {
        rFighter = bootVanillaFid;
        rSlot = g_bootVanillaSlot;
        rType = g_bootVanillaCostumeType;
        rOv = g_bootVanillaOverridePath;
    }
    else if (mm.known && mm.usesCustom && mm.fighterId >= 0) {
        rFighter = mm.fighterId;
        rSlot = mm.slot;
        rType = mm.costumeType;
    }
    else if (g_bootVanillaCaptured && bootVanillaFid >= 0) {
        rFighter = bootVanillaFid;
        rSlot = g_bootVanillaSlot;
        rType = g_bootVanillaCostumeType;
        rOv = g_bootVanillaOverridePath;
    }

    if (rFighter >= 0) {
        g_overrodeCharacterOnTitle = false;
        // Skip unload/reload if the exact same character & outfit is already loaded on screen!
        if ((isDefaultRestore || (reasonTag && std::strcmp(reasonTag, "OnPlayAnimDecideOut") == 0)) &&
            IsSameCharacterAndCostume(g_loadedTitleFighterId, g_loadedTitleSlot, g_loadedTitleCostumeType, rFighter, rSlot, rType))
        {
            DebugLog("[RESTORE] (%s) Seamless: already displaying fighter=%d slot=%d type=%d -> skipped reload",
                reasonTag, rFighter, rSlot, rType);
            if (reasonTag && std::strcmp(reasonTag, "SyncToDefault") == 0 &&
                cfgSnap.selectedCamera != 0 &&
                cfgSnap.selectedCamera != g_lastActiveSeqNo.load(std::memory_order_relaxed))
            {
                TriggerSequenceCameraChange(cfgSnap.selectedCamera, false);
            }
            return;
        }
        DebugLog("[RESTORE] (%s) Restoring vanilla character: fighter=%d (%s) slot=%d type=%d ov='%s'",
            reasonTag, rFighter, GetFighterCodeById(rFighter).c_str(), rSlot, rType, rOv.c_str());
        const int restoreCam = (reasonTag && std::strcmp(reasonTag, "SyncToDefault") == 0) ? cfgSnap.selectedCamera : -1;
        TriggerCharacterReloadOnGameThread(rFighter, rSlot, rType, rOv, restoreCam);
    }
    else {
        DebugLog("[RESTORE] (%s) No vanilla character snapshot available yet.", reasonTag);
    }
}

static void ApplyTitleUIVisibilityOnGameThread(bool hide) {
    UpdateEffectiveTitleInputBlock();
    auto* w = g_titleWidget.Resolve();
    if (!w) return;

    // Use SetRenderOpacity(0.0f / 1.0f) rather than SetVisibility(Collapsed) so the widget
    // remains ticking and can never stall IsAnimOutFinished() on transition.
    if (SDK::UFunction* fnSetOp = FindFunctionOnStruct(w->Class, "SetRenderOpacity")) {
        struct { float InOpacity; } p{ hide ? 0.0f : 1.0f };
        g_syntheticReloadInProgress = true;
        InvokeRawPE(w, fnSetOp, &p);
        g_syntheticReloadInProgress = false;
        DebugLog("[TITLE_UI] SetRenderOpacity(%.1f) hide=%d", p.InOpacity, hide ? 1 : 0);
    }
}

static bool RollRandomTitleCharacterOnGameThread(bool triggerReload, bool showToastMsg) {
    Config cfgSnap;
    {
        std::lock_guard<std::mutex> lock(g_cfgMutex);
        cfgSnap = g_cfg;
    }
    if (cfgSnap.scopeMode == static_cast<int>(ScopeMode::FollowMainMenuSettings)) return false;

    std::vector<FighterEntry> rosterCopy;
    {
        std::lock_guard<std::mutex> lock(g_rosterMutex);
        rosterCopy = g_roster;
    }
    if (rosterCopy.empty()) return false;

    const bool customReady = g_pathACustomSavesReady.load(std::memory_order_acquire);
    PathASlotIndex idxSnap{};
    if (customReady) {
        std::lock_guard<std::mutex> lock(g_pathASlotIndexMutex);
        idxSnap = g_pathASlotIndex;
    }

    const bool isWhitelist = (cfgSnap.randomizeListMode == 1);
    const bool hasCharList = !cfgSnap.randomizeCharList.empty();
    const bool hasOutfitList = !cfgSnap.randomizeOutfitList.empty();

    // Precompute which fighters have explicit outfit entries in randomizeOutfitList / favoriteOutfits
    std::unordered_set<int32_t> fightersWithOutfitEntries;
    for (const auto& ok : cfgSnap.randomizeOutfitList) {
        const size_t us = ok.find('_');
        if (us != std::string::npos && us > 0) {
            const int32_t fid = std::atoi(ok.substr(0, us).c_str());
            fightersWithOutfitEntries.insert(fid);
        }
    }
    std::unordered_set<int32_t> fightersWithFavOutfits;
    for (const auto& fk : cfgSnap.favoriteOutfits) {
        const size_t us = fk.find('_');
        if (us != std::string::npos && us > 0) {
            const int32_t fid = std::atoi(fk.substr(0, us).c_str());
            fightersWithFavOutfits.insert(fid);
        }
    }

    struct RandomCandidate {
        int32_t fighterId = 8;
        int     category = 0; // 0=Preset, 1=Custom, 2=Shared
        int     slotIdx = 0; // 0..3 / 0..9 / 0..29
        std::string slotTag;
    };

    std::vector<RandomCandidate> pool;
    pool.reserve(256);

    for (const auto& f : rosterCopy) {
        const int32_t fid = f.id;
        const bool inCharList = (cfgSnap.randomizeCharList.find(fid) != cfgSnap.randomizeCharList.end());
        const bool hasSpecificOutfits = (fightersWithOutfitEntries.find(fid) != fightersWithOutfitEntries.end());
        const bool isFavFighter = (cfgSnap.favoriteFighters.find(fid) != cfgSnap.favoriteFighters.end());
        const bool hasFavOutfits = (fightersWithFavOutfits.find(fid) != fightersWithFavOutfits.end());

        if (!isWhitelist) {
            // Blacklist mode: skip excluded characters
            if (inCharList) continue;
        }
        else {
            // Whitelist mode: if any filter is set, fighter must be whitelisted directly or via a specific outfit
            if ((hasCharList || hasOutfitList) && !inCharList && !hasSpecificOutfits) continue;
        }

        auto tryAdd = [&](int cat, int sIdx, const std::string& tag) {
            const std::string outfitKey = std::to_string(fid) + "_" + tag;
            const bool inOutfitList = (cfgSnap.randomizeOutfitList.find(outfitKey) != cfgSnap.randomizeOutfitList.end());
            if (!isWhitelist) {
                if (inOutfitList) return;
            }
            else if (hasCharList || hasOutfitList) {
                // If specific outfits are whitelisted for this fighter, require match; otherwise allow all enabled outfits of whitelisted fighter
                if (hasSpecificOutfits && !inOutfitList) return;
                if (!inCharList && !inOutfitList) return;
            }
            const bool isFavOutfit = (cfgSnap.favoriteOutfits.find(outfitKey) != cfgSnap.favoriteOutfits.end());
            const bool isFav = hasFavOutfits ? isFavOutfit : isFavFighter;
            if (cfgSnap.randomizeFavoritesOnly && !isFav) return;
            const int weight = isFav ? std::clamp(cfgSnap.randomizeFavoriteWeight, 1, 5) : 1;
            for (int w = 0; w < weight; ++w) {
                pool.push_back({ fid, cat, sIdx, tag });
            }
            };

        if (cfgSnap.randomizeIncludePresets) {
            for (int p = 0; p < kMaxPresets; ++p) {
                tryAdd(static_cast<int>(CostumeCategory::Preset), p, "P" + std::to_string(p + 1));
            }
        }
        if (cfgSnap.randomizeIncludeCustom && customReady && idxSnap.ready && fid >= 0 && fid < 60) {
            for (int s = 0; s < kMaxCustomSlots; ++s) {
                if (idxSnap.customFilled[fid][s]) {
                    tryAdd(static_cast<int>(CostumeCategory::CustomSlot), s, "C" + std::to_string(s + 1));
                }
            }
        }
        if (cfgSnap.randomizeIncludeShared && customReady && idxSnap.ready) {
            for (int s = 0; s < kMaxSharedSlots; ++s) {
                if (!idxSnap.sharedFilled[s]) continue;
                if (SharedSlotHiddenFor(idxSnap, s, fid)) continue;
                tryAdd(static_cast<int>(CostumeCategory::SharedSlot), s, "S" + std::to_string(s + 1));
            }
        }
    }

    if (pool.empty()) {
        DebugLog("[RANDOM] Candidate pool empty (mode=%s, favOnly=%d) -> keeping current selection",
            isWhitelist ? "Whitelist" : "Blacklist", cfgSnap.randomizeFavoritesOnly ? 1 : 0);
        if (showToastMsg && cfgSnap.showStatusToast) {
            PushStatusToast(cfgSnap.randomizeFavoritesOnly
                ? "Randomizer: No favorited characters/outfits matched!"
                : "Randomizer: Candidate pool is empty!");
        }
        return false;
    }

    const int curSlotIdx = (cfgSnap.costumeCategory == static_cast<int>(CostumeCategory::Preset))
        ? std::clamp(cfgSnap.presetCostumeType, 0, kMaxPresets - 1)
        : (cfgSnap.costumeCategory == static_cast<int>(CostumeCategory::CustomSlot))
        ? std::clamp(cfgSnap.customSlotIndex, 0, kMaxCustomSlots - 1)
        : std::clamp(cfgSnap.sharedSlotIndex, 0, kMaxSharedSlots - 1);

    std::vector<RandomCandidate> distinctPool;
    distinctPool.reserve(pool.size());
    for (const auto& c : pool) {
        if (c.fighterId == cfgSnap.fighterId &&
            c.category == cfgSnap.costumeCategory &&
            c.slotIdx == curSlotIdx)
        {
            continue;
        }
        distinctPool.push_back(c);
    }

    const std::vector<RandomCandidate>& rollPool = distinctPool.empty() ? pool : distinctPool;
    const bool outfitCanChange = !distinctPool.empty();

    std::random_device rd;
    std::mt19937 rng(rd() ^ static_cast<uint32_t>(GetTickCount64()));
    std::uniform_int_distribution<size_t> dist(0, rollPool.size() - 1);
    const RandomCandidate pick = rollPool[dist(rng)];

    int pickedCam = -1;
    if (cfgSnap.randomizeCameraAngle) {
        std::vector<int> allowedCams;
        const uint32_t mask = (cfgSnap.randomizeCameraMask & 0x7Fu) ? (cfgSnap.randomizeCameraMask & 0x7Fu) : 0x7Fu;
        for (int c = 0; c < kNumCameras; ++c) {
            if ((mask & (1u << c)) != 0) allowedCams.push_back(c);
        }
        // If only 1 character+outfit exists in the pool, avoid re-rolling the same camera angle too
        if (!outfitCanChange && allowedCams.size() > 1) {
            allowedCams.erase(std::remove(allowedCams.begin(), allowedCams.end(), cfgSnap.selectedCamera), allowedCams.end());
        }
        if (!allowedCams.empty()) {
            std::uniform_int_distribution<size_t> camDist(0, allowedCams.size() - 1);
            pickedCam = allowedCams[camDist(rng)];
        }
    }

    {
        std::lock_guard<std::mutex> lock(g_cfgMutex);
        g_cfg.fighterId = pick.fighterId;
        g_cfg.costumeCategory = pick.category;
        if (pick.category == static_cast<int>(CostumeCategory::Preset))          g_cfg.presetCostumeType = pick.slotIdx;
        else if (pick.category == static_cast<int>(CostumeCategory::CustomSlot)) g_cfg.customSlotIndex = pick.slotIdx;
        else                                                                      g_cfg.sharedSlotIndex = pick.slotIdx;
        if (pickedCam >= 0) g_cfg.selectedCamera = pickedCam;
    }

    g_autoCycleLastActionMs.store(GetTickCount64(), std::memory_order_relaxed);
    g_pendingProbeSlots.store(true, std::memory_order_release);
    DebugLog("[RANDOM] Rolled fighter=%d (%s) outfit=%s cam=%d from weightedPool=%zu",
        pick.fighterId, GetFighterLabelById(pick.fighterId).c_str(), pick.slotTag.c_str(), pickedCam, pool.size());

    if (showToastMsg && cfgSnap.showStatusToast) {
        std::string toast = "Random: " + GetFighterLabelById(pick.fighterId) + " - " + GetOutfitSlotFriendlyName(pick.slotTag);
        if (pickedCam >= 0) {
            toast += " | ";
            toast += GetCameraDisplayLabel(pickedCam);
        }
        PushStatusToast(toast);
    }
    if (triggerReload) {
        g_pendingRefreshCharacter.store(true, std::memory_order_release);
    }
    return true;
}

static void RollRandomCameraIfEnabled(const Config& cfgSnap) {
    if (!cfgSnap.randomizeCameraAngle) return;
    std::vector<int> allowedCams;
    const uint32_t mask = (cfgSnap.randomizeCameraMask & 0x7Fu) ? (cfgSnap.randomizeCameraMask & 0x7Fu) : 0x7Fu;
    for (int c = 0; c < kNumCameras; ++c) {
        if ((mask & (1u << c)) != 0) allowedCams.push_back(c);
    }
    if (allowedCams.empty()) return;
    std::random_device rd;
    std::mt19937 rng(rd() ^ static_cast<uint32_t>(GetTickCount64()));
    std::uniform_int_distribution<size_t> camDist(0, allowedCams.size() - 1);
    const int pickedCam = allowedCams[camDist(rng)];
    {
        std::lock_guard<std::mutex> lock(g_cfgMutex);
        g_cfg.selectedCamera = pickedCam;
    }
}

static void StepCharacterOnGameThread(int delta, bool showToast, bool rollCamIfEnabled = false) {
    if (delta == 0) return;
    Config cfgSnap;
    {
        std::lock_guard<std::mutex> lock(g_cfgMutex);
        cfgSnap = g_cfg;
    }
    if (cfgSnap.scopeMode == static_cast<int>(ScopeMode::FollowMainMenuSettings)) return;

    std::vector<FighterEntry> rosterCopy;
    {
        std::lock_guard<std::mutex> lock(g_rosterMutex);
        rosterCopy = g_roster;
    }
    if (rosterCopy.empty()) return;

    // Order matches Character dropdown: Favorites first, then Non-Favorites, each sorted by charSortMode & charSortDesc
    std::vector<const FighterEntry*> favFighters, otherFighters;
    favFighters.reserve(rosterCopy.size());
    otherFighters.reserve(rosterCopy.size());
    for (const auto& f : rosterCopy) {
        if (cfgSnap.favoriteFighters.find(f.id) != cfgSnap.favoriteFighters.end()) favFighters.push_back(&f);
        else otherFighters.push_back(&f);
    }
    auto sortFighterPtrs = [&](std::vector<const FighterEntry*>& vec) {
        const int mode = std::clamp(cfgSnap.charSortMode, 0, kIsTestBuild ? 3 : 1);
        const bool desc = cfgSnap.charSortDesc;
        auto cmpAsc = [mode](const FighterEntry* a, const FighterEntry* b) -> bool {
            if (mode == 1) {
                const bool aDlc = (a->id >= 33);
                const bool bDlc = (b->id >= 33);
                if (aDlc != bDlc) return !aDlc;
                if (aDlc) return a->id < b->id;
                return a->label < b->label;
            }
            if (mode == 2) {
                if (a->code != b->code) return a->code < b->code;
                return a->id < b->id;
            }
            if (mode == 3) {
                return a->id < b->id;
            }
            return a->label < b->label;
            };
        std::sort(vec.begin(), vec.end(), [&](const FighterEntry* a, const FighterEntry* b) {
            return desc ? cmpAsc(b, a) : cmpAsc(a, b);
            });
        };
    sortFighterPtrs(favFighters);
    sortFighterPtrs(otherFighters);

    std::vector<FighterEntry> ordered;
    ordered.reserve(rosterCopy.size());
    for (const FighterEntry* f : favFighters) ordered.push_back(*f);
    for (const FighterEntry* f : otherFighters) ordered.push_back(*f);

    int curIdx = 0;
    for (size_t i = 0; i < ordered.size(); ++i) {
        if (ordered[i].id == cfgSnap.fighterId) { curIdx = static_cast<int>(i); break; }
    }
    const int n = static_cast<int>(ordered.size());
    const int nextIdx = ((curIdx + delta) % n + n) % n;
    const FighterEntry& nextF = ordered[static_cast<size_t>(nextIdx)];

    const bool customSavesReady = g_pathACustomSavesReady.load(std::memory_order_acquire);
    PathASlotIndex idxSnap{};
    if (customSavesReady) {
        std::lock_guard<std::mutex> lock(g_pathASlotIndexMutex);
        idxSnap = g_pathASlotIndex;
    }
    std::vector<int> fCustom, fShared;
    if (customSavesReady && idxSnap.ready) {
        if (nextF.id >= 0 && nextF.id < 60) {
            for (int s = 0; s < kMaxCustomSlots; ++s) {
                if (idxSnap.customFilled[nextF.id][s]) fCustom.push_back(s);
            }
        }
        for (int s = 0; s < kMaxSharedSlots; ++s) {
            if (!idxSnap.sharedFilled[s]) continue;
            if (SharedSlotHiddenFor(idxSnap, s, nextF.id)) continue;
            fShared.push_back(s);
        }
    }

    {
        std::lock_guard<std::mutex> lock(g_cfgMutex);
        g_cfg.fighterId = nextF.id;
        auto itMem = g_cfg.charSlotMemory.find(nextF.id);
        if (itMem != g_cfg.charSlotMemory.end() && itMem->second.costumeCategory >= 0) {
            const auto& mem = itMem->second;
            if (mem.costumeCategory == static_cast<int>(CostumeCategory::CustomSlot) && !fCustom.empty()) {
                g_cfg.costumeCategory = static_cast<int>(CostumeCategory::CustomSlot);
                g_cfg.customSlotIndex = (mem.customSlotIndex >= 0 && std::find(fCustom.begin(), fCustom.end(), mem.customSlotIndex) != fCustom.end())
                    ? mem.customSlotIndex : fCustom.front();
            }
            else if (mem.costumeCategory == static_cast<int>(CostumeCategory::SharedSlot) && !fShared.empty()) {
                g_cfg.costumeCategory = static_cast<int>(CostumeCategory::SharedSlot);
                g_cfg.sharedSlotIndex = (mem.sharedSlotIndex >= 0 && std::find(fShared.begin(), fShared.end(), mem.sharedSlotIndex) != fShared.end())
                    ? mem.sharedSlotIndex : fShared.front();
            }
            else {
                g_cfg.costumeCategory = static_cast<int>(CostumeCategory::Preset);
                g_cfg.presetCostumeType = std::clamp(mem.presetCostumeType, 0, kMaxPresets - 1);
            }
        }
        else {
            g_cfg.costumeCategory = static_cast<int>(CostumeCategory::Preset);
            g_cfg.presetCostumeType = 0;
        }
    }
    if (rollCamIfEnabled) RollRandomCameraIfEnabled(cfgSnap);

    g_autoCycleLastActionMs.store(GetTickCount64(), std::memory_order_relaxed);
    g_pendingProbeSlots.store(true, std::memory_order_release);
    g_pendingRefreshCharacter.store(true, std::memory_order_release);
    RequestConfigSave();
    if (showToast && cfgSnap.showStatusToast) {
        PushStatusToast("Character: " + nextF.label);
    }
}

static void StepOutfitOnGameThread(int delta, bool showToast, bool rollCamIfEnabled = false) {
    if (delta == 0) return;
    Config cfgSnap;
    {
        std::lock_guard<std::mutex> lock(g_cfgMutex);
        cfgSnap = g_cfg;
    }
    if (cfgSnap.scopeMode == static_cast<int>(ScopeMode::FollowMainMenuSettings)) return;

    struct OutfitEntry { int cat; int idx; std::string tag; };
    std::vector<OutfitEntry> list;
    for (int p = 0; p < kMaxPresets; ++p) {
        list.push_back({ static_cast<int>(CostumeCategory::Preset), p, "P" + std::to_string(p + 1) });
    }
    const bool customSavesReady = g_pathACustomSavesReady.load(std::memory_order_acquire);
    if (customSavesReady) {
        PathASlotIndex idxSnap{};
        {
            std::lock_guard<std::mutex> lock(g_pathASlotIndexMutex);
            idxSnap = g_pathASlotIndex;
        }
        if (idxSnap.ready) {
            if (cfgSnap.fighterId >= 0 && cfgSnap.fighterId < 60) {
                for (int s = 0; s < kMaxCustomSlots; ++s) {
                    if (idxSnap.customFilled[cfgSnap.fighterId][s]) {
                        list.push_back({ static_cast<int>(CostumeCategory::CustomSlot), s, "C" + std::to_string(s + 1) });
                    }
                }
            }
            for (int s = 0; s < kMaxSharedSlots; ++s) {
                if (!idxSnap.sharedFilled[s]) continue;
                if (SharedSlotHiddenFor(idxSnap, s, cfgSnap.fighterId)) continue;
                list.push_back({ static_cast<int>(CostumeCategory::SharedSlot), s, "S" + std::to_string(s + 1) });
            }
        }
    }
    if (list.empty()) return;

    int curIdx = 0;
    const int curSlot = (cfgSnap.costumeCategory == static_cast<int>(CostumeCategory::Preset)) ? cfgSnap.presetCostumeType
        : (cfgSnap.costumeCategory == static_cast<int>(CostumeCategory::CustomSlot)) ? cfgSnap.customSlotIndex
        : cfgSnap.sharedSlotIndex;
    for (size_t i = 0; i < list.size(); ++i) {
        if (list[i].cat == cfgSnap.costumeCategory && list[i].idx == curSlot) {
            curIdx = static_cast<int>(i);
            break;
        }
    }
    const int n = static_cast<int>(list.size());
    const OutfitEntry& nextO = list[static_cast<size_t>(((curIdx + delta) % n + n) % n)];

    {
        std::lock_guard<std::mutex> lock(g_cfgMutex);
        g_cfg.costumeCategory = nextO.cat;
        auto& mem = g_cfg.charSlotMemory[g_cfg.fighterId];
        mem.costumeCategory = nextO.cat;
        if (nextO.cat == static_cast<int>(CostumeCategory::Preset)) {
            g_cfg.presetCostumeType = nextO.idx;
            mem.presetCostumeType = nextO.idx;
        }
        else if (nextO.cat == static_cast<int>(CostumeCategory::CustomSlot)) {
            g_cfg.customSlotIndex = nextO.idx;
            mem.customSlotIndex = nextO.idx;
        }
        else {
            g_cfg.sharedSlotIndex = nextO.idx;
            mem.sharedSlotIndex = nextO.idx;
        }
    }
    if (rollCamIfEnabled) RollRandomCameraIfEnabled(cfgSnap);

    g_autoCycleLastActionMs.store(GetTickCount64(), std::memory_order_relaxed);
    g_pendingRefreshCharacter.store(true, std::memory_order_release);
    RequestConfigSave();
    if (showToast && cfgSnap.showStatusToast) {
        PushStatusToast("Outfit: " + GetOutfitSlotFriendlyName(nextO.tag));
    }
}

static void TickAutoCycleOnGameThread() {
    const uint64_t now = GetTickCount64();
    const bool onTitle = g_onTitleScreen.load(std::memory_order_acquire);
    const bool overlayOpen = g_menuOpen.load(std::memory_order_acquire) ||
        g_firstTimeSetupOpen.load(std::memory_order_acquire);
    const bool busy = IsControlsLocked() ||
        g_asyncReload.active ||
        g_charLoadInFlight ||
        (g_cam00FixStage != Cam00FixStage::Idle) ||
        (g_lightingSettleUntilMs != 0 && now < g_lightingSettleUntilMs) ||
        !g_rosterScanned ||
        !g_pathACustomSavesReady.load(std::memory_order_acquire);
    if (!onTitle || overlayOpen || busy) {
        g_autoCycleLastActionMs.store(now, std::memory_order_relaxed);
        return;
    }

    Config cfgSnap;
    {
        std::lock_guard<std::mutex> lock(g_cfgMutex);
        cfgSnap = g_cfg;
    }
    if (!cfgSnap.autoCycleEnabled ||
        cfgSnap.scopeMode != static_cast<int>(ScopeMode::StartScreenOnly))
    {
        g_autoCycleLastActionMs.store(now, std::memory_order_relaxed);
        return;
    }

    const uint64_t lastMs = g_autoCycleLastActionMs.load(std::memory_order_relaxed);
    if (lastMs == 0) {
        g_autoCycleLastActionMs.store(now, std::memory_order_relaxed);
        return;
    }
    const uint64_t intervalMs = static_cast<uint64_t>(std::clamp(cfgSnap.autoCycleIntervalMin, 0.5f, 30.0f) * 60000.0f);
    if (now - lastMs < intervalMs) return;

    g_autoCycleLastActionMs.store(now, std::memory_order_relaxed);
    if (cfgSnap.autoCycleMode == 1) {
        StepOutfitOnGameThread(+1, cfgSnap.showStatusToast, /*rollCamIfEnabled=*/true);
    }
    else if (cfgSnap.autoCycleMode == 2) {
        StepCharacterOnGameThread(+1, cfgSnap.showStatusToast, /*rollCamIfEnabled=*/true);
    }
    else {
        RollRandomTitleCharacterOnGameThread(/*triggerReload=*/true, /*showToastMsg=*/cfgSnap.showStatusToast);
    }
}

// ------------------------- UE5 UTexture2D Hover Preview Loader (Game Thread) -------------------------
static std::mutex        g_ueTexReqMutex;
static std::atomic<bool> g_ueTexReqPending{ false };
static std::string       g_ueTexReqPath;
static std::string       g_ueTexLoadedPath;
static SDK::UObject* g_ueTexLoadedObj = nullptr;
static uint32_t          g_ueTexLoadedW = 0;
static uint32_t          g_ueTexLoadedH = 0;
static uint64_t          g_ueTexLoadedMs = 0;
static bool              g_ueTexLoadedFailed = false;
static SDK::UFunction* g_fnTexGetSizeX = nullptr;
static SDK::UFunction* g_fnTexGetSizeY = nullptr;

static void TickUeTexturePreviewLoaderOnGameThread() {
    if (!g_ueTexReqPending.load(std::memory_order_acquire)) return;
    std::string reqPath;
    {
        std::lock_guard<std::mutex> lock(g_ueTexReqMutex);
        if (g_ueTexReqPath.empty()) {
            g_ueTexReqPending.store(false, std::memory_order_release);
            return;
        }
        reqPath = g_ueTexReqPath;
        g_ueTexReqPath.clear();
        g_ueTexReqPending.store(false, std::memory_order_release);
    }

    SDK::UObject* obj = LoadAssetByPath(Utf8ToWide(reqPath));
    if (!obj) {
        DebugLog("[UE_THUMB] LoadAssetByPath returned null for: %s", reqPath.c_str());
    }
    uint32_t texW = 0, texH = 0;
    if (obj && IsLiveObject(obj)) {
        if ((!g_fnTexGetSizeX || !g_fnTexGetSizeY) && SDK::UObject::GObjects) {
            const int32_t total = SDK::UObject::GObjects->Num();
            for (int32_t i = 0; i < total && (!g_fnTexGetSizeX || !g_fnTexGetSizeY); ++i) {
                SDK::UObject* o = SDK::UObject::GObjects->GetByIndex(i);
                if (!IsLiveObject(o)) continue;
                if (!g_fnTexGetSizeX && ObjNameEquals(o, "Blueprint_GetSizeX")) g_fnTexGetSizeX = static_cast<SDK::UFunction*>(o);
                else if (!g_fnTexGetSizeY && ObjNameEquals(o, "Blueprint_GetSizeY")) g_fnTexGetSizeY = static_cast<SDK::UFunction*>(o);
            }
        }
        if (g_fnTexGetSizeX && g_fnTexGetSizeY) {
            struct { int32_t ReturnValue; uint8_t Pad[0x10]{}; } px{}, py{};
            InvokeRawPE(obj, g_fnTexGetSizeX, &px);
            InvokeRawPE(obj, g_fnTexGetSizeY, &py);
            if (px.ReturnValue >= 32 && px.ReturnValue <= 4096 && py.ReturnValue >= 32 && py.ReturnValue <= 4096) {
                texW = static_cast<uint32_t>(px.ReturnValue);
                texH = static_cast<uint32_t>(py.ReturnValue);
            }
        }
    }

    {
        std::lock_guard<std::mutex> lock(g_ueTexReqMutex);
        g_ueTexLoadedPath = reqPath;
        g_ueTexLoadedObj = obj;
        g_ueTexLoadedW = texW;
        g_ueTexLoadedH = texH;
        g_ueTexLoadedMs = GetTickCount64();
        g_ueTexLoadedFailed = (obj == nullptr);
    }
}

static void UpdateControlsLockStateOnGameThread() {
    const ULONGLONG now = GetTickCount64();
    if (g_bootLockFirstTickMs == 0) {
        g_bootLockFirstTickMs = now;
    }

    // 1. Boot readiness lock: wait until roster & Path A custom saves finish loading (15s safety timeout)
    const bool dataReady = g_rosterScanned && g_pathACustomSavesReady.load(std::memory_order_acquire);
    const bool bootTimedOut = (now - g_bootLockFirstTickMs) >= 15000ull;
    g_controlsLockedBoot.store(!(dataReady || bootTimedOut), std::memory_order_release);

    // 2. Title Screen model/lighting swap lock: ONLY active on Title Screen (never locks Main Menu / Options / Practice)
    const bool onTitle = g_onTitleScreen.load(std::memory_order_acquire);
    if (!onTitle) {
        g_swapLockStartMs = 0;
        g_controlsLockedSwap.store(false, std::memory_order_release);
        return;
    }

    SDK::UObject* soloActor = g_soloCharBpActor.Resolve();
    if (!soloActor) soloActor = g_soloCharLoadActor.Resolve();
    const bool soloLoaded = soloActor ? CallSoloIsLoaded(soloActor) : false;
    const bool swapBusy =
        !soloLoaded ||
        g_charLoadInFlight ||
        g_asyncReload.active ||
        g_swapHideActive ||
        (g_outfitFadeStage == OutfitSwapFadeStage::FadeToBlack) ||
        (g_outfitFadeStage == OutfitSwapFadeStage::HoldBlack) ||
        g_pendingRefreshCharacter.load(std::memory_order_acquire) ||
        g_pendingRollRandom.load(std::memory_order_acquire) ||
        (g_pendingStepChar.load(std::memory_order_acquire) != 0) ||
        (g_pendingStepOutfit.load(std::memory_order_acquire) != 0) ||
        (g_cam00FixStage != Cam00FixStage::Idle) ||
        (g_lightingSettleUntilMs != 0 && now < g_lightingSettleUntilMs);

    if (swapBusy) {
        if (g_swapLockStartMs == 0) g_swapLockStartMs = now;
        const bool swapTimedOut = (now - g_swapLockStartMs) >= 12000ull;
        g_controlsLockedSwap.store(!swapTimedOut, std::memory_order_release);
    }
    else {
        g_swapLockStartMs = 0;
        g_controlsLockedSwap.store(false, std::memory_order_release);
    }
}

static void ProcessDeferredGameThreadActions() {
    {
        const bool onTitle = g_onTitleScreen.load(std::memory_order_acquire);
        TickPathACustomizeSaveLoader(true, onTitle);
    }

    TickUeTexturePreviewLoaderOnGameThread();

    if (!g_rosterScanned) {
        DiscoverFightersOnGameThread();
        g_pendingProbeSlots.store(true, std::memory_order_release);
    }

    // One-shot Randomize on Boot once roster (and Path A custom saves, if enabled) are ready
    if (!g_bootRandomRolled && g_rosterScanned) {
        bool wantRand = false, needSaves = false;
        {
            std::lock_guard<std::mutex> lock(g_cfgMutex);
            wantRand = g_cfg.randomizeOnBoot && (g_cfg.scopeMode == static_cast<int>(ScopeMode::StartScreenOnly));
            needSaves = g_cfg.randomizeIncludeCustom || g_cfg.randomizeIncludeShared;
        }
        if (!wantRand) {
            g_bootRandomRolled = true;
        }
        else if (!needSaves || g_pathACustomSavesReady.load(std::memory_order_acquire)) {
            g_bootRandomRolled = true;
            if (RollRandomTitleCharacterOnGameThread(/*triggerReload=*/g_onTitleScreen.load(std::memory_order_acquire), /*showToastMsg=*/false)) {
                // If SetupData already started loading the previous fighter, trigger a clean reload once on Title Screen
                if (g_onTitleScreen.load(std::memory_order_acquire)) {
                    g_pendingRefreshCharacter.store(true, std::memory_order_release);
                }
            }
        }
    }

    if (g_pendingRollRandom.exchange(false, std::memory_order_acq_rel)) {
        RollRandomTitleCharacterOnGameThread(/*triggerReload=*/true, /*showToastMsg=*/true);
    }

    if (const int stepC = g_pendingStepChar.exchange(0, std::memory_order_acq_rel); stepC != 0) {
        StepCharacterOnGameThread(stepC, /*showToast=*/true);
    }

    if (const int stepO = g_pendingStepOutfit.exchange(0, std::memory_order_acq_rel); stepO != 0) {
        StepOutfitOnGameThread(stepO, /*showToast=*/true);
    }

    TickAutoCycleOnGameThread();
    UpdateEffectiveTitleInputBlock();

    if (g_pendingApplyHideTitleUI.exchange(false, std::memory_order_acq_rel)) {
        if (g_onTitleScreen.load(std::memory_order_acquire)) {
            ApplyTitleUIVisibilityOnGameThread(g_hideTitleUIFast.load(std::memory_order_acquire));
        }
    }

    {
        int32_t targetFighter = -1;
        {
            std::lock_guard<std::mutex> lock(g_cfgMutex);
            targetFighter = g_cfg.fighterId;
        }
        int32_t probedFighter = -1;
        {
            std::lock_guard<std::mutex> lock(g_slotsMutex);
            probedFighter = g_probedSlots.probed ? g_probedSlots.fighterId : -1;
        }
        if (g_pendingProbeSlots.exchange(false, std::memory_order_acq_rel) || probedFighter != targetFighter) {
            ProbeFighterSlotsOnGameThread(targetFighter);
        }
    }

    if (g_pendingRefreshCharacter.exchange(false, std::memory_order_acq_rel)) {
        Config cfgSnap;
        {
            std::lock_guard<std::mutex> lock(g_cfgMutex);
            cfgSnap = g_cfg;
        }
        SnapshotBootVanillaCharacterIfNeeded();
        int32_t fId = 0, slot = -1, cType = 0;
        std::string ovPath;
        bool shouldOverride = false;
        ComputeEffectiveTargetLoad(cfgSnap, fId, slot, cType, ovPath, shouldOverride);
        if (shouldOverride && g_onTitleScreen.load(std::memory_order_acquire)) {
            g_overrodeCharacterOnTitle = true;
            if (!g_asyncReload.active && g_loadedTitleFighterId >= 0 &&
                IsSameCharacterAndCostume(g_loadedTitleFighterId, g_loadedTitleSlot, g_loadedTitleCostumeType, fId, slot, cType))
            {
                DebugLog("[SEAMLESS] Refresh skipped: fighter=%d slot=%d type=%d already loaded on screen!",
                    fId, slot, cType);
                if (cfgSnap.selectedCamera != g_lastActiveSeqNo.load(std::memory_order_relaxed)) {
                    TriggerSequenceCameraChange(cfgSnap.selectedCamera, false);
                }
            }
            else {
                TriggerCharacterReloadOnGameThread(fId, slot, cType, ovPath, cfgSnap.selectedCamera);
            }
        }
        else if (!shouldOverride && g_onTitleScreen.load(std::memory_order_acquire)) {
            if (g_overrodeCharacterOnTitle &&
                cfgSnap.scopeMode == static_cast<int>(ScopeMode::FollowMainMenuSettings))
            {
                const MainMenuDisplayInfo mm = GetMainMenuDisplayInfoCopy();
                if (mm.known && !mm.usesCustom) {
                    RestoreVanillaCharacterIfOverridden(cfgSnap, "SyncToDefault");
                }
            }
            else if (cfgSnap.selectedCamera != 0 &&
                cfgSnap.selectedCamera != g_lastActiveSeqNo.load(std::memory_order_relaxed))
            {
                DebugLog("[CAM] Vanilla Default boot with Sync ON -> applying saved Camera %02d", cfgSnap.selectedCamera);
                TriggerSequenceCameraChange(cfgSnap.selectedCamera, false);
            }
        }
    }

    // Complete coalesced async Unload -> Wait(IsUnLoaded) -> Reload
    if (g_asyncReload.active) {
        SDK::UObject* soloActor = g_soloCharBpActor.Resolve();
        if (!soloActor) soloActor = g_soloCharLoadActor.Resolve();
        const bool isLoaded = soloActor ? CallSoloIsLoaded(soloActor) : false;
        const bool isUnLoaded = soloActor ? CallSoloIsUnLoaded(soloActor) : true;
        const ULONGLONG now = GetTickCount64();
        const bool lightingBusy = (g_cam00FixStage != Cam00FixStage::Idle) ||
            (g_lightingSettleUntilMs != 0 && now < g_lightingSettleUntilMs);
        ++g_asyncReload.waitTicks;
        if (!g_asyncReload.unloadSent) {
            const bool waitingFadeOut = (g_outfitFadeStage == OutfitSwapFadeStage::FadeToBlack);
            if (isLoaded && g_fnReqCharUnload) {
                if ((!lightingBusy && !waitingFadeOut) || g_asyncReload.waitTicks >= 480) {
                    g_charLoadInFlight = false;
                    SyncCharacterExtraItemsOnGameThread("Unload", false);
                    g_asyncReload.unloadSent = true;
                    g_asyncReload.waitTicks = 0;
                    g_syntheticReloadInProgress = true;
                    InvokeRawPE(soloActor, g_fnReqCharUnload, nullptr);
                    g_syntheticReloadInProgress = false;
                    DebugLog("[RELOAD] In-flight load + lighting settled -> called RequestCharacterUnload() before coalesced fighter=%d slot=%d type=%d",
                        g_asyncReload.fighterId, g_asyncReload.customizeSlot, g_asyncReload.costumeType);
                }
            }
            else if (!soloActor ||
                (!g_charLoadInFlight && !lightingBusy && !waitingFadeOut && isUnLoaded) ||
                g_asyncReload.waitTicks >= 480 ||
                (g_charLoadInFlight && (now - g_charLoadInFlightStartMs > 12000ull)))
            {
                g_charLoadInFlight = false;
                PendingAsyncReload job = g_asyncReload;
                g_asyncReload.active = false;
                g_asyncReload.unloadSent = false;
                DebugLog("[RELOAD] In-flight load settled after %d ticks (isLoaded=%d isUnLoaded=%d) -> executing coalesced reload",
                    job.waitTicks, isLoaded ? 1 : 0, isUnLoaded ? 1 : 0);
                ExecuteCharacterReloadNow(job.fighterId, job.customizeSlot, job.costumeType, job.overridePath, job.targetCam);
            }
        }
        else if (!soloActor || isUnLoaded || g_asyncReload.waitTicks >= 180) {
            g_charLoadInFlight = false;
            PendingAsyncReload job = g_asyncReload;
            g_asyncReload.active = false;
            g_asyncReload.unloadSent = false;
            DebugLog("[RELOAD] Async unload ready after %d ticks (isLoaded=%d isUnLoaded=%d) -> executing reload",
                job.waitTicks, isLoaded ? 1 : 0, isUnLoaded ? 1 : 0);
            ExecuteCharacterReloadNow(job.fighterId, job.customizeSlot, job.costumeType, job.overridePath, job.targetCam);
        }
    }

    if (!g_asyncReload.active) {
        SDK::UObject* soloActor = g_soloCharBpActor.Resolve();
        if (!soloActor) soloActor = g_soloCharLoadActor.Resolve();
        const bool curLoaded = (soloActor && CallSoloIsLoaded(soloActor));
        if (curLoaded) {
            g_charLoadInFlight = false;
        }
        if (curLoaded && (g_pendingPropDiag || (!g_prevSoloIsLoaded && g_onTitleScreen.load(std::memory_order_acquire)))) {
            g_pendingPropDiag = false;
            SyncCharacterExtraItemsOnGameThread("Loaded", true);
        }
        g_prevSoloIsLoaded = curLoaded;
    }

    if (g_swapHideActive) {
        if (!g_onTitleScreen.load(std::memory_order_acquire)) {
            RevealSwapHiddenTitleCharActors("LeftTitle");
            ResetOutfitSwapFade(true);
        }
        else {
            const ULONGLONG now = GetTickCount64();
            if (now >= g_swapHideDeadlineMs) {
                RevealSwapHiddenTitleCharActors("Deadline");
                ResetOutfitSwapFade(true);
            }
            else if (!g_asyncReload.active) {
                SDK::UObject* soloActor = g_soloCharBpActor.Resolve();
                if (!soloActor) soloActor = g_soloCharLoadActor.Resolve();
                const bool curLoaded = (soloActor && CallSoloIsLoaded(soloActor));
                if (curLoaded) {
                    if (g_swapHideRevealMs == 0) {
                        HideLiveTitleCharActorsForSwap();
                        g_swapHidePostTicks = 0;
                        g_swapHideRevealMs = now + 70ull;
                    }
                    else {
                        ++g_swapHidePostTicks;
                        const bool fadeReady = !g_swapHideIsOutfitSwap || (g_outfitFadeStage != OutfitSwapFadeStage::FadeToBlack);
                        if (fadeReady && g_swapHidePostTicks >= 3 && now >= g_swapHideRevealMs) {
                            const bool startOutfitFadeIn = g_swapHideIsOutfitSwap;
                            RevealSwapHiddenTitleCharActors("Settled");
                            if (startOutfitFadeIn) {
                                g_outfitFadeStage = OutfitSwapFadeStage::FadeIn;
                                g_outfitFadeStartMs = now;
                            }
                        }
                    }
                }
            }
        }
    }

    if (g_pendingApplyCamera.exchange(false, std::memory_order_acq_rel)) {
        Config cfgSnap;
        {
            std::lock_guard<std::mutex> lock(g_cfgMutex);
            cfgSnap = g_cfg;
        }
        if (g_onTitleScreen.load(std::memory_order_acquire)) {
            TriggerSequenceCameraChange(cfgSnap.selectedCamera, false);
        }
    }

    // Drive instant Camera 00 lighting refresh: WaitCharLoaded -> WaitSettle (150 ms) -> direct SequenceSelect::Apply(0) + ReplaceLight()
    // Zero visible swing to Camera 01 and back!
    if (g_cam00FixStage != Cam00FixStage::Idle) {
        if (!g_onTitleScreen.load(std::memory_order_acquire)) {
            g_cam00FixStage = Cam00FixStage::Idle;
            g_cam00FixTargetMs = 0;
        }
        else {
            const ULONGLONG now = GetTickCount64();
            if (g_cam00FixStage == Cam00FixStage::WaitCharLoaded) {
                SDK::UObject* soloActor = g_soloCharBpActor.Resolve();
                if (!soloActor) soloActor = g_soloCharLoadActor.Resolve();
                const bool loaded = soloActor ? CallSoloIsLoaded(soloActor) : false;
                if (loaded || now >= g_cam00FixTargetMs) {
                    g_cam00FixStage = Cam00FixStage::WaitSettle;
                    g_cam00FixTargetMs = now + 150ull;
                    DebugLog("[CAM] Cam %02d refresh: SoloCharacter IsLoaded=%d -> settling 150 ms before instant Apply(%d)",
                        g_camFixTargetSeqNo, loaded ? 1 : 0, g_camFixTargetSeqNo);
                }
            }
            else if (g_cam00FixStage == Cam00FixStage::WaitSettle && now >= g_cam00FixTargetMs) {
                const int targetSeq = g_camFixTargetSeqNo;
                g_cam00FixStage = Cam00FixStage::Idle;
                g_cam00FixTargetMs = 0;
                if (auto* ss = g_seqSelectActor.Resolve()) {
                    StopStaleOtherFighterSequences();
                    const int prevSeq = g_lastActiveSeqNo.load(std::memory_order_relaxed);
                    bool usedSetSeq = false;
                    bool applied = false;
                    // Never call BOTH BP_SequenceControl::SetSequenceNo() AND SequenceSelect::Apply() on the same tick:
                    // SetSequenceNo already invokes Apply() internally, and a back-to-back Apply() corrupts SequenceSelect's
                    // light/PPV blend state. Always prefer SetSequenceNo(targetSeq, true) so both BP_CameraControl's active
                    // camera target and SequenceSelect's lighting/PPVs are synced to targetSeq (only fall back to Apply if unavailable).
                    if (auto* sc = g_seqControlActor.Resolve()) {
                        if (SDK::UFunction* fnSetSeq = FindFunctionOnStruct(sc->Class, "SetSequenceNo")) {
                            struct { int32_t SequenceNo; bool bForce; uint8_t Pad[3]; } p{ targetSeq, true, {} };
                            g_syntheticReloadInProgress = true;
                            InvokeRawPE(sc, fnSetSeq, &p);
                            g_syntheticReloadInProgress = false;
                            usedSetSeq = true;
                        }
                    }
                    if (!usedSetSeq) {
                        if (SDK::UFunction* fnApply = FindFunctionOnStruct(ss->Class, "Apply")) {
                            struct { int32_t UseSequenceNo; } p0{ targetSeq };
                            g_syntheticReloadInProgress = true;
                            InvokeRawPE(ss, fnApply, &p0);
                            g_syntheticReloadInProgress = false;
                            applied = true;
                        }
                    }
                    if (SDK::UFunction* fnReplace = FindFunctionOnStruct(ss->Class, "ReplaceLight")) {
                        g_syntheticReloadInProgress = true;
                        InvokeRawPE(ss, fnReplace, nullptr);
                        g_syntheticReloadInProgress = false;
                    }
                    if (targetSeq == 0) {
                        ArmDualCam00TitleFix();
                        RefreshActiveCam00Variant();
                    }
                    g_lastActiveSeqNo.store(targetSeq, std::memory_order_relaxed);
                    g_lightingSettleUntilMs = GetTickCount64() + 1000ull;
                    g_capturedLightsSeqNo = -999;
                    g_capturedPPVsSeqNo = -999;
                    g_hasLastCamWrite = false;
                    DebugLog("[CAM] Instant Cam %02d lighting refresh: called %s(%d) + ReplaceLight() (prevSeq=%d)",
                        targetSeq, usedSetSeq ? "BP_SequenceControl::SetSequenceNo" : (applied ? "SequenceSelect::Apply" : "none"),
                        targetSeq, prevSeq);
                    DumpTitleLightingState("PostApply");
                }
            }
        }
    }

    if (g_dualTitleFixUntilMs != 0) {
        if (FixDualCam00TitleConflict() || GetTickCount64() >= g_dualTitleFixUntilMs) {
            g_dualTitleFixUntilMs = 0;
            if (g_onTitleScreen.load(std::memory_order_acquire)) {
                RefreshActiveCam00Variant();
            }
        }
    }

    PollMainMenuCharacterSwitch();
    UpdateControlsLockStateOnGameThread();
}

// ------------------------- Shared ProcessEvent Callback -------------------------

static thread_local bool t_inCallback = false;

static bool OnCustomStartScreenProcessEventInner(SDK::UObject* obj, SDK::UFunction* func, void* params, ProcessEventFn origPE) {
    if (!IsLikelyValidUObjectPtr(obj) || !IsLikelyValidUObjectPtr(func)) return false;

    ResolveRuntimeRefsOnce();

    // Service hover preview texture loads on ANY screen (Title, Main Menu, Character Customization, Practice, Matches)
    // via a cheap single atomic check so portraits/presets never stall when BP_SequenceControl is unloaded.
    if (g_ueTexReqPending.load(std::memory_order_acquire)) {
        TickUeTexturePreviewLoaderOnGameThread();
    }

    // Event-driven save-folder watcher trigger: runs ONLY after Tekken 8 writes a save file (0% idle polling).
    if (g_pendingSaveWatcherRefresh.exchange(false, std::memory_order_acq_rel)) {
        RefreshCustomizeSlotsIfChanged(false, false, "SaveWatcher");
        if (IsGameMainSaveOwnerTablePopulated()) {
            int32_t optFid = -1, optType = -1, optSlot = -1;
            uint8_t optFlags = 0;
            if (ReadLiveMainMenuOptions(optFid, optType, optSlot, optFlags)) {
                const bool usesCustom = ((optFlags & 0x01) != 0 && optFid >= 0);
                ApplyMainMenuDisplayInfo(usesCustom, optFid, optSlot, optType, "SaveWatcherOptions", g_bootVanillaFighterId.load(std::memory_order_acquire));
            }
        }
    }

    // 0. While a Title Screen character/outfit swap is settling, immediately hide any newly spawned
    //    PolarisCharacterActor on its first ProcessEvent so it never flashes 1-2 frames of A-pose.
    if (g_swapHideActive && !g_syntheticReloadInProgress && g_clsPolarisCharActor &&
        IsObjectA(obj, g_clsPolarisCharActor) && !obj->IsDefaultObject())
    {
        TrackAndHideSwapCharActor(obj);
    }

    // 1. UPolarisUMGTitle — Track Title Screen + Prevent Idle Timeout (Opening/Intro Movie)
    if (g_clsTitleWidget && IsObjectA(obj, g_clsTitleWidget)) {
        g_titleWidget.Set(obj);

        if (ObjNameEquals(func, "OnPlayAnimIn")) {
            g_sceneTransMode = SceneTransitionMode::None;
            ResetOutfitSwapFade(false);
            g_onTitleScreen.store(true, std::memory_order_release);
            g_inMainMenu.store(false, std::memory_order_release);
            g_hasEnteredMainMenuEver.store(false, std::memory_order_release);
            g_transitioningToMainMenu.store(false, std::memory_order_release);
            g_pendingFirstMainMenuCamBypass.store(false, std::memory_order_release);
            g_swapLockStartMs = GetTickCount64();
            g_controlsLockedSwap.store(true, std::memory_order_release);
            DebugLog("[TITLE] UPolarisUMGTitle::OnPlayAnimIn -> Title Screen ACTIVE");
            if (!g_firstTimeSetupOpen.load(std::memory_order_acquire) &&
                !g_overlayAutoShowConsumed.exchange(true, std::memory_order_acq_rel))
            {
                if (GetOverlayStateCopy().showOnLaunch) {
                    g_menuOpen.store(true, std::memory_order_release);
                }
            }
            RefreshSceneActorCaches();
            SnapshotBootVanillaCharacterIfNeeded();
            if (g_lastActiveSeqNo.load(std::memory_order_relaxed) < 0) {
                int32_t curSeq = 0;
                if (auto* sc = g_seqControlActor.Resolve()) {
                    ReadProp<int32_t>(sc, "SequenceNo", curSeq);
                }
                g_lastActiveSeqNo.store(curSeq, std::memory_order_relaxed);
            }
            RefreshActiveCam00Variant();

            bool alreadyLoadedAtBoot = false;
            Config cfgSnap;
            {
                std::lock_guard<std::mutex> lock(g_cfgMutex);
                cfgSnap = g_cfg;
            }
            if (g_bootEarlyApplied) {
                g_bootEarlyApplied = false;
                int32_t tFighter = 0, tSlot = -1, tType = 0;
                std::string tOv;
                bool shouldOverride = false;
                ComputeEffectiveTargetLoad(cfgSnap, tFighter, tSlot, tType, tOv, shouldOverride, /*allowPendingCustomSaves=*/true);
                const bool customOk = (tType != 50) || g_bootCustomSlotUsedReady.load(std::memory_order_acquire) || !g_pathACustomSavesReady.load(std::memory_order_acquire);
                if (shouldOverride && customOk &&
                    tFighter == g_loadedTitleFighterId && tSlot == g_loadedTitleSlot && tType == g_loadedTitleCostumeType)
                {
                    alreadyLoadedAtBoot = true;
                    DebugLog("[BOOT_EARLY] OnPlayAnimIn: fighter=%d slot=%d type=%d already loaded at boot -> instant display!",
                        tFighter, tSlot, tType);
                    if (cfgSnap.selectedCamera != 0) {
                        g_pendingApplyCamera.store(true, std::memory_order_release);
                    }
                    else {
                        g_cam00FixStage = Cam00FixStage::WaitCharLoaded;
                        g_camFixTargetSeqNo = 0;
                        g_cam00FixTargetMs = GetTickCount64() + 5000ull;
                    }
                }
            }
            if (!alreadyLoadedAtBoot) {
                g_pendingRefreshCharacter.store(true, std::memory_order_release);
            }
            if (cfgSnap.hideTitleUI) {
                g_pendingApplyHideTitleUI.store(true, std::memory_order_release);
                if (cfgSnap.showStatusToast) {
                    PushStatusToast("Title Screen UI Hidden - Press [" + KeyBindToString(cfgSnap.toggleHideUIBind) + "] to restore");
                }
            }
        }
        else if (ObjNameEquals(func, "OnPlayAnimDecideOut")) {
            ResetOutfitSwapFade(true);
            g_onTitleScreen.store(false, std::memory_order_release);
            g_hasEnteredMainMenuEver.store(true, std::memory_order_release);
            g_transitioningToMainMenu.store(true, std::memory_order_release);
            g_lightingSettleUntilMs = 0;
            g_swapLockStartMs = 0;
            g_controlsLockedSwap.store(false, std::memory_order_release);
            g_overrideNativeCostumeType.store(-1, std::memory_order_release);
            g_overrideNativeCustomizeSlot.store(kNoSlotOverride, std::memory_order_release);
            DebugLog("[TITLE] UPolarisUMGTitle::OnPlayAnimDecideOut -> Player pressed Start! (keeping Title Screen character through Connecting to servers...)");

            Config cfgSnap;
            {
                std::lock_guard<std::mutex> lock(g_cfgMutex);
                cfgSnap = g_cfg;
            }
            const int selCam = std::clamp(cfgSnap.selectedCamera, 0, kNumCameras - 1);
            const int cam00Var = (selCam == 0) ? g_activeCam00Variant.load(std::memory_order_acquire) : 0;
            const CameraLightingProfile activeProf = GetCameraProfileCopy(
                cfgSnap, GetActiveProfileFighterId(cfgSnap), GetActiveOutfitSlotTag(cfgSnap), selCam, cam00Var);

            const bool hasCustomProfile = (g_sceneOverridesApplied && !IsDefaultCameraProfile(activeProf));
            if (hasCustomProfile) {
                g_sceneTransProfile = activeProf;
                g_sceneHoldMainMenuStartMs = 0;
                // Hold custom camera & lighting steady during "Connecting to servers..." for all cameras (00..06)
                // until Tekken 8 actually starts gliding into Main Menu Favorites.
                g_sceneTransMode = SceneTransitionMode::Hold;
                DebugLog("[SCENE] OnPlayAnimDecideOut (Cam %02d): holding custom sliders through Connecting until Main Menu camera glide", selCam);
            }
            else {
                RestoreLightingAndSceneBaselines();
            }

            // When leaving Title Screen from a non-00 camera (01..06) OR from Camera 00 with custom sliders,
            // arm the first-Main-Menu camera bypass and pre-sync BP_SequenceControl (TabLatest=1,
            // bFromTitleSequence=false, SequenceNoMergePrev=selCam) so Tekken 8 skips the menu_demo_decide
            // vanilla Camera 00 cut and glides directly into Main Menu Favorites (01).
            // Untouched vanilla Camera 00 leaves this false so vanilla Title -> Main Menu animation plays untouched.
            if (selCam != 0 || hasCustomProfile) {
                g_pendingFirstMainMenuCamBypass.store(true, std::memory_order_release);
                if (auto* sc = g_seqControlActor.Resolve()) {
                    int32_t prevTab = -1;
                    ReadProp<int32_t>(sc, "TabLatest", prevTab);
                    const int32_t mergePrev = (selCam != 0) ? selCam : 2;
                    if constexpr (kEnableLogging) {
                        bool wasFromTitle = false;
                        int32_t curSeq = -1, prevMerge = -1;
                        ReadProp<bool>(sc, "bFromTitleSequence", wasFromTitle);
                        ReadProp<int32_t>(sc, "SequenceNo", curSeq);
                        ReadProp<int32_t>(sc, "SequenceNoMergePrev", prevMerge);
                        DebugLog("[SEQ] OnPlayAnimDecideOut: armed MainMenu Cam00 bypass (bFromTitle=%d->0, seq=%d, merge=%d->%d, TabLatest=%d->%d, customProf=%d)",
                            wasFromTitle ? 1 : 0, curSeq, prevMerge, mergePrev, prevTab, (prevTab == 0 ? 1 : prevTab), hasCustomProfile ? 1 : 0);
                    }
                    WriteProp<bool>(sc, "bFromTitleSequence", false);
                    WriteProp<int32_t>(sc, "SequenceNoMergePrev", mergePrev);
                    if (prevTab == 0) {
                        WriteProp<int32_t>(sc, "TabLatest", 1);
                    }
                }
            }
            else {
                g_pendingFirstMainMenuCamBypass.store(false, std::memory_order_release);
            }
        }
        else if (ObjNameEquals(func, "OnPlayAnimTimeOut")) {
            ResetOutfitSwapFade(true);
            g_onTitleScreen.store(false, std::memory_order_release);
            g_transitioningToMainMenu.store(false, std::memory_order_release);
            g_pendingFirstMainMenuCamBypass.store(false, std::memory_order_release);
            g_lightingSettleUntilMs = 0;
            g_swapLockStartMs = 0;
            g_controlsLockedSwap.store(false, std::memory_order_release);
            RestoreLightingAndSceneBaselines();
            g_capturedLights.clear();
            g_capturedPPVs.clear();
            g_capturedLightsSeqNo = -999;
            g_capturedPPVsSeqNo = -999;
            g_smokeActorsScanned = false;
            g_hasApertureBaseline = false;
            g_hasSkyLightBaseline = false;
            g_hasLastCamWrite = false;
            g_activeSubLevelFighterId = -1;
            g_lastActiveSeqNo.store(-1, std::memory_order_relaxed);
            g_activeCam00Variant.store(0, std::memory_order_release);
            g_activeCam00HasVariants.store(false, std::memory_order_release);
            g_charLoadInFlight = false;
            DebugLog("[IDLE] UPolarisUMGTitle::OnPlayAnimTimeOut -> leaving Title Screen for opening/intro movie (reset scene caches)");
        }
        return false;
    }

    // 2. UPolarisUMGMainMenu — Track Main Menu state
    if (g_clsMainMenuWidget && IsObjectA(obj, g_clsMainMenuWidget)) {
        if (ObjNameEquals(func, "OnPlayInAnimation") || ObjNameEquals(func, "OnInitMenus")) {
            ResetOutfitSwapFade(true);
            if (g_onTitleScreen.exchange(false, std::memory_order_acq_rel)) {
                RestoreLightingAndSceneBaselines();
            }
            // Note: do NOT end Hold here — on Camera 00, OnInitMenus fires ~1s before Tekken 8 starts gliding
            // the camera to Main Menu Favorites. FadeOut is triggered on the exact frame the glide begins
            // (OnMenuInOutDelegate_Event / SetSequenceNo(1+) / SetCameratarget).
            g_lightingSettleUntilMs = 0;
            g_swapLockStartMs = 0;
            g_controlsLockedSwap.store(false, std::memory_order_release);
            g_hasEnteredMainMenuEver.store(true, std::memory_order_release);
            g_overrideNativeCostumeType.store(-1, std::memory_order_release);
            g_overrideNativeCustomizeSlot.store(kNoSlotOverride, std::memory_order_release);
            g_transitioningToMainMenu.store(false, std::memory_order_release);
            g_inMainMenu.store(true, std::memory_order_release);
            DebugLog("[MAINMENU] %s -> Main Menu ACTIVE", GetObjNameSafe(func).c_str());
            if (ObjNameEquals(func, "OnInitMenus")) {
                RefreshCustomizeSlotsIfChanged(false, false, "OnInitMenus");
            }

            // In Title Screen Only mode, if Main Menu Display is set to Default (flags & 1 == 0), Tekken 8 won't
            // trigger OnChangedFighter itself — restore the vanilla Default DLC character cleanly now on Main Menu entry.
            // If a custom Main Menu Display character IS set (flags & 1 != 0), Tekken 8 transitions directly to it with zero flash!
            if (ObjNameEquals(func, "OnInitMenus") && g_overrodeCharacterOnTitle) {
                bool mainMenuUsesCustomDisplay = false;
                if (g_pathA.optSystemPtrAddr && IsReadableMemory(reinterpret_cast<const void*>(g_pathA.optSystemPtrAddr), 8)) {
                    const uint8_t* optSys = *reinterpret_cast<const uint8_t* const*>(g_pathA.optSystemPtrAddr);
                    if (optSys && IsReadableMemory(optSys + g_pathA.optDisplayOff, 8)) {
                        mainMenuUsesCustomDisplay = ((optSys[g_pathA.optDisplayOff + 4] & 0x01) != 0);
                    }
                }
                if (mainMenuUsesCustomDisplay) {
                    g_overrodeCharacterOnTitle = false;
                    DebugLog("[RESTORE] (OnInitMenus) Main Menu has custom Display Character -> letting game transition directly (no DLC flash)");
                }
                else {
                    Config cfgSnap;
                    {
                        std::lock_guard<std::mutex> lock(g_cfgMutex);
                        cfgSnap = g_cfg;
                    }
                    if (cfgSnap.scopeMode == static_cast<int>(ScopeMode::FollowMainMenuSettings)) {
                        ApplyMainMenuDisplayInfo(false, -1, -1, 0, "OnInitMenusDefault", g_bootVanillaFighterId.load(std::memory_order_acquire));
                    }
                    RestoreVanillaCharacterIfOverridden(cfgSnap, "OnInitMenus");
                }
            }
        }
        else if (ObjNameEquals(func, "OnPlayOutAnimation")) {
            g_inMainMenu.store(false, std::memory_order_release);
        }
        return false;
    }

    // 2b. UPolarisUMGCustomizeSlotSelect — Diagnostic log when Options opens or picks outfit slots (test builds only)
    if constexpr (kIsTestBuild) {
        if (g_clsCustomizeSlotSel && IsObjectA(obj, g_clsCustomizeSlotSel)) {
            if (ObjNameEquals(func, "OnDecideSlotUMG") && IsLikelyValidPtr(params)) {
                struct { int32_t Category; int32_t current_slot_index; }*p =
                    reinterpret_cast<decltype(p)>(params);
                DebugLog("[SLOT_UI] UPolarisUMGCustomizeSlotSelect::OnDecideSlotUMG(Category=%d, slotIdx=%d)",
                    p->Category, p->current_slot_index);
            }
            else if (ObjNameEquals(func, "OnCreateSlotPanelUMG") && IsLikelyValidPtr(params)) {
                DumpFunctionParamsOnce(func, "CustomizeSlotSelect::OnCreateSlotPanelUMG");
                auto* base = reinterpret_cast<const uint8_t*>(params);
                int32_t offDef = FindPropertyOffset(func, "CategoryDefaultInfoArray");
                int32_t offCus = FindPropertyOffset(func, "CategoryCustomizeInfoArray");
                int32_t offMkt = FindPropertyOffset(func, "CategoryMarketInfoArray");
                if (offDef < 0) offDef = 0x00;
                if (offCus < 0) offCus = 0x10;
                if (offMkt < 0) offMkt = 0x20;

                auto dumpSlotArr = [](const uint8_t* ptr, const char* label) {
                    if (!IsReadableMemory(ptr, sizeof(RawTArray))) return;
                    RawTArray arr{};
                    std::memcpy(&arr, ptr, sizeof(arr));
                    std::string names;
                    constexpr size_t kSlotInfoStride = 0x28; // FSlotSettingInfo: FText@0x00, UTexture2D*@0x18, bool@0x20
                    if (arr.Data && arr.Num > 0 && arr.Num <= 128 &&
                        IsReadableMemory(arr.Data, static_cast<size_t>(arr.Num) * kSlotInfoStride)) {
                        const int maxLog = (arr.Num < 20) ? arr.Num : 20;
                        for (int i = 0; i < maxLog; ++i) {
                            const uint8_t* elem = reinterpret_cast<const uint8_t*>(arr.Data) + static_cast<size_t>(i) * kSlotInfoStride;
                            SDK::FText ft{};
                            std::memcpy(&ft, elem, sizeof(ft));
                            const std::string s = CallConvTextToString(ft);
                            if (i > 0) names += ", ";
                            names += std::to_string(i) + ":'" + s + "'";
                        }
                        if (arr.Num > maxLog) names += ", ...";
                    }
                    DebugLog("[SLOT_PANEL] %s: count=%d [%s]", label, arr.Num, names.c_str());
                    };

                dumpSlotArr(base + offDef, "Default");
                dumpSlotArr(base + offCus, "Customize");
                dumpSlotArr(base + offMkt, "Market");
            }
            return false;
        }
    }

    // 3. UPolarisMoviePlayer — Diagnostic log only (test builds only; calling Stop() inside OnManaPlayerMovieOpened locks movie skip input)
    if constexpr (kIsTestBuild) {
        if (g_clsMoviePlayer && IsObjectA(obj, g_clsMoviePlayer)) {
            if (ObjNameEquals(func, "OnManaPlayerMovieOpened")) {
                std::string url;
                if (IsLikelyValidPtr(params)) {
                    url = reinterpret_cast<SDK::FString*>(params)->ToString();
                }
                DebugLog("[MOVIE] UPolarisMoviePlayer::OnManaPlayerMovieOpened url='%s' onTitle=%d",
                    url.c_str(), g_onTitleScreen.load(std::memory_order_relaxed) ? 1 : 0);
            }
            return false;
        }
    }

    // 4. Unified APolarisSoloCharacterLoadActor / BP_PolarisSoloCharacter_C handler
    // NOTE: BP_PolarisSoloCharacter_C inherits from APolarisSoloCharacterLoadActor, so both MUST be handled in one block!
    const bool isSoloBp = ObjNameEquals(obj->Class, "BP_PolarisSoloCharacter_C");
    const bool isSoloLoad = (g_clsSoloCharLoad && IsObjectA(obj, g_clsSoloCharLoad));
    if (isSoloBp || isSoloLoad) {
        if (isSoloBp)   g_soloCharBpActor.Set(obj);
        if (isSoloLoad) g_soloCharLoadActor.Set(obj);

        if (ObjNameEquals(func, "RequestCharacter") && IsLikelyValidPtr(params)) {
            DumpFunctionParamsOnce(func, "BP_PolarisSoloCharacter::RequestCharacter");

            static const char* kFighterNames[] = { "FighterId", "FighterID", "Fighter ID", "fighter_id" };
            static const char* kAnimNames[] = { "AnimSequence", "Anim Sequence", "TargetAnimSequence" };
            static const char* kOvNames[] = { "OverrideCustomizeSetPath", "Override Path", "overridePathToCustomizeSet" };
            static const char* kSlotNames[] = { "CustomizeSlot", "Customize Slot", "customizeslot_id" };
            static const char* kTypeNames[] = { "CostumeType", "Costume Type", "costumetype_id" };

            const int32_t offFighter = FindAnyPropertyOffset(func, kFighterNames, std::size(kFighterNames));
            const int32_t offAnim = FindAnyPropertyOffset(func, kAnimNames, std::size(kAnimNames));
            const int32_t offOvPath = FindAnyPropertyOffset(func, kOvNames, std::size(kOvNames));
            const int32_t offSlot = FindAnyPropertyOffset(func, kSlotNames, std::size(kSlotNames));
            const int32_t offType = FindAnyPropertyOffset(func, kTypeNames, std::size(kTypeNames));

            auto* pBytes = reinterpret_cast<uint8_t*>(params);
            int32_t fighterId = -1, customizeSlot = -1, costumeType = -1;
            SDK::UObject* animPtr = nullptr;

            if (offFighter >= 0) std::memcpy(&fighterId, pBytes + offFighter, sizeof(fighterId));
            if (offAnim >= 0)    std::memcpy(&animPtr, pBytes + offAnim, sizeof(animPtr));
            if (offSlot >= 0)    std::memcpy(&customizeSlot, pBytes + offSlot, sizeof(customizeSlot));
            if (offType >= 0)    std::memcpy(&costumeType, pBytes + offType, sizeof(costumeType));
            if constexpr (kEnableLogging) {
                std::string ovStr;
                if (offOvPath >= 0) {
                    RawTArray raw{};
                    std::memcpy(&raw, pBytes + offOvPath, sizeof(raw));
                    if (raw.Data && raw.Num > 1 && raw.Num <= 2048 &&
                        IsReadableMemory(raw.Data, static_cast<size_t>(raw.Num) * sizeof(wchar_t))) {
                        const wchar_t* ws = reinterpret_cast<const wchar_t*>(raw.Data);
                        size_t len = static_cast<size_t>(raw.Num);
                        while (len > 0 && ws[len - 1] == L'\0') --len;
                        if (len > 0) ovStr = WideToUtf8(std::wstring(ws, len));
                    }
                }
                DebugLog("[BP_SOLO] RequestCharacter(fighter=%d, anim=%p, slot=%d, type=%d, ov='%s') onTitle=%d inMainMenu=%d synth=%d",
                    fighterId, animPtr, customizeSlot, costumeType, ovStr.c_str(),
                    g_onTitleScreen.load(std::memory_order_relaxed) ? 1 : 0,
                    g_inMainMenu.load(std::memory_order_relaxed) ? 1 : 0,
                    g_syntheticReloadInProgress ? 1 : 0);
            }

            if (!g_syntheticReloadInProgress && offFighter >= 0) {
                if (!g_onTitleScreen.load(std::memory_order_acquire)) {
                    ApplyMainMenuDisplayInfo(true, fighterId, customizeSlot, costumeType, "BP_SoloRequestCharacter", g_bootVanillaFighterId.load(std::memory_order_acquire));
                }
                else {
                    Config cfgSnap;
                    {
                        std::lock_guard<std::mutex> lock(g_cfgMutex);
                        cfgSnap = g_cfg;
                    }
                    int32_t tFighter = 0, tSlot = -1, tType = 0;
                    std::string tOv;
                    bool shouldOverride = false;
                    ComputeEffectiveTargetLoad(cfgSnap, tFighter, tSlot, tType, tOv, shouldOverride);
                    if (shouldOverride) {
                        SDK::UObject* poseAnim = nullptr;
                        ApplyMenuDataAssetForFighter(tFighter, &poseAnim);
                        std::memcpy(pBytes + offFighter, &tFighter, sizeof(tFighter));
                        if (offSlot >= 0) std::memcpy(pBytes + offSlot, &tSlot, sizeof(tSlot));
                        if (offType >= 0) std::memcpy(pBytes + offType, &tType, sizeof(tType));
                        if (offAnim >= 0 && poseAnim) std::memcpy(pBytes + offAnim, &poseAnim, sizeof(poseAnim));
                        g_overrodeCharacterOnTitle = true;
                        DebugLog("[BP_SOLO] -> Overridden to fighter=%d slot=%d type=%d anim=%p",
                            tFighter, tSlot, tType, poseAnim);
                    }
                }
            }
        }
        else if (ObjNameEquals(func, "RequestCharacterLoad") && IsLikelyValidPtr(params)) {
            struct ReqLoadParams {
                int32_t      fighter_id;
                int32_t      customizeslot_id;
                int32_t      costumetype_id;
                uint8_t      Pad_C[4];
                SDK::FString overridePathToCustomizeSet;
                bool         ReturnValue;
                uint8_t      Pad_21[7];
            };
            auto* p = reinterpret_cast<ReqLoadParams*>(params);
            if constexpr (kEnableLogging) {
                const bool inMenu = CallSoloInMainMenu(obj);
                const std::string ovStr = p->overridePathToCustomizeSet.ToString();

                DebugLog("[SOLO_LOAD] RequestCharacterLoad(fighter=%d, slot=%d, type=%d, ov='%s') inMainMenu=%d onTitle=%d synth=%d",
                    p->fighter_id, p->customizeslot_id, p->costumetype_id, ovStr.c_str(),
                    inMenu ? 1 : 0, g_onTitleScreen.load(std::memory_order_relaxed) ? 1 : 0,
                    g_syntheticReloadInProgress ? 1 : 0);
            }

            if (!g_syntheticReloadInProgress) {
                if (!g_onTitleScreen.load(std::memory_order_acquire)) {
                    ApplyMainMenuDisplayInfo(true, p->fighter_id, p->customizeslot_id, p->costumetype_id, "RequestCharacterLoad", g_bootVanillaFighterId.load(std::memory_order_acquire));
                }
                else {
                    Config cfgSnap;
                    {
                        std::lock_guard<std::mutex> lock(g_cfgMutex);
                        cfgSnap = g_cfg;
                    }
                    int32_t tFighter = 0, tSlot = -1, tType = 0;
                    std::string tOv;
                    bool shouldOverride = false;
                    ComputeEffectiveTargetLoad(cfgSnap, tFighter, tSlot, tType, tOv, shouldOverride);
                    if (shouldOverride) {
                        p->fighter_id = tFighter;
                        p->customizeslot_id = tSlot;
                        p->costumetype_id = tType;
                        g_overrodeCharacterOnTitle = true;
                        DebugLog("[SOLO_LOAD] -> Overridden to fighter=%d slot=%d type=%d", tFighter, tSlot, tType);
                    }
                }
            }
        }
        else if (ObjNameEquals(func, "RequestCharacterUnload")) {
            DebugLog("[SOLO_LOAD] RequestCharacterUnload() onTitle=%d inMainMenu=%d synth=%d",
                g_onTitleScreen.load(std::memory_order_relaxed) ? 1 : 0,
                g_inMainMenu.load(std::memory_order_relaxed) ? 1 : 0,
                g_syntheticReloadInProgress ? 1 : 0);
        }
        else if (ObjNameEquals(func, "ReceiveBeginPlay")) {
            const bool inMenu = g_inMainMenu.load(std::memory_order_relaxed);
            DebugLog("[BP_SOLO_OTHER] %s::ReceiveBeginPlay onTitle=%d inMainMenu=%d",
                GetObjNameSafe(obj->Class).c_str(),
                g_onTitleScreen.load(std::memory_order_relaxed) ? 1 : 0, inMenu ? 1 : 0);
            g_loadedTitleFighterId = -1;
            g_activeTitleFighterIdFast.store(-1, std::memory_order_relaxed);
            g_loadedTitleSlot = -1;
            g_activeTitleSlotFast.store(-1, std::memory_order_relaxed);
            g_loadedTitleCostumeType = -1;
            g_activeTitleCostumeTypeFast.store(-1, std::memory_order_relaxed);
            g_prevSoloIsLoaded = false;
            g_activeSubLevelFighterId = -1;
            g_charLoadInFlight = false;
        }
        else if (ObjNameEquals(func, "ReceiveEndPlay")) {
            DebugLog("[BP_SOLO_OTHER] %s::ReceiveEndPlay onTitle=%d inMainMenu=%d",
                GetObjNameSafe(obj->Class).c_str(),
                g_onTitleScreen.load(std::memory_order_relaxed) ? 1 : 0,
                g_inMainMenu.load(std::memory_order_relaxed) ? 1 : 0);
            if (g_sceneOverridesApplied) {
                RestoreLightingAndSceneBaselines();
            }
            g_loadedTitleFighterId = -1;
            g_activeTitleFighterIdFast.store(-1, std::memory_order_relaxed);
            g_loadedTitleSlot = -1;
            g_activeTitleSlotFast.store(-1, std::memory_order_relaxed);
            g_loadedTitleCostumeType = -1;
            g_activeTitleCostumeTypeFast.store(-1, std::memory_order_relaxed);
            g_overrodeCharacterOnTitle = false;
            g_prevSoloIsLoaded = false;
            g_activeSubLevelFighterId = -1;
            g_charLoadInFlight = false;
        }
        else if constexpr (kIsTestBuild) {
            if (!ObjNameEquals(func, "ReceiveTick") &&
                !ObjNameEquals(func, "ExecuteUbergraph_BP_PolarisSoloCharacter") &&
                !ObjNameEquals(func, "IsLoaded") &&
                !ObjNameEquals(func, "IsUnLoaded") &&
                !ObjNameEquals(func, "InMainMenu")) {
                DebugLog("[BP_SOLO_OTHER] %s::%s onTitle=%d inMainMenu=%d",
                    GetObjNameSafe(obj->Class).c_str(), GetObjNameSafe(func).c_str(),
                    g_onTitleScreen.load(std::memory_order_relaxed) ? 1 : 0,
                    g_inMainMenu.load(std::memory_order_relaxed) ? 1 : 0);
            }
        }
        return false;
    }

    // 5. BP_CharacterSwitch_C (APolarisTitleCharacterSwithcer)
    // IMPORTANT: Return false (do NOT call origPE inside t_inCallback=true) so nested
    // BP_PolarisSoloCharacter::RequestCharacter and RequestCharacterLoad calls are observed!
    if ((g_clsTitleSwitcher && IsObjectA(obj, g_clsTitleSwitcher)) || ObjNameEquals(obj->Class, "BP_CharacterSwitch_C")) {
        g_charSwitchActor.Set(obj);
        if (ObjNameEquals(func, "SetupData") || ObjNameEquals(func, "Setup") ||
            ObjNameEquals(func, "OnChangedFighter") || ObjNameEquals(func, "SetLevelType")) {
            int32_t fId = -99, slot = -99, cType = -99, defId = -99;
            ReadProp<int32_t>(obj, "Fighter ID", fId);
            ReadProp<int32_t>(obj, "DefaultFighterId", defId);
            ReadProp<int32_t>(obj, "Customize Slot", slot);
            ReadProp<int32_t>(obj, "Costume Type", cType);
            std::string ovPath = ReadFStringPropSafe(obj, "Override Path");
            const bool inMain = g_inMainMenu.load(std::memory_order_acquire);
            DebugLog("[CHAR_SWITCH] %s (FighterID=%d, DefaultFighterId=%d, Slot=%d, Type=%d, ov='%s', onTitle=%d, inMainMenu=%d)",
                GetObjNameSafe(func).c_str(), fId, defId, slot, cType, ovPath.c_str(),
                g_onTitleScreen.load(std::memory_order_relaxed) ? 1 : 0,
                inMain ? 1 : 0);

            // Seamless Title -> Main Menu transition: if the exact same character + outfit is ALREADY loaded and visible,
            // skip the redundant OnChangedFighter unload/reload so Camera 00 glides smoothly to Camera 01 with zero blanking!
            if (ObjNameEquals(func, "OnChangedFighter") && !g_syntheticReloadInProgress && inMain) {
                int32_t optFid = -1, optType = -1, optSlot = -1;
                uint8_t optFlags = 0;
                if (ReadLiveMainMenuOptions(optFid, optType, optSlot, optFlags) && (optFlags & 0x01) != 0) {
                    SDK::UObject* soloActor = g_soloCharBpActor.Resolve();
                    if (!soloActor) soloActor = g_soloCharLoadActor.Resolve();
                    const bool loaded = soloActor ? CallSoloIsLoaded(soloActor) : false;
                    if (loaded &&
                        IsSameCharacterAndCostume(g_loadedTitleFighterId, g_loadedTitleSlot, g_loadedTitleCostumeType, optFid, optSlot, optType))
                    {
                        DebugLog("[SEAMLESS] Skipped redundant OnChangedFighter (fighter=%d slot=%d type=%d already loaded!)",
                            optFid, optSlot, optType);
                        return true;
                    }
                    // Different fighter or outfit -> let Tekken 8 load it and update our loaded tracker
                    g_loadedTitleFighterId = optFid;
                    g_activeTitleFighterIdFast.store(optFid, std::memory_order_relaxed);
                    g_loadedTitleSlot = optSlot;
                    g_activeTitleSlotFast.store(optSlot, std::memory_order_relaxed);
                    g_loadedTitleCostumeType = optType;
                    g_activeTitleCostumeTypeFast.store(optType, std::memory_order_relaxed);
                }
            }
        }
        return false;
    }

    // 7. BP_SequenceControl_C — Camera sequence control + GameThread action pump
    if (ObjNameEquals(obj->Class, "BP_SequenceControl_C")) {
        g_seqControlActor.Set(obj);
        if (ObjNameEquals(func, "SetSequenceNo") && IsLikelyValidPtr(params)) {
            struct SeqParams { int32_t SequenceNo; bool bForce; uint8_t Pad[3]; };
            auto* p = reinterpret_cast<SeqParams*>(params);
            const int32_t origSeq = p->SequenceNo;

            if (!g_syntheticReloadInProgress && g_onTitleScreen.load(std::memory_order_acquire)) {
                Config cfgSnap;
                {
                    std::lock_guard<std::mutex> lock(g_cfgMutex);
                    cfgSnap = g_cfg;
                }
                if (origSeq == 0 && cfgSnap.selectedCamera != 0) {
                    p->SequenceNo = cfgSnap.selectedCamera;
                    p->bForce = true;
                    DebugLog("[SEQ] SetSequenceNo(%d) redirected -> %d on Title Screen", origSeq, p->SequenceNo);
                }
                else {
                    DebugLog("[SEQ] SetSequenceNo(%d, force=%d) on Title Screen", origSeq, p->bForce ? 1 : 0);
                }
            }
            else if (!g_syntheticReloadInProgress && g_transitioningToMainMenu.load(std::memory_order_acquire)) {
                int selCam = 0;
                {
                    std::lock_guard<std::mutex> lock(g_cfgMutex);
                    selCam = g_cfg.selectedCamera;
                }
                if (origSeq == 0 && selCam != 0) {
                    // Bypass vanilla reset to Camera 00 during "Connecting to servers..." so e.g. 04 -> 01
                    // glides straight to 01 (and 01 -> 01 stays seamlessly on 01 with zero jump!).
                    DebugLog("[SEQ] Transitioning Title -> Main Menu: skipped SetSequenceNo(0) (holding Cam %d until Main Menu)", selCam);
                    return true;
                }
                if (origSeq != 0) {
                    g_transitioningToMainMenu.store(false, std::memory_order_release);
                    BeginSceneTransitionFadeOutIfHolding(850ull, "SetSequenceNo");
                    if (origSeq == g_lastActiveSeqNo.load(std::memory_order_relaxed) && !p->bForce) {
                        DebugLog("[SEQ] Transitioning Title -> Main Menu: already on Cam %d -> keeping seamlessly", origSeq);
                    }
                }
            }
            else {
                if (!g_syntheticReloadInProgress && origSeq != 0) {
                    BeginSceneTransitionFadeOutIfHolding(850ull, "SetSequenceNo");
                }
                DebugLog("[SEQ] SetSequenceNo(%d, force=%d) onTitle=%d synth=%d",
                    origSeq, p->bForce ? 1 : 0,
                    g_onTitleScreen.load(std::memory_order_relaxed) ? 1 : 0,
                    g_syntheticReloadInProgress ? 1 : 0);
            }
            g_lastActiveSeqNo.store(p->SequenceNo, std::memory_order_relaxed);
        }
        else if ((ObjNameEquals(func, "OnMenuTitleSequenceDelegate_Event") ||
            ObjNameEquals(func, "OnMenuTitleSequenceDelegate_Event_0")) && IsLikelyValidPtr(params)) {
            const int32_t seqNo = *reinterpret_cast<int32_t*>(params);
            DebugLog("[SEQ] %s(sequenceNo=%d)", GetObjNameSafe(func).c_str(), seqNo);
            if (seqNo == 0 && !g_transitioningToMainMenu.load(std::memory_order_acquire)) {
                g_onTitleScreen.store(true, std::memory_order_release);
            }
            else if (seqNo == 1 && g_pendingFirstMainMenuCamBypass.load(std::memory_order_acquire)) {
                // OnMenuTitleSequenceDelegate_Event(1) fires right after OnPlayAnimDecideOut and sets
                // bFromTitleSequence=true / bTitleDecide=true. Clear them right after origPE so the
                // upcoming 02..06 -> 01 transition glides smoothly like a normal Main Menu tab switch
                // instead of triggering the Title fade-to-black.
                origPE(obj, func, params);
                WriteProp<bool>(obj, "bFromTitleSequence", false);
                WriteProp<bool>(obj, "bTitleDecide", false);
                return true;
            }
        }
        else if (ObjNameEquals(func, "OnMenuInOutDelegate_Event") ||
            ObjNameEquals(func, "OnMenuInOutDelegate_Event_0")) {
            const bool isOut = IsLikelyValidPtr(params) ? (*reinterpret_cast<const bool*>(params)) : false;
            if (!isOut) {
                BeginSceneTransitionFadeOutIfHolding(850ull, "OnMenuInOut");
            }
            if (!isOut && g_pendingFirstMainMenuCamBypass.exchange(false, std::memory_order_acq_rel)) {
                int selCam = 0;
                {
                    std::lock_guard<std::mutex> lock(g_cfgMutex);
                    selCam = g_cfg.selectedCamera;
                }
                {
                    int32_t beforeSeq = -1, beforeTab = -1;
                    ReadProp<int32_t>(obj, "SequenceNo", beforeSeq);
                    ReadProp<int32_t>(obj, "TabLatest", beforeTab);
                    bool fromTitle = false;
                    int32_t beforeMerge = -1;
                    if constexpr (kEnableLogging) {
                        ReadProp<bool>(obj, "bFromTitleSequence", fromTitle);
                        ReadProp<int32_t>(obj, "SequenceNoMergePrev", beforeMerge);
                    }

                    // Pre-sync BP_SequenceControl so OnMenuInOutDelegate_Event(out=false) targets Tab 01 (Favorites)
                    // instead of defaulting to TabLatest=0 (Camera 00) or playing the vanilla 0->1 fade-to-black.
                    const int32_t mergePrev = (selCam != 0) ? selCam : 2;
                    WriteProp<bool>(obj, "bFromTitleSequence", false);
                    WriteProp<bool>(obj, "bTitleDecide", false);
                    WriteProp<int32_t>(obj, "SequenceNoMergePrev", mergePrev);
                    if (beforeSeq == 0) {
                        WriteProp<int32_t>(obj, "SequenceNo", mergePrev);
                    }
                    if (beforeTab == 0) {
                        WriteProp<int32_t>(obj, "TabLatest", 1);
                    }

                    origPE(obj, func, params);

                    int32_t afterSeq = -1;
                    ReadProp<int32_t>(obj, "SequenceNo", afterSeq);
                    if constexpr (kEnableLogging) {
                        int32_t afterTab = -1;
                        ReadProp<int32_t>(obj, "TabLatest", afterTab);
                        DebugLog("[SEQ] First MainMenu %s(out=0): before(seq=%d, tab=%d, fromTitle=%d, merge=%d) -> after(seq=%d, tab=%d)",
                            GetObjNameSafe(func).c_str(), beforeSeq, beforeTab, fromTitle ? 1 : 0, beforeMerge, afterSeq, afterTab);
                    }

                    // Safety net: if OnMenuInOutDelegate_Event did not move to Camera 01 (Favorites),
                    // redirect to Camera 01 as a normal tab-to-tab glide (never 0 -> 1 fade-to-black).
                    if (afterSeq != 1) {
                        if (afterSeq == 0) {
                            WriteProp<int32_t>(obj, "SequenceNo", mergePrev);
                            WriteProp<int32_t>(obj, "SequenceNoMergePrev", mergePrev);
                        }
                        if (SDK::UFunction* fnSetSeq = FindFunctionOnStruct(obj->Class, "SetSequenceNo")) {
                            struct { int32_t SequenceNo; bool bForce; uint8_t Pad[3]; } p{ 1, (selCam == 1), {} };
                            g_syntheticReloadInProgress = true;
                            origPE(obj, fnSetSeq, &p);
                            g_syntheticReloadInProgress = false;
                            WriteProp<bool>(obj, "bTitleDecide", false);
                            WriteProp<float>(obj, "requestFadeBlendWeight", 0.0f);
                            if (auto* ss = g_seqSelectActor.Resolve()) {
                                RawTArray arr{};
                                if (ReadProp<RawTArray>(ss, "PostProcessVolume_ON", arr) &&
                                    arr.Data && arr.Num > 0 && arr.Num <= 64 &&
                                    IsReadableMemory(arr.Data, static_cast<size_t>(arr.Num) * sizeof(void*)))
                                {
                                    auto** elems = reinterpret_cast<SDK::APostProcessVolume**>(arr.Data);
                                    if (IsLiveObject(elems[0])) {
                                        elems[0]->BlendWeight = 1.0f;
                                        if (elems[0]->Priority < 1.0f) elems[0]->Priority = 1.0f;
                                    }
                                }
                            }
                            g_lastActiveSeqNo.store(1, std::memory_order_relaxed);
                            DebugLog("[SEQ] Safety redirect: SetSequenceNo(1, force=%d) to glide into Favorites (prev=%d)", (selCam == 1) ? 1 : 0, mergePrev);
                        }
                    }
                    return true;
                }
            }
        }
        else if (ObjNameEquals(func, "OnChangeGameModeDelegate_Event") ||
            ObjNameEquals(func, "OnChangeGameModeDelegate_Event_0")) {
            if (g_pendingFirstMainMenuCamBypass.load(std::memory_order_acquire)) {
                if constexpr (kEnableLogging) {
                    int32_t curSeq = -1, curTab = -1;
                    bool fromTitle = false, titleDecide = false, isOut = false;
                    ReadProp<int32_t>(obj, "SequenceNo", curSeq);
                    ReadProp<int32_t>(obj, "TabLatest", curTab);
                    ReadProp<bool>(obj, "bFromTitleSequence", fromTitle);
                    ReadProp<bool>(obj, "bTitleDecide", titleDecide);
                    ReadProp<bool>(obj, "Out", isOut);
                    WriteProp<bool>(obj, "bFromTitleSequence", false);
                    WriteProp<bool>(obj, "bTitleDecide", false);
                    DebugLog("[SEQ] First MainMenu %s: cleared title flags before switch (seq=%d, tab=%d, fromTitle=%d->0, titleDecide=%d->0, out=%d)",
                        GetObjNameSafe(func).c_str(), curSeq, curTab, fromTitle ? 1 : 0, titleDecide ? 1 : 0, isOut ? 1 : 0);
                }
                else {
                    WriteProp<bool>(obj, "bFromTitleSequence", false);
                    WriteProp<bool>(obj, "bTitleDecide", false);
                }
            }
            else if constexpr (kEnableLogging) {
                int32_t curSeq = -1, curTab = -1;
                ReadProp<int32_t>(obj, "SequenceNo", curSeq);
                ReadProp<int32_t>(obj, "TabLatest", curTab);
                DebugLog("[SEQ] %s (SequenceNo=%d, TabLatest=%d)", GetObjNameSafe(func).c_str(), curSeq, curTab);
            }
        }
        else if (ObjNameEquals(func, "MenuFade")) {
            if (g_sceneTransMode != SceneTransitionMode::None ||
                (g_suppressFadePpvUntilMs != 0 && GetTickCount64() <= g_suppressFadePpvUntilMs)) {
                DebugLog("[SEQ] Suppressed BP_SequenceControl::MenuFade during custom-slider transition into Main Menu");
                return true;
            }
        }
        else if (ObjNameEquals(func, "ReceiveTick")) {
            // Confirm Title Widget still in viewport (fallback safety check)
            if (g_onTitleScreen.load(std::memory_order_relaxed)) {
                if (auto* tw = g_titleWidget.Resolve()) {
                    if (!CallWidgetIsInViewport(tw)) {
                        g_onTitleScreen.store(false, std::memory_order_release);
                        ResetOutfitSwapFade(true);
                        RestoreLightingAndSceneBaselines();
                    }
                }
            }
            ProcessDeferredGameThreadActions();

            const bool suppressFade = (g_sceneTransMode != SceneTransitionMode::None) ||
                (g_suppressFadePpvUntilMs != 0 && GetTickCount64() <= g_suppressFadePpvUntilMs);
            if (suppressFade) {
                ResetOutfitSwapFade(false);
                origPE(obj, func, params);
                SDK::APostProcessVolume* fadePpv = nullptr;
                if (ReadProp<SDK::APostProcessVolume*>(obj, "FadePostProcessVolume", fadePpv) && IsLiveObject(fadePpv)) {
                    if (fadePpv->BlendWeight > 0.001f) fadePpv->BlendWeight = 0.0f;
                }
                WriteProp<float>(obj, "requestFadeBlendWeight", 0.0f);
                return true;
            }
            else if (g_suppressFadePpvUntilMs != 0) {
                g_suppressFadePpvUntilMs = 0;
            }

            if (g_outfitFadeStage != OutfitSwapFadeStage::None) {
                if (!g_onTitleScreen.load(std::memory_order_acquire)) {
                    ResetOutfitSwapFade(true);
                }
                else {
                    origPE(obj, func, params);
                    const ULONGLONG now = GetTickCount64();
                    const ULONGLONG elapsed = (now >= g_outfitFadeStartMs) ? (now - g_outfitFadeStartMs) : 0ull;
                    float targetW = 0.0f;
                    if (g_outfitFadeStage == OutfitSwapFadeStage::FadeToBlack) {
                        const double u = (std::min)(1.0, static_cast<double>(elapsed) / 220.0);
                        const float ease = static_cast<float>(u * u * (3.0 - 2.0 * u));
                        targetW = g_outfitFadeFromW + (1.0f - g_outfitFadeFromW) * ease;
                        if (u >= 1.0) {
                            g_outfitFadeStage = OutfitSwapFadeStage::HoldBlack;
                            g_outfitFadeStartMs = now;
                            g_outfitFadeFromW = 0.0f;
                            targetW = 1.0f;
                        }
                    }
                    else if (g_outfitFadeStage == OutfitSwapFadeStage::HoldBlack) {
                        if (elapsed >= 12000ull) {
                            g_outfitFadeStage = OutfitSwapFadeStage::None;
                            g_outfitFadeStartMs = 0;
                            g_outfitFadeFromW = 0.0f;
                            targetW = 0.0f;
                        }
                        else {
                            targetW = 1.0f;
                        }
                    }
                    else if (g_outfitFadeStage == OutfitSwapFadeStage::FadeIn) {
                        const double u = (std::min)(1.0, static_cast<double>(elapsed) / 550.0);
                        targetW = static_cast<float>(1.0 - (u * u * (3.0 - 2.0 * u)));
                        if (u >= 1.0) {
                            g_outfitFadeStage = OutfitSwapFadeStage::None;
                            g_outfitFadeStartMs = 0;
                            g_outfitFadeFromW = 0.0f;
                            targetW = 0.0f;
                        }
                    }
                    g_outfitFadeCurrentW = targetW;
                    SDK::APostProcessVolume* fadePpv = nullptr;
                    if (ReadProp<SDK::APostProcessVolume*>(obj, "FadePostProcessVolume", fadePpv) && IsLiveObject(fadePpv)) {
                        fadePpv->BlendWeight = targetW;
                    }
                    return true;
                }
            }
        }
        return false;
    }

    // 8. SequenceSelect_C — Track actor reference & refresh light/PPV capture after Apply/ReplaceLight/Timelines
    if (ObjNameEquals(obj->Class, "SequenceSelect_C")) {
        g_seqSelectActor.Set(obj);
        if (ObjNameEquals(func, "Apply") && IsLikelyValidPtr(params)) {
            const int32_t seqNo = *reinterpret_cast<int32_t*>(params);
            DebugLog("[SEQ_SELECT] Apply(UseSequenceNo=%d)", seqNo);
            origPE(obj, func, params);
            if (g_onTitleScreen.load(std::memory_order_acquire)) {
                g_capturedLightsSeqNo = -999;
                g_capturedPPVsSeqNo = -999;
                if (seqNo == 0) {
                    RefreshActiveCam00Variant();
                }
            }
            return true;
        }
        else if (g_sceneTransMode == SceneTransitionMode::FadeOut &&
            ObjNameEquals(func, "Timeline_0__UpdateFunc"))
        {
            // Prevent SequenceSelect::Timeline_0 from dipping PostProcessVolume_ON[0] (Favorites PPV)
            // down to BlendWeight=0.02 when leaving Camera 00, which causes a brief dark exposure dip.
            origPE(obj, func, params);
            RawTArray arr{};
            if (ReadProp<RawTArray>(obj, "PostProcessVolume_ON", arr) &&
                arr.Data && arr.Num > 0 && arr.Num <= 64 &&
                IsReadableMemory(arr.Data, static_cast<size_t>(arr.Num) * sizeof(void*)))
            {
                auto** elems = reinterpret_cast<SDK::APostProcessVolume**>(arr.Data);
                if (IsLiveObject(elems[0])) {
                    elems[0]->BlendWeight = 1.0f;
                    if (elems[0]->Priority < 1.0f) elems[0]->Priority = 1.0f;
                }
            }
            return true;
        }
        else if (ObjNameEquals(func, "ReplaceLight") ||
            ObjNameEquals(func, "Timeline_0__FinishedFunc") ||
            ObjNameEquals(func, "Timeline_1__FinishedFunc")) {
            const bool isTimeline1Done = ObjNameEquals(func, "Timeline_1__FinishedFunc");
            origPE(obj, func, params);
            if (g_onTitleScreen.load(std::memory_order_acquire)) {
                g_capturedLightsSeqNo = -999;
                g_capturedPPVsSeqNo = -999;
            }
            if (isTimeline1Done && g_cam00FixStage == Cam00FixStage::Idle && !g_charLoadInFlight) {
                g_lightingSettleUntilMs = 0;
            }
            return true;
        }
        return false;
    }

    // 9. BP_CameraControl_C — Post-update camera & lighting overrides (zero frame jitter!)
    if (ObjNameEquals(obj->Class, "BP_CameraControl_C")) {
        g_camControlActor.Set(obj);
        if (ObjNameEquals(func, "SetCameratarget") && IsLikelyValidPtr(params)) {
            SDK::UObject* targetCam = *reinterpret_cast<SDK::UObject**>(params);
            if (g_inMainMenu.load(std::memory_order_acquire)) {
                BeginSceneTransitionFadeOutIfHolding(850ull, "SetCameratarget");
            }
            DebugLog("[CAM_CTRL] SetCameratarget(%s) onTitle=%d trans=%d inMain=%d",
                GetObjNameSafe(targetCam).c_str(),
                g_onTitleScreen.load(std::memory_order_relaxed) ? 1 : 0,
                g_transitioningToMainMenu.load(std::memory_order_relaxed) ? 1 : 0,
                g_inMainMenu.load(std::memory_order_relaxed) ? 1 : 0);
        }
        else if (ObjNameEquals(func, "CameraUpdate") || ObjNameEquals(func, "ReceiveTick")) {
            const bool onTitle = g_onTitleScreen.load(std::memory_order_acquire);
            const bool inTrans = (!onTitle && g_sceneTransMode != SceneTransitionMode::None);
            if (onTitle || inTrans) {
                if (g_hasLastCamWrite) {
                    if (auto* cam = g_mainCineCamActor.Resolve(); cam && cam == g_lastCamActorPtr) {
                        CallSetActorLocationAndRotation(cam, g_camBaseLoc, g_camBaseRot);
                    }
                }
                origPE(obj, func, params);
                ApplyLiveCameraAndLightingOverrides(g_lastActiveSeqNo.load(std::memory_order_relaxed));
                return true;
            }
            else if (g_sceneOverridesApplied) {
                RestoreLightingAndSceneBaselines();
            }
        }
        return false;
    }

    return false;
}

static bool __fastcall OnCustomStartScreenProcessEvent(SDK::UObject* obj, SDK::UFunction* func, void* params, ProcessEventFn origPE) {
    if (!g_running.load(std::memory_order_acquire) || t_inCallback || !obj || !func) return false;
    const DWORD gameTid = g_gameThreadId.load(std::memory_order_relaxed);
    if (gameTid != 0 && GetCurrentThreadId() != gameTid) return false;

    t_inCallback = true;
    bool handled = false;
    __try {
        handled = OnCustomStartScreenProcessEventInner(obj, func, params, origPE);
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        handled = false;
    }
    t_inCallback = false;
    return handled;
}

static bool ResolveProcessEventAddrUnsafe(void** outPeAddr) {
    if (!outPeAddr) return false;
    if (!g_gobjects) g_gobjects = FindGObjects();
    if (!g_gobjects) return false;
    if (!g_namePool) g_namePool = FindFNamePool();
    if (!g_namePool && !g_gobjectsMatchedStatic) return false;
    if (g_gobjects->Num() <= 1000) return false;

    SDK::UObject* firstObj = g_gobjects->GetByIndex(0);
    if (!IsLikelyValidUObjectPtr(firstObj) || !IsReadableMemory(firstObj, sizeof(void*))) return false;

    void** vtable = *reinterpret_cast<void***>(firstObj);
    if (!vtable || !IsReadableMemory(vtable, (static_cast<size_t>(SDK::Offsets::ProcessEventIdx) + 1) * sizeof(void*)))
        return false;

    void* pe = vtable[SDK::Offsets::ProcessEventIdx];
    if (!IsLikelyValidPtr(pe)) return false;

    *outPeAddr = pe;
    if constexpr (kEnableLogging) {
        char statusBuf[128]{};
        std::snprintf(statusBuf, sizeof(statusBuf), "OK (GObjects:%s | Names:%s)",
            g_gobjectsMatchedStatic ? "Static" : "AutoScan",
            g_namePool ? "FNamePool" : "SDK");
        DebugLog("[BOOT] Resolved UE5 Runtime: %s | PE=%p | NumObjects=%d", statusBuf, pe, g_gobjects->Num());
    }
    return true;
}

static bool TryResolveProcessEventAddrSEH(void** outPeAddr) {
    __try {
        return ResolveProcessEventAddrUnsafe(outPeAddr);
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ------------------------- DirectX 12 + ImGui Overlay -------------------------

using ExecuteCommandListsFn = void(__stdcall*)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);
using PresentFn = HRESULT(__stdcall*)(IDXGISwapChain3*, UINT, UINT);
using ResizeBuffersFn = HRESULT(__stdcall*)(IDXGISwapChain3*, UINT, UINT, UINT, DXGI_FORMAT, UINT);

static ExecuteCommandListsFn oExecuteCommandLists = nullptr;
static PresentFn             oPresent = nullptr;
static ResizeBuffersFn       oResizeBuffers = nullptr;

struct FrameCtx {
    ID3D12CommandAllocator* allocator = nullptr;
    ID3D12Resource* resource = nullptr;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = {};
    UINT64                      fenceValue = 0;
};

static std::recursive_mutex             g_dxMutex;
static std::recursive_mutex             g_imguiMutex;
static std::atomic<ID3D12Device*>       g_d3dDevice{ nullptr };
static std::atomic<ID3D12CommandQueue*> g_cmdQueue{ nullptr };
static std::atomic<bool>                g_imguiInit{ false };
static std::atomic<WNDPROC>             oWndProc{ nullptr };

static IDXGISwapChain3* g_swapChain = nullptr;
static HWND                      g_imguiHwnd = nullptr;
static ID3D12DescriptorHeap* g_rtvHeap = nullptr;
static ID3D12DescriptorHeap* g_srvHeap = nullptr;
static ID3D12GraphicsCommandList* g_cmdList = nullptr;
static ID3D12Fence* g_fence = nullptr;
static HANDLE                    g_fenceEvent = nullptr;
static UINT64                    g_fenceValue = 0;
static UINT                      g_numFramesInFlight = 0;
static DXGI_FORMAT               g_rtvFormat = DXGI_FORMAT_UNKNOWN;
static std::vector<FrameCtx>     g_frames;
static bool                      g_recreateTargets = false;
static bool                      g_reinitImGui = false;
static int                       g_initTries = 0;

static void OpenUrlAsync(const std::string& url) {
    if (url.empty()) return;
    std::string* copy = new (std::nothrow) std::string(url);
    if (!copy) return;
    HANDLE h = CreateThread(nullptr, 0, [](LPVOID p) -> DWORD {
        std::string* u = static_cast<std::string*>(p);
        ShellExecuteA(nullptr, "open", u->c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        delete u;
        return 0;
        }, copy, 0, nullptr);
    if (h) CloseHandle(h);
    else delete copy;
}

static void WaitForGpuIdle() {
    ID3D12CommandQueue* queue = g_cmdQueue.load(std::memory_order_acquire);
    if (!queue || !g_fence || !g_fenceEvent) return;
    const UINT64 sig = ++g_fenceValue;
    if (SUCCEEDED(queue->Signal(g_fence, sig))) {
        if (g_fence->GetCompletedValue() < sig) {
            if (SUCCEEDED(g_fence->SetEventOnCompletion(sig, g_fenceEvent))) {
                WaitForSingleObject(g_fenceEvent, 2000);
            }
        }
    }
}

static void ReleaseRenderTargets() {
    for (auto& f : g_frames) {
        if (f.resource) { f.resource->Release(); f.resource = nullptr; }
    }
}

static bool CreateRenderTargets(IDXGISwapChain3* swapChain) {
    ID3D12Device* dev = g_d3dDevice.load(std::memory_order_acquire);
    if (!dev || !swapChain || !g_rtvHeap) return false;
    ReleaseRenderTargets();

    const UINT rtvInc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    D3D12_CPU_DESCRIPTOR_HANDLE handle = g_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    for (UINT i = 0; i < g_frames.size(); ++i) {
        if (FAILED(swapChain->GetBuffer(i, IID_PPV_ARGS(&g_frames[i].resource)))) {
            ReleaseRenderTargets();
            return false;
        }
        dev->CreateRenderTargetView(g_frames[i].resource, nullptr, handle);
        g_frames[i].rtv = handle;
        handle.ptr += rtvInc;
    }
    g_recreateTargets = false;
    return true;
}

// ------------------------- DX12 + WIC Outfit Thumbnail Preview -------------------------

static constexpr UINT kThumbRingSize = 4;
static constexpr UINT kUeTexRingSize = 256;

struct ThumbGpuSlot {
    ID3D12Resource* tex = nullptr;
    UINT                        width = 0;
    UINT                        height = 0;
    D3D12_GPU_DESCRIPTOR_HANDLE gpuHandle{};
};

struct UeTexGpuSlot {
    std::string                 key;
    ID3D12Resource* tex = nullptr;
    UINT                        width = 0;
    UINT                        height = 0;
    D3D12_GPU_DESCRIPTOR_HANDLE gpuHandle{};
};

static ThumbGpuSlot g_thumbRing[kThumbRingSize]{};
static UINT         g_thumbRingCursor = 0;
static int          g_thumbActiveSlotIdx = -1;
static int64_t      g_thumbCachedKey = -1; // (bankId << 8) | subSlot
static bool         g_thumbCachedOk = false;

static UeTexGpuSlot g_ueTexRing[kUeTexRingSize]{};
static UINT         g_ueTexRingCursor = 0;
static void* g_d3d12Tex2DVtbl = nullptr;

struct D3D12ResChain {
    bool   found = false;
    int    hops = 0;
    size_t offs[4]{};
};
static D3D12ResChain g_ueTexD3DChain{};

static void ReleaseThumbnailPreviewTextures() {
    for (UINT i = 0; i < kThumbRingSize; ++i) {
        if (g_thumbRing[i].tex) {
            g_thumbRing[i].tex->Release();
            g_thumbRing[i].tex = nullptr;
        }
        g_thumbRing[i].width = 0;
        g_thumbRing[i].height = 0;
        g_thumbRing[i].gpuHandle.ptr = 0;
    }
    g_thumbRingCursor = 0;
    g_thumbActiveSlotIdx = -1;
    g_thumbCachedKey = -1;
    g_thumbCachedOk = false;

    for (UINT i = 0; i < kUeTexRingSize; ++i) {
        if (g_ueTexRing[i].tex) {
            g_ueTexRing[i].tex->Release();
            g_ueTexRing[i].tex = nullptr;
        }
        g_ueTexRing[i].key.clear();
        g_ueTexRing[i].width = 0;
        g_ueTexRing[i].height = 0;
        g_ueTexRing[i].gpuHandle.ptr = 0;
    }
    g_ueTexRingCursor = 0;
}

static DXGI_FORMAT MakeSrvFormatFromResourceFormat(DXGI_FORMAT fmt) {
    switch (fmt) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_BC1_TYPELESS:      return DXGI_FORMAT_BC1_UNORM;
    case DXGI_FORMAT_BC2_TYPELESS:      return DXGI_FORMAT_BC2_UNORM;
    case DXGI_FORMAT_BC3_TYPELESS:      return DXGI_FORMAT_BC3_UNORM;
    case DXGI_FORMAT_BC4_TYPELESS:      return DXGI_FORMAT_BC4_UNORM;
    case DXGI_FORMAT_BC5_TYPELESS:      return DXGI_FORMAT_BC5_UNORM;
    case DXGI_FORMAT_BC7_TYPELESS:      return DXGI_FORMAT_BC7_UNORM;
    default:                            return fmt;
    }
}

static bool IsSampledColorTextureDesc(const D3D12_RESOURCE_DESC& d, uint32_t expectedW, uint32_t expectedH) {
    if (d.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D) return false;
    if (d.Flags != D3D12_RESOURCE_FLAG_NONE) return false;
    switch (d.Format) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_BC1_TYPELESS:
    case DXGI_FORMAT_BC1_UNORM:
    case DXGI_FORMAT_BC1_UNORM_SRGB:
    case DXGI_FORMAT_BC2_TYPELESS:
    case DXGI_FORMAT_BC2_UNORM:
    case DXGI_FORMAT_BC2_UNORM_SRGB:
    case DXGI_FORMAT_BC3_TYPELESS:
    case DXGI_FORMAT_BC3_UNORM:
    case DXGI_FORMAT_BC3_UNORM_SRGB:
    case DXGI_FORMAT_BC7_TYPELESS:
    case DXGI_FORMAT_BC7_UNORM:
    case DXGI_FORMAT_BC7_UNORM_SRGB:
        break;
    default:
        return false;
    }
    if (expectedW > 0 && expectedH > 0) {
        return d.Width == expectedW && d.Height == expectedH;
    }
    return d.Width >= 64 && d.Width <= 2048 && d.Height >= 64 && d.Height <= 2048;
}

static bool IsPlausibleHeapPtr(uintptr_t p, uintptr_t imgBase, uintptr_t imgEnd) {
    if (p < 0x100000ull || p >= 0x00007FFFFFFFFFFFull || (p & 7ull) != 0) return false;
    if (p >= imgBase && p < imgEnd) return false;
    return true;
}

static ID3D12Resource* TryFollowD3D12ChainSEH(const void* root, const D3D12ResChain* c, void* expectedVtbl,
    uint32_t expectedW, uint32_t expectedH, uintptr_t imgBase, uintptr_t imgEnd) {
    if (!root || !c || !c->found || c->hops <= 0 || c->hops > 4 || !expectedVtbl) return nullptr;
    __try {
        uintptr_t cur = reinterpret_cast<uintptr_t>(root);
        for (int h = 0; h < c->hops; ++h) {
            if (!IsReadableMemory(reinterpret_cast<const void*>(cur + c->offs[h]), 8)) return nullptr;
            cur = *reinterpret_cast<const uintptr_t*>(cur + c->offs[h]);
            if (!IsPlausibleHeapPtr(cur, imgBase, imgEnd)) return nullptr;
        }
        if (!IsReadableMemory(reinterpret_cast<const void*>(cur), 8)) return nullptr;
        if (*reinterpret_cast<void* const*>(cur) != expectedVtbl) return nullptr;
        auto* res = reinterpret_cast<ID3D12Resource*>(cur);
        if (IsSampledColorTextureDesc(res->GetDesc(), expectedW, expectedH)) {
            return res;
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
    return nullptr;
}

static ID3D12Resource* SearchD3D12ResourceRec(uintptr_t cur, int depth, int maxDepth, void* expectedVtbl,
    uint32_t expectedW, uint32_t expectedH,
    uintptr_t imgBase, uintptr_t imgEnd,
    size_t* pathOffs, int* outHops, int* budget)
{
    if (*budget <= 0) return nullptr;
    --(*budget);
    if (!IsPlausibleHeapPtr(cur, imgBase, imgEnd) || !IsReadableMemory(reinterpret_cast<const void*>(cur), 8)) return nullptr;
    if (depth > 0 && *reinterpret_cast<void* const*>(cur) == expectedVtbl) {
        auto* res = reinterpret_cast<ID3D12Resource*>(cur);
        if (IsSampledColorTextureDesc(res->GetDesc(), expectedW, expectedH)) {
            *outHops = depth;
            return res;
        }
        return nullptr;
    }
    if (depth >= maxDepth) return nullptr;
    const size_t startOff = (depth == 0) ? 0x28 : 0x00;
    const size_t scanEnd = (depth == 0) ? 0x240 : 0x160;
    if (!IsReadableMemory(reinterpret_cast<const void*>(cur), scanEnd)) return nullptr;
    for (size_t off = startOff; off + 8 <= scanEnd; off += 8) {
        const uintptr_t next = *reinterpret_cast<const uintptr_t*>(cur + off);
        if (!IsPlausibleHeapPtr(next, imgBase, imgEnd) || next == cur) continue;
        pathOffs[depth] = off;
        ID3D12Resource* hit = SearchD3D12ResourceRec(next, depth + 1, maxDepth, expectedVtbl,
            expectedW, expectedH, imgBase, imgEnd, pathOffs, outHops, budget);
        if (hit) return hit;
        if (*budget <= 0) return nullptr;
    }
    return nullptr;
}

static ID3D12Resource* SearchD3D12ResourceSEH(const void* root, void* expectedVtbl,
    uint32_t expectedW, uint32_t expectedH,
    uintptr_t imgBase, uintptr_t imgEnd,
    size_t* outOffs, int* outHops)
{
    __try {
        for (int maxD = 1; maxD <= 4; ++maxD) {
            int budget = 5000;
            ID3D12Resource* hit = SearchD3D12ResourceRec(reinterpret_cast<uintptr_t>(root), 0, maxD, expectedVtbl,
                expectedW, expectedH, imgBase, imgEnd, outOffs, outHops, &budget);
            if (hit) return hit;
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
    return nullptr;
}

static void EnsureD3D12Tex2DVtblCaptured(ID3D12Device* dev) {
    if (g_d3d12Tex2DVtbl || !dev) return;
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC td{};
    td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    td.Width = 1;
    td.Height = 1;
    td.DepthOrArraySize = 1;
    td.MipLevels = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    ID3D12Resource* tmp = nullptr;
    if (SUCCEEDED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &td,
        D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&tmp))) && tmp)
    {
        g_d3d12Tex2DVtbl = *reinterpret_cast<void* const*>(tmp);
        tmp->Release();
    }
}

static bool IsExpectedTextureObjSEH(const SDK::UObject* obj, const char* expectedName, size_t expectedLen) {
    if (!obj || !IsLikelyValidUObjectPtr(obj) || !g_gobjects) return false;
    __try {
        if (!IsReadableMemory(obj, sizeof(SDK::UObject))) return false;
        const int32_t idx = obj->Index;
        if (!IsUObjectAliveNoPE(obj, idx)) return false;
        if (expectedName && expectedLen > 0) {
            if (g_namePool) {
                if (!FNameEquals(obj->Name, expectedName, expectedLen)) return false;
            }
            else if (g_gobjectsMatchedStatic) {
                return false;
            }
        }
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool TryGetResourceDescSEH(ID3D12Resource* res, D3D12_RESOURCE_DESC& outDesc) {
    if (!res || !IsReadableMemory(res, 8)) return false;
    __try {
        outDesc = res->GetDesc();
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool EnsureUeTexturePreview(const std::string& assetPath,
    ImTextureID& outTexId, float& outW, float& outH)
{
    outTexId = static_cast<ImTextureID>(0);
    outW = 0.0f;
    outH = 0.0f;
    if (assetPath.empty()) return false;

    // 1. Check our standalone GPU SRV ring cache (completely owned by our mod)
    for (UINT i = 0; i < kUeTexRingSize; ++i) {
        if (g_ueTexRing[i].tex && g_ueTexRing[i].gpuHandle.ptr && g_ueTexRing[i].key == assetPath) {
            outTexId = static_cast<ImTextureID>(g_ueTexRing[i].gpuHandle.ptr);
            outW = static_cast<float>(g_ueTexRing[i].width);
            outH = static_cast<float>(g_ueTexRing[i].height);
            return true;
        }
    }

    ID3D12Device* dev = g_d3dDevice.load(std::memory_order_acquire);
    ID3D12CommandQueue* queue = g_cmdQueue.load(std::memory_order_acquire);
    if (!dev || !queue || !g_srvHeap) return false;
    EnsureD3D12Tex2DVtblCaptured(dev);
    if (!g_d3d12Tex2DVtbl) return false;

    std::string expectedObjName;
    if (const size_t dotPos = assetPath.rfind('.'); dotPos != std::string::npos && dotPos + 1 < assetPath.size()) {
        expectedObjName = assetPath.substr(dotPos + 1);
    }
    else if (const size_t slashPos = assetPath.rfind('/'); slashPos != std::string::npos && slashPos + 1 < assetPath.size()) {
        expectedObjName = assetPath.substr(slashPos + 1);
    }
    auto isExpectedTextureObj = [&](SDK::UObject* obj) -> bool {
        return IsExpectedTextureObjSEH(obj, expectedObjName.c_str(), expectedObjName.size());
        };

    // 2. Check if Game Thread has loaded this asset yet, otherwise request it
    SDK::UObject* loadedObj = nullptr;
    uint32_t expectedW = 0, expectedH = 0;
    uint64_t loadedMs = 0;
    bool alreadyFailed = false;
    {
        std::lock_guard<std::mutex> lock(g_ueTexReqMutex);
        if (g_ueTexLoadedPath == assetPath) {
            loadedObj = g_ueTexLoadedObj;
            expectedW = g_ueTexLoadedW;
            expectedH = g_ueTexLoadedH;
            loadedMs = g_ueTexLoadedMs;
            alreadyFailed = g_ueTexLoadedFailed;
            if (!alreadyFailed && !isExpectedTextureObj(loadedObj)) {
                // Previously copied, GC'd, or recycled by UE5 for another UObject -> re-request cleanly
                g_ueTexLoadedPath.clear();
                g_ueTexLoadedObj = nullptr;
                g_ueTexReqPath = assetPath;
                g_ueTexReqPending.store(true, std::memory_order_release);
                return false;
            }
        }
        else {
            g_ueTexReqPath = assetPath;
            g_ueTexReqPending.store(true, std::memory_order_release);
            return false;
        }
    }
    if (alreadyFailed || !isExpectedTextureObj(loadedObj)) return false;

    // Give UE5's Render Thread / Copy Queue ~120 ms to finish uploading the texture into VRAM
    const uint64_t elapsedMs = GetTickCount64() - loadedMs;
    if (elapsedMs < 120) return false;

    // Re-verify after the 120 ms wait in case UE5 GC recycled the UObject pointer during a character swap
    if (!isExpectedTextureObj(loadedObj)) {
        std::lock_guard<std::mutex> lock(g_ueTexReqMutex);
        if (g_ueTexLoadedPath == assetPath) {
            g_ueTexLoadedPath.clear();
            g_ueTexLoadedObj = nullptr;
            g_ueTexReqPath = assetPath;
            g_ueTexReqPending.store(true, std::memory_order_release);
        }
        return false;
    }

    // 3. Resolve UE5's exact source ID3D12Resource* (must have Flags==0 and sampled color/BC format)
    const uintptr_t imgBase = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(imgBase);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(imgBase + dos->e_lfanew);
    const uintptr_t imgEnd = imgBase + nt->OptionalHeader.SizeOfImage;

    ID3D12Resource* srcRes = TryFollowD3D12ChainSEH(loadedObj, &g_ueTexD3DChain, g_d3d12Tex2DVtbl, expectedW, expectedH, imgBase, imgEnd);
    if (!srcRes && (!g_ueTexD3DChain.found || elapsedMs >= 400)) {
        size_t offs[4]{};
        int hops = 0;
        srcRes = SearchD3D12ResourceSEH(loadedObj, g_d3d12Tex2DVtbl, expectedW, expectedH, imgBase, imgEnd, offs, &hops);
        if (srcRes) {
            g_ueTexD3DChain.found = true;
            g_ueTexD3DChain.hops = hops;
            for (int h = 0; h < 4; ++h) g_ueTexD3DChain.offs[h] = offs[h];
            D3D12_RESOURCE_DESC d{};
            if (TryGetResourceDescSEH(srcRes, d)) {
                DebugLog("[UE_THUMB] Resolved UTexture2D->ID3D12Resource chain: hops=%d offs=[0x%zX,0x%zX,0x%zX,0x%zX] (%llux%u mips=%u fmt=%u flags=0x%X exp=%ux%u)",
                    hops, offs[0], offs[1], offs[2], offs[3],
                    static_cast<unsigned long long>(d.Width), d.Height,
                    static_cast<unsigned>(d.MipLevels), static_cast<unsigned>(d.Format), static_cast<unsigned>(d.Flags),
                    expectedW, expectedH);
            }
        }
    }
    if (!srcRes) {
        if (elapsedMs >= 1500) {
            // Re-request cleanly if streaming/GC prevented GPU upload so hover never stays stuck blank
            std::lock_guard<std::mutex> lock(g_ueTexReqMutex);
            if (g_ueTexLoadedPath == assetPath) {
                g_ueTexLoadedPath.clear();
                g_ueTexLoadedObj = nullptr;
                g_ueTexReqPath = assetPath;
                g_ueTexReqPending.store(true, std::memory_order_release);
            }
        }
        return false;
    }

    // 4. Allocate our OWN standalone committed Texture2D in VRAM and GPU-copy subresource 0 into it.
    //    We NEVER alias or AddRef UE5's placed resource, so UE5 GC/heap reuse can never corrupt or crash ImGui.
    D3D12_RESOURCE_DESC srcDesc{};
    if (!TryGetResourceDescSEH(srcRes, srcDesc)) return false;
    const DXGI_FORMAT srvFmt = MakeSrvFormatFromResourceFormat(srcDesc.Format);
    if (srvFmt == DXGI_FORMAT_UNKNOWN || srcDesc.Width < 32 || srcDesc.Height < 32) return false;

    D3D12_HEAP_PROPERTIES defaultHeap{};
    defaultHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC dstDesc{};
    dstDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    dstDesc.Width = srcDesc.Width;
    dstDesc.Height = srcDesc.Height;
    dstDesc.DepthOrArraySize = 1;
    dstDesc.MipLevels = 1;
    dstDesc.Format = srvFmt;
    dstDesc.SampleDesc.Count = 1;
    dstDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;

    ID3D12Resource* dstTex = nullptr;
    if (FAILED(dev->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &dstDesc,
        D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&dstTex))) || !dstTex)
    {
        return false;
    }

    ID3D12CommandAllocator* cpAlloc = nullptr;
    ID3D12GraphicsCommandList* cpList = nullptr;
    ID3D12Fence* cpFence = nullptr;
    HANDLE cpEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    bool copied = false;
    if (cpEvent &&
        SUCCEEDED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&cpAlloc))) &&
        SUCCEEDED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, cpAlloc, nullptr, IID_PPV_ARGS(&cpList))) &&
        SUCCEEDED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&cpFence))))
    {
        D3D12_TEXTURE_COPY_LOCATION dstLoc{};
        dstLoc.pResource = dstTex;
        dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dstLoc.SubresourceIndex = 0;

        D3D12_TEXTURE_COPY_LOCATION srcLoc{};
        srcLoc.pResource = srcRes;
        srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        srcLoc.SubresourceIndex = 0;

        cpList->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);

        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = dstTex;
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        cpList->ResourceBarrier(1, &barrier);

        if (SUCCEEDED(cpList->Close())) {
            ID3D12CommandList* lists[] = { cpList };
            queue->ExecuteCommandLists(1, lists);
            if (SUCCEEDED(queue->Signal(cpFence, 1))) {
                if (cpFence->GetCompletedValue() < 1) {
                    cpFence->SetEventOnCompletion(1, cpEvent);
                    WaitForSingleObject(cpEvent, 2000);
                }
                copied = (cpFence->GetCompletedValue() >= 1);
            }
        }
    }

    if (cpFence) cpFence->Release();
    if (cpList)  cpList->Release();
    if (cpAlloc) cpAlloc->Release();
    if (cpEvent) CloseHandle(cpEvent);

    const bool stillValidObj = isExpectedTextureObj(loadedObj);

    // Release our temporary reference to UE5's UObject immediately
    {
        std::lock_guard<std::mutex> lock(g_ueTexReqMutex);
        if (g_ueTexLoadedPath == assetPath) {
            g_ueTexLoadedObj = nullptr;
            if (!copied || !stillValidObj) {
                g_ueTexLoadedPath.clear();
            }
        }
    }

    if (!copied || !stillValidObj) {
        dstTex->Release();
        return false;
    }

    // 5. Create SRV on OUR standalone dstTex in g_ueTexRing
    const UINT slotIdx = g_ueTexRingCursor;
    g_ueTexRingCursor = (g_ueTexRingCursor + 1) % kUeTexRingSize;

    auto& slot = g_ueTexRing[slotIdx];
    if (slot.tex) {
        slot.tex->Release();
        slot.tex = nullptr;
    }

    const UINT descIdx = 1 + kThumbRingSize + slotIdx;
    const UINT incSize = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    D3D12_CPU_DESCRIPTOR_HANDLE cpuH = g_srvHeap->GetCPUDescriptorHandleForHeapStart();
    D3D12_GPU_DESCRIPTOR_HANDLE gpuH = g_srvHeap->GetGPUDescriptorHandleForHeapStart();
    cpuH.ptr += static_cast<SIZE_T>(descIdx) * incSize;
    gpuH.ptr += static_cast<UINT64>(descIdx) * incSize;

    D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
    srvDesc.Format = srvFmt;
    srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srvDesc.Texture2D.MostDetailedMip = 0;
    srvDesc.Texture2D.MipLevels = 1;

    dev->CreateShaderResourceView(dstTex, &srvDesc, cpuH);

    slot.key = assetPath;
    slot.tex = dstTex;
    slot.width = static_cast<UINT>(srcDesc.Width);
    slot.height = srcDesc.Height;
    slot.gpuHandle = gpuH;

    outTexId = static_cast<ImTextureID>(gpuH.ptr);
    outW = static_cast<float>(slot.width);
    outH = static_cast<float>(slot.height);
    return true;
}

static bool DecodeJpegToRgbaWic(const uint8_t* jpgData, size_t jpgLen, UINT& outW, UINT& outH, std::vector<uint8_t>& outRgba) {
    outW = 0;
    outH = 0;
    outRgba.clear();
    if (!jpgData || jpgLen < 16) return false;

    const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool didCoInit = SUCCEEDED(hrCo);

    IWICImagingFactory* factory = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory2, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    if (FAILED(hr) || !factory) {
        hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    }
    if (FAILED(hr) || !factory) {
        if (didCoInit) CoUninitialize();
        return false;
    }

    bool ok = false;
    IWICStream* stream = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* converter = nullptr;

    if (SUCCEEDED(factory->CreateStream(&stream)) && stream &&
        SUCCEEDED(stream->InitializeFromMemory(const_cast<BYTE*>(jpgData), static_cast<DWORD>(jpgLen))) &&
        SUCCEEDED(factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) && decoder &&
        SUCCEEDED(decoder->GetFrame(0, &frame)) && frame)
    {
        UINT w = 0, h = 0;
        if (SUCCEEDED(frame->GetSize(&w, &h)) && w > 0 && h > 0 && w <= 2048 && h <= 2048 &&
            SUCCEEDED(factory->CreateFormatConverter(&converter)) && converter &&
            SUCCEEDED(converter->Initialize(frame, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)))
        {
            const UINT stride = w * 4;
            outRgba.resize(static_cast<size_t>(stride) * h);
            if (SUCCEEDED(converter->CopyPixels(nullptr, stride, static_cast<UINT>(outRgba.size()), outRgba.data()))) {
                outW = w;
                outH = h;
                ok = true;
            }
            else {
                outRgba.clear();
            }
        }
    }

    if (converter) converter->Release();
    if (frame)     frame->Release();
    if (decoder)   decoder->Release();
    if (stream)    stream->Release();
    factory->Release();
    if (didCoInit) CoUninitialize();
    return ok;
}

static bool EnsureSlotThumbnailPreview(int32_t bankId, int32_t subSlot, ImTextureID& outTexId, float& outW, float& outH) {
    outTexId = static_cast<ImTextureID>(0);
    outW = 0.0f;
    outH = 0.0f;
    if (bankId < 0 || bankId >= 64 || subSlot < 0 || subSlot >= kMaxCustomSlots) return false;

    if (g_thumbCacheDirty.exchange(false, std::memory_order_acq_rel)) {
        g_thumbCachedKey = -1;
        g_thumbCachedOk = false;
    }

    const int64_t key = (static_cast<int64_t>(bankId) << 8) | static_cast<int64_t>(subSlot);
    if (key == g_thumbCachedKey) {
        if (!g_thumbCachedOk || g_thumbActiveSlotIdx < 0 || g_thumbActiveSlotIdx >= static_cast<int>(kThumbRingSize)) return false;
        const auto& s = g_thumbRing[g_thumbActiveSlotIdx];
        if (!s.tex || !s.gpuHandle.ptr) return false;
        outTexId = static_cast<ImTextureID>(s.gpuHandle.ptr);
        outW = static_cast<float>(s.width);
        outH = static_cast<float>(s.height);
        return true;
    }

    g_thumbCachedKey = key;
    g_thumbCachedOk = false;

    ID3D12Device* dev = g_d3dDevice.load(std::memory_order_acquire);
    ID3D12CommandQueue* queue = g_cmdQueue.load(std::memory_order_acquire);
    if (!dev || !queue || !g_srvHeap) return false;

    std::vector<uint8_t> jpgBytes;
    if (!CopySlotThumbnailJpeg(bankId, subSlot, jpgBytes)) return false;

    UINT w = 0, h = 0;
    std::vector<uint8_t> rgba;
    if (!DecodeJpegToRgbaWic(jpgBytes.data(), jpgBytes.size(), w, h, rgba)) return false;

    const UINT rowPitch = (w * 4 + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);
    const UINT64 uploadSize = static_cast<UINT64>(rowPitch) * h;

    D3D12_HEAP_PROPERTIES defaultHeap{};
    defaultHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC texDesc{};
    texDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    texDesc.Width = w;
    texDesc.Height = h;
    texDesc.DepthOrArraySize = 1;
    texDesc.MipLevels = 1;
    texDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texDesc.SampleDesc.Count = 1;
    texDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;

    ID3D12Resource* texRes = nullptr;
    if (FAILED(dev->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &texDesc,
        D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&texRes))) || !texRes)
    {
        return false;
    }

    D3D12_HEAP_PROPERTIES uploadHeap{};
    uploadHeap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC upDesc{};
    upDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    upDesc.Width = uploadSize;
    upDesc.Height = 1;
    upDesc.DepthOrArraySize = 1;
    upDesc.MipLevels = 1;
    upDesc.Format = DXGI_FORMAT_UNKNOWN;
    upDesc.SampleDesc.Count = 1;
    upDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    ID3D12Resource* uploadBuf = nullptr;
    if (FAILED(dev->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &upDesc,
        D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&uploadBuf))) || !uploadBuf)
    {
        texRes->Release();
        return false;
    }

    void* mapped = nullptr;
    D3D12_RANGE readRange{ 0, 0 };
    if (SUCCEEDED(uploadBuf->Map(0, &readRange, &mapped)) && mapped) {
        auto* dst = static_cast<uint8_t*>(mapped);
        for (UINT y = 0; y < h; ++y) {
            std::memcpy(dst + static_cast<size_t>(y) * rowPitch, rgba.data() + static_cast<size_t>(y) * w * 4, static_cast<size_t>(w) * 4);
        }
        uploadBuf->Unmap(0, nullptr);
    }
    else {
        uploadBuf->Release();
        texRes->Release();
        return false;
    }

    ID3D12CommandAllocator* upAlloc = nullptr;
    ID3D12GraphicsCommandList* upList = nullptr;
    ID3D12Fence* upFence = nullptr;
    HANDLE upEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    bool uploaded = false;
    if (upEvent &&
        SUCCEEDED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&upAlloc))) &&
        SUCCEEDED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, upAlloc, nullptr, IID_PPV_ARGS(&upList))) &&
        SUCCEEDED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&upFence))))
    {
        D3D12_TEXTURE_COPY_LOCATION dstLoc{};
        dstLoc.pResource = texRes;
        dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dstLoc.SubresourceIndex = 0;

        D3D12_TEXTURE_COPY_LOCATION srcLoc{};
        srcLoc.pResource = uploadBuf;
        srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        srcLoc.PlacedFootprint.Offset = 0;
        srcLoc.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        srcLoc.PlacedFootprint.Footprint.Width = w;
        srcLoc.PlacedFootprint.Footprint.Height = h;
        srcLoc.PlacedFootprint.Footprint.Depth = 1;
        srcLoc.PlacedFootprint.Footprint.RowPitch = rowPitch;

        upList->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);

        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = texRes;
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        upList->ResourceBarrier(1, &barrier);

        if (SUCCEEDED(upList->Close())) {
            ID3D12CommandList* lists[] = { upList };
            queue->ExecuteCommandLists(1, lists);
            if (SUCCEEDED(queue->Signal(upFence, 1))) {
                if (upFence->GetCompletedValue() < 1) {
                    upFence->SetEventOnCompletion(1, upEvent);
                    WaitForSingleObject(upEvent, 2000);
                }
                uploaded = (upFence->GetCompletedValue() >= 1);
            }
        }
    }

    if (upFence) upFence->Release();
    if (upList)  upList->Release();
    if (upAlloc) upAlloc->Release();
    if (upEvent) CloseHandle(upEvent);
    uploadBuf->Release();

    if (!uploaded) {
        texRes->Release();
        return false;
    }

    const UINT ringIdx = g_thumbRingCursor;
    g_thumbRingCursor = (g_thumbRingCursor + 1) % kThumbRingSize;
    if (g_thumbRing[ringIdx].tex) {
        g_thumbRing[ringIdx].tex->Release();
        g_thumbRing[ringIdx].tex = nullptr;
    }

    const UINT srvInc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    D3D12_CPU_DESCRIPTOR_HANDLE cpuH = g_srvHeap->GetCPUDescriptorHandleForHeapStart();
    D3D12_GPU_DESCRIPTOR_HANDLE gpuH = g_srvHeap->GetGPUDescriptorHandleForHeapStart();
    cpuH.ptr += static_cast<SIZE_T>(1 + ringIdx) * srvInc;
    gpuH.ptr += static_cast<UINT64>(1 + ringIdx) * srvInc;

    D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
    srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srvDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Texture2D.MipLevels = 1;
    dev->CreateShaderResourceView(texRes, &srvDesc, cpuH);

    g_thumbRing[ringIdx].tex = texRes;
    g_thumbRing[ringIdx].width = w;
    g_thumbRing[ringIdx].height = h;
    g_thumbRing[ringIdx].gpuHandle = gpuH;
    g_thumbActiveSlotIdx = static_cast<int>(ringIdx);
    g_thumbCachedOk = true;

    outTexId = static_cast<ImTextureID>(gpuH.ptr);
    outW = static_cast<float>(w);
    outH = static_cast<float>(h);
    return true;
}

static void ShutdownImGuiDX12() {
    std::lock_guard<std::recursive_mutex> lock(g_imguiMutex);
    ReleaseThumbnailPreviewTextures();
    if (g_imguiInit.exchange(false, std::memory_order_acq_rel)) {
        ImGui_ImplDX12_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
    }
    ReleaseRenderTargets();
    for (auto& f : g_frames) {
        if (f.allocator) { f.allocator->Release(); f.allocator = nullptr; }
    }
    g_frames.clear();
    if (g_cmdList) { g_cmdList->Release();    g_cmdList = nullptr; }
    if (g_rtvHeap) { g_rtvHeap->Release();    g_rtvHeap = nullptr; }
    if (g_srvHeap) { g_srvHeap->Release();    g_srvHeap = nullptr; }
    if (g_fence) { g_fence->Release();      g_fence = nullptr; }
    if (g_fenceEvent) { CloseHandle(g_fenceEvent); g_fenceEvent = nullptr; }
    g_swapChain = nullptr;
    g_recreateTargets = false;
    g_reinitImGui = false;
}

static bool InitImGuiDX12(IDXGISwapChain3* swapChain) {
    if (g_initTries >= 12) return false;
    ++g_initTries;

    ID3D12Device* dev = g_d3dDevice.load(std::memory_order_acquire);
    ID3D12CommandQueue* queue = g_cmdQueue.load(std::memory_order_acquire);
    if (!dev || !queue || !swapChain) return false;

    DXGI_SWAP_CHAIN_DESC desc{};
    if (FAILED(swapChain->GetDesc(&desc)) || !desc.OutputWindow || desc.BufferCount == 0) return false;

    g_imguiHwnd = desc.OutputWindow;
    g_gameHwndFast.store(g_imguiHwnd, std::memory_order_release);
    g_swapChain = swapChain;
    g_numFramesInFlight = desc.BufferCount;
    g_rtvFormat = desc.BufferDesc.Format;

    D3D12_DESCRIPTOR_HEAP_DESC rtvDesc{};
    rtvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtvDesc.NumDescriptors = g_numFramesInFlight;
    if (FAILED(dev->CreateDescriptorHeap(&rtvDesc, IID_PPV_ARGS(&g_rtvHeap)))) {
        ShutdownImGuiDX12();
        return false;
    }

    D3D12_DESCRIPTOR_HEAP_DESC srvDesc{};
    srvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    srvDesc.NumDescriptors = 1 + kThumbRingSize + kUeTexRingSize;
    srvDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(dev->CreateDescriptorHeap(&srvDesc, IID_PPV_ARGS(&g_srvHeap)))) {
        ShutdownImGuiDX12();
        return false;
    }

    g_frames.resize(g_numFramesInFlight);
    for (UINT i = 0; i < g_numFramesInFlight; ++i) {
        if (FAILED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&g_frames[i].allocator)))) {
            ShutdownImGuiDX12();
            return false;
        }
    }

    if (FAILED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_frames[0].allocator, nullptr, IID_PPV_ARGS(&g_cmdList)))) {
        ShutdownImGuiDX12();
        return false;
    }
    g_cmdList->Close();

    if (FAILED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_fence)))) {
        ShutdownImGuiDX12();
        return false;
    }
    g_fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!g_fenceEvent || !CreateRenderTargets(swapChain)) {
        ShutdownImGuiDX12();
        return false;
    }

    std::lock_guard<std::recursive_mutex> lock(g_imguiMutex);
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    ImGui::StyleColorsDark();

    if (!ImGui_ImplWin32_Init(g_imguiHwnd)) {
        ShutdownImGuiDX12();
        return false;
    }

#if IMGUI_VERSION_NUM >= 19160
    ImGui_ImplDX12_InitInfo initInfo{};
    initInfo.Device = dev;
    initInfo.CommandQueue = queue;
    initInfo.NumFramesInFlight = static_cast<int>(g_numFramesInFlight);
    initInfo.RTVFormat = g_rtvFormat;
    initInfo.SrvDescriptorHeap = g_srvHeap;
    initInfo.LegacySingleSrvCpuDescriptor = g_srvHeap->GetCPUDescriptorHandleForHeapStart();
    initInfo.LegacySingleSrvGpuDescriptor = g_srvHeap->GetGPUDescriptorHandleForHeapStart();
    if (!ImGui_ImplDX12_Init(&initInfo)) {
        ShutdownImGuiDX12();
        return false;
    }
#else
    if (!ImGui_ImplDX12_Init(dev, static_cast<int>(g_numFramesInFlight), g_rtvFormat, g_srvHeap,
        g_srvHeap->GetCPUDescriptorHandleForHeapStart(),
        g_srvHeap->GetGPUDescriptorHandleForHeapStart())) {
        ShutdownImGuiDX12();
        return false;
    }
#endif

    g_imguiInit.store(true, std::memory_order_release);
    DebugLog("[DX12] ImGui initialized cleanly (buffers=%u, fmt=%u)", g_numFramesInFlight, static_cast<unsigned>(g_rtvFormat));
    return true;
}

// ------------------------- Overlay UI Rendering -------------------------

static bool AnyOverlayUiOpen() {
    return g_menuOpen.load(std::memory_order_relaxed) ||
        g_firstTimeSetupOpen.load(std::memory_order_relaxed) ||
        g_updatePopupOpen.load(std::memory_order_relaxed);
}

static void HelpMarker(const char* desc) {
    ImGui::TextDisabled("(?)");
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 35.0f);
        ImGui::TextUnformatted(desc);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

static void TextLink(const char* label, const char* url) {
    const ImVec4 linkCol = ImVec4(0.40f, 0.72f, 1.00f, 1.00f);
    const ImVec4 hoverCol = ImVec4(0.60f, 0.85f, 1.00f, 1.00f);

    ImGui::TextColored(linkCol, "%s", label);
    if (ImGui::IsItemHovered()) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        const ImVec2 min = ImGui::GetItemRectMin();
        const ImVec2 max = ImGui::GetItemRectMax();
        ImGui::GetWindowDrawList()->AddLine(
            ImVec2(min.x, max.y),
            ImVec2(max.x, max.y),
            ImGui::GetColorU32(hoverCol)
        );
        ImGui::BeginTooltip();
        ImGui::TextUnformatted(url);
        ImGui::EndTooltip();
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            g_pendingShellUrl = url;
        }
    }
}

static std::string FormatHeldModifiers(int mods) {
    std::string s;
    if (mods & (MOD_LCTRL | MOD_RCTRL))   s += "Ctrl + ";
    if (mods & (MOD_LSHIFT | MOD_RSHIFT)) s += "Shift + ";
    if (mods & (MOD_LALT | MOD_RALT))     s += "Alt + ";
    return s;
}

static void PositionBadgeWindow(
    const ImGuiIO& io,
    BadgeAnchor anchor,
    int slot,
    float slotStride,
    int& customX,
    int& customY,
    bool draggableNow,
    bool& applyCustomPosOnce
) {
    constexpr float kMargin = 12.0f;
    const float maxX = (std::max)(0.0f, io.DisplaySize.x - 40.0f);
    const float maxY = (std::max)(0.0f, io.DisplaySize.y - 20.0f);
    if (anchor == BadgeAnchor::Custom) {
        if (customX < 0 || customY < 0) {
            customX = static_cast<int>(kMargin);
            customY = static_cast<int>(std::clamp(io.DisplaySize.y - 52.0f, kMargin, (std::max)(kMargin, maxY)));
            applyCustomPosOnce = true;
        }
        if (!draggableNow || applyCustomPosOnce) {
            const float cx = std::clamp(static_cast<float>(customX), 0.0f, maxX);
            const float cy = std::clamp(static_cast<float>(customY), 0.0f, maxY);
            ImGui::SetNextWindowPos(ImVec2(cx, cy), ImGuiCond_Always, ImVec2(0.0f, 0.0f));
            applyCustomPosOnce = false;
        }
        return;
    }

    const float stackOffset = static_cast<float>(slot) * slotStride;
    ImVec2 pos{};
    ImVec2 pivot{};
    switch (anchor) {
    case BadgeAnchor::BottomLeft:
        pos = ImVec2(kMargin, io.DisplaySize.y - kMargin - stackOffset);
        pivot = ImVec2(0.0f, 1.0f);
        break;
    case BadgeAnchor::BottomRight:
        pos = ImVec2(io.DisplaySize.x - kMargin, io.DisplaySize.y - kMargin - stackOffset);
        pivot = ImVec2(1.0f, 1.0f);
        break;
    case BadgeAnchor::TopLeft:
        pos = ImVec2(kMargin, kMargin + stackOffset);
        pivot = ImVec2(0.0f, 0.0f);
        break;
    case BadgeAnchor::TopRight:
        pos = ImVec2(io.DisplaySize.x - kMargin, kMargin + stackOffset);
        pivot = ImVec2(1.0f, 0.0f);
        break;
    default:
        break;
    }
    ImGui::SetNextWindowPos(pos, ImGuiCond_Always, pivot);
}

struct ChangelogSegment {
    bool isLink = false;
    std::string text;
    std::string url;
};

static std::vector<ChangelogSegment> ParseChangelogSegments(const std::string& raw) {
    std::vector<ChangelogSegment> out;
    size_t pos = 0;

    while (pos < raw.size()) {
        const size_t openBracket = raw.find('[', pos);
        if (openBracket == std::string::npos) {
            out.push_back({ false, raw.substr(pos), {} });
            break;
        }

        const size_t closeBracket = raw.find(']', openBracket + 1);
        if (closeBracket == std::string::npos) {
            out.push_back({ false, raw.substr(pos), {} });
            break;
        }

        const bool hasParen = (closeBracket + 1 < raw.size() && raw[closeBracket + 1] == '(');
        const size_t closeParen = hasParen ? raw.find(')', closeBracket + 2) : std::string::npos;

        if (!hasParen || closeParen == std::string::npos) {
            out.push_back({ false, raw.substr(pos, closeBracket - pos + 1), {} });
            pos = closeBracket + 1;
            continue;
        }

        if (openBracket > pos) {
            out.push_back({ false, raw.substr(pos, openBracket - pos), {} });
        }

        const std::string label = raw.substr(openBracket + 1, closeBracket - (openBracket + 1));
        const std::string url = raw.substr(closeBracket + 2, closeParen - (closeBracket + 2));
        if (!label.empty() && IsHttpOrHttpsUrl(url, kIsTestBuild)) {
            out.push_back({ true, label, url });
        }
        else {
            out.push_back({ false, raw.substr(openBracket, closeParen - openBracket + 1), {} });
        }

        pos = closeParen + 1;
    }

    return out;
}

static void DrawChangelogWithLinks(const std::string& rawChangelog, float wrapWidth) {
    static std::string s_cachedRawChangelog;
    static std::vector<ChangelogSegment> s_cachedSegments;
    if (rawChangelog != s_cachedRawChangelog) {
        s_cachedSegments = ParseChangelogSegments(rawChangelog);
        s_cachedRawChangelog = rawChangelog;
    }

    const float maxRight = ImGui::GetCursorPosX() + wrapWidth;
    const float leftPad = ImGui::GetStyle().WindowPadding.x;
    int idCounter = 0;

    for (const auto& seg : s_cachedSegments) {
        if (!seg.isLink) {
            const char* base = seg.text.data();
            const size_t textLen = seg.text.size();
            size_t lineStart = 0;
            while (lineStart <= textLen) {
                const size_t nl = seg.text.find('\n', lineStart);
                const bool hasNewline = (nl != std::string::npos);
                const size_t lineEnd = hasNewline ? nl : textLen;

                size_t wordStart = lineStart;
                while (wordStart < lineEnd) {
                    size_t spacePos = seg.text.find(' ', wordStart);
                    if (spacePos == std::string::npos || spacePos >= lineEnd) {
                        spacePos = lineEnd;
                    }
                    else {
                        ++spacePos;
                    }

                    const char* tokBegin = base + wordStart;
                    const char* tokEnd = base + spacePos;
                    const float tokenW = ImGui::CalcTextSize(tokBegin, tokEnd).x;
                    if (ImGui::GetCursorPosX() > leftPad &&
                        ImGui::GetCursorPosX() + tokenW > maxRight) {
                        ImGui::NewLine();
                    }

                    ImGui::PushID(idCounter++);
                    ImGui::TextUnformatted(tokBegin, tokEnd);
                    ImGui::PopID();
                    ImGui::SameLine(0.0f, 0.0f);

                    wordStart = spacePos;
                }

                if (hasNewline) {
                    ImGui::NewLine();
                    lineStart = nl + 1;
                }
                else {
                    break;
                }
            }
        }
        else {
            const float linkW = ImGui::CalcTextSize(seg.text.c_str()).x;
            if (ImGui::GetCursorPosX() > leftPad &&
                ImGui::GetCursorPosX() + linkW > maxRight) {
                ImGui::NewLine();
            }

            ImGui::PushID(idCounter++);
            TextLink(seg.text.c_str(), seg.url.c_str());
            ImGui::PopID();
            ImGui::SameLine(0.0f, 0.0f);
        }
    }

    ImGui::NewLine();
}

static void DrawGoldStar(ImVec2 c, float r) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 col = IM_COL32(255, 210, 60, 255);
    const float rInner = r * 0.42f;
    ImVec2 pts[10];
    for (int i = 0; i < 10; ++i) {
        const float ang = -1.5707963f + static_cast<float>(i) * 0.6283185f;
        const float rad = (i % 2 == 0) ? r : rInner;
        pts[i] = ImVec2(c.x + std::cos(ang) * rad, c.y + std::sin(ang) * rad);
    }
    for (int i = 0; i < 10; ++i) {
        dl->AddTriangleFilled(c, pts[i], pts[(i + 1) % 10], col);
    }
}

static void DrawOverlayUI() {
    ImGuiIO& io = ImGui::GetIO();
    const bool menuOpen = g_menuOpen.load(std::memory_order_acquire);
    const bool setupOpen = g_firstTimeSetupOpen.load(std::memory_order_relaxed);
    const bool updatePopupOpen = g_updatePopupOpen.load(std::memory_order_relaxed);
    const bool validDisplaySize = (io.DisplaySize.x >= 100.0f && io.DisplaySize.y >= 100.0f);
    io.MouseDrawCursor = (menuOpen || setupOpen || updatePopupOpen);
    const char* displayModTitle = kIsTestBuild
        ? "Tekken 8 Custom Title Screen [TEST]"
        : kModDisplayName;

    const bool justOpened = (menuOpen && !g_wasMenuOpen);
    if (menuOpen != g_wasMenuOpen) {
        g_applyBadgeCustomPosOnce = true;
        g_applyToastCustomPosOnce = true;
        if (!menuOpen && (g_badgePosDirty || g_toastPosDirty)) {
            RequestConfigSave();
            g_badgePosDirty = false;
            g_toastPosDirty = false;
        }
        g_wasMenuOpen = menuOpen;
    }
    g_wasSetupOpen = setupOpen;
    g_wasUpdatePopupOpen = updatePopupOpen;

    if (justOpened) {
        g_pendingSaveWatcherRefresh.store(true, std::memory_order_release);
    }

    Config snap;
    {
        std::lock_guard<std::mutex> lock(g_cfgMutex);
        snap = g_cfg;
    }

    const float slotStride = ImGui::GetTextLineHeight() + ImGui::GetStyle().WindowPadding.y * 2.0f + 8.0f;

    // Consume new status toast event
    const uint64_t currentToastSeq = g_statusToastSeq.load(std::memory_order_acquire);
    if (currentToastSeq != g_lastHandledToastSeq) {
        g_lastHandledToastSeq = currentToastSeq;
        if (snap.showStatusToast) {
            g_toastStartTick = GetTickCount64();
            g_toastActive = true;
            if (snap.statusToastAnchor == static_cast<int>(StatusToastAnchor::SameAsStartupBadge)) {
                g_badgeExpired = true;
            }
        }
    }

    // 1. Startup confirmation badge (cooperative auto-stacking + draggable preview when menu is open)
    float badgeAlpha = 1.0f;
    if (snap.showStartupBadge && !g_badgeExpired) {
        const ULONGLONG now = GetTickCount64();
        if (g_badgeStartTick == 0) g_badgeStartTick = now;
        const ULONGLONG totalMs = static_cast<ULONGLONG>(std::clamp(snap.startupBadgeSeconds, 1, 15)) * 1000ULL;
        const ULONGLONG elapsed = now - g_badgeStartTick;
        if (elapsed >= totalMs) {
            g_badgeExpired = true;
        }
        else if (totalMs - elapsed < 1000ULL) {
            badgeAlpha = static_cast<float>(totalMs - elapsed) / 1000.0f;
        }
    }

    const bool toastSharesBadgePos = (snap.statusToastAnchor == static_cast<int>(StatusToastAnchor::SameAsStartupBadge));
    const bool showBadgePreview = menuOpen && snap.showStartupBadge && !(g_toastActive && toastSharesBadgePos);
    const bool showBadge = snap.showStartupBadge && (!g_badgeExpired || showBadgePreview);
    if (showBadgePreview) badgeAlpha = 1.0f;

    if (showBadge) {
        const auto anchor = static_cast<BadgeAnchor>(snap.badgeAnchor);
        const bool isCustom = (anchor == BadgeAnchor::Custom);
        const bool draggableNow = isCustom && menuOpen;

        int slot = 0;
        if (isCustom) ReleaseBadgeSlot();
        else slot = AcquireBadgeSlot(snap.badgeAnchor);

        int badgeX = snap.badgeCustomX;
        int badgeY = snap.badgeCustomY;
        if (validDisplaySize) {
            PositionBadgeWindow(io, anchor, slot, slotStride,
                badgeX, badgeY, draggableNow, g_applyBadgeCustomPosOnce);
            if (badgeX != snap.badgeCustomX || badgeY != snap.badgeCustomY) {
                {
                    std::lock_guard<std::mutex> lock(g_cfgMutex);
                    g_cfg.badgeCustomX = badgeX;
                    g_cfg.badgeCustomY = badgeY;
                }
                snap.badgeCustomX = badgeX;
                snap.badgeCustomY = badgeY;
            }
        }

        ImGuiWindowFlags badgeFlags =
            ImGuiWindowFlags_NoDecoration |
            ImGuiWindowFlags_AlwaysAutoResize |
            ImGuiWindowFlags_NoSavedSettings |
            ImGuiWindowFlags_NoFocusOnAppearing |
            ImGuiWindowFlags_NoNav;
        if (!draggableNow) badgeFlags |= ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoMove;

        ImGui::SetNextWindowBgAlpha(0.72f * badgeAlpha);
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, badgeAlpha);
        if (ImGui::Begin("##CSS_StartupBadge", nullptr, badgeFlags)) {
            std::string badgeText = displayModTitle;
            auto appendBadgeBind = [&](bool enabled, const KeyBind& kb, const char* shortLabel) {
                if (!enabled || kb.vk == 0) return;
                badgeText += " | [";
                badgeText += KeyBindToString(kb);
                badgeText += "] ";
                badgeText += shortLabel;
                };
            appendBadgeBind(true, snap.menuBind, "Menu");
            appendBadgeBind(snap.enableToggleIdleBind, snap.toggleIdleBind, "Keep Screen Up");
            appendBadgeBind(snap.enableToggleHideUIBind, snap.toggleHideUIBind, "Hide UI");
            appendBadgeBind(snap.enableRollRandomBind, snap.rollRandomBind, "Random");
            if (draggableNow) {
                badgeText += "  (Drag to move)";
            }
            ImGui::TextUnformatted(badgeText.c_str());

            if (draggableNow && validDisplaySize) {
                const ImVec2 curPos = ImGui::GetWindowPos();
                const float maxX = (std::max)(0.0f, io.DisplaySize.x - 40.0f);
                const float maxY = (std::max)(0.0f, io.DisplaySize.y - 20.0f);
                const int nx = static_cast<int>(std::clamp(curPos.x, 0.0f, maxX));
                const int ny = static_cast<int>(std::clamp(curPos.y, 0.0f, maxY));
                if (nx != snap.badgeCustomX || ny != snap.badgeCustomY) {
                    {
                        std::lock_guard<std::mutex> lock(g_cfgMutex);
                        g_cfg.badgeCustomX = nx;
                        g_cfg.badgeCustomY = ny;
                    }
                    snap.badgeCustomX = nx;
                    snap.badgeCustomY = ny;
                    g_badgePosDirty = true;
                }
                if (g_badgePosDirty && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                    RequestConfigSave();
                    g_badgePosDirty = false;
                }
            }
        }
        ImGui::End();
        ImGui::PopStyleVar();
    }
    else {
        ReleaseBadgeSlot();
    }

    // 2. Status toast notification overlay (cooperative auto-stacking + draggable preview when menu is open)
    float toastAlpha = 1.0f;
    if (g_toastActive) {
        const ULONGLONG now = GetTickCount64();
        const ULONGLONG totalMs = static_cast<ULONGLONG>(std::clamp(snap.statusToastSeconds, 1, 15)) * 1000ULL;
        const ULONGLONG elapsed = now - g_toastStartTick;
        if (elapsed >= totalMs) {
            g_toastActive = false;
        }
        else if (totalMs - elapsed < 750ULL) {
            toastAlpha = static_cast<float>(totalMs - elapsed) / 750.0f;
        }
    }

    const bool showSeparateToastPreview = menuOpen && snap.showStatusToast && !toastSharesBadgePos;
    const bool showToast = snap.showStatusToast && (g_toastActive || showSeparateToastPreview);
    if (showSeparateToastPreview && !g_toastActive) toastAlpha = 1.0f;

    if (showToast) {
        BadgeAnchor effectiveAnchor = BadgeAnchor::BottomLeft;
        int curX = -1;
        int curY = -1;
        bool* applyOncePtr = nullptr;
        bool draggableNow = false;
        int slot = 0;

        if (toastSharesBadgePos) {
            effectiveAnchor = static_cast<BadgeAnchor>(snap.badgeAnchor);
            curX = snap.badgeCustomX;
            curY = snap.badgeCustomY;
            applyOncePtr = &g_applyBadgeCustomPosOnce;
            draggableNow = (effectiveAnchor == BadgeAnchor::Custom) && menuOpen;
            if (effectiveAnchor == BadgeAnchor::Custom) ReleaseToastSlot();
            else slot = AcquireToastSlot(static_cast<int>(effectiveAnchor));
        }
        else {
            effectiveAnchor = static_cast<BadgeAnchor>(snap.statusToastAnchor - 1);
            curX = snap.toastCustomX;
            curY = snap.toastCustomY;
            applyOncePtr = &g_applyToastCustomPosOnce;
            draggableNow = (effectiveAnchor == BadgeAnchor::Custom) && menuOpen;
            if (effectiveAnchor == BadgeAnchor::Custom) ReleaseToastSlot();
            else slot = AcquireToastSlot(static_cast<int>(effectiveAnchor));
        }

        const int origX = curX;
        const int origY = curY;
        if (validDisplaySize) {
            PositionBadgeWindow(io, effectiveAnchor, slot, slotStride,
                curX, curY, draggableNow, *applyOncePtr);
            if (curX != origX || curY != origY) {
                {
                    std::lock_guard<std::mutex> lock(g_cfgMutex);
                    if (toastSharesBadgePos) {
                        g_cfg.badgeCustomX = curX;
                        g_cfg.badgeCustomY = curY;
                    }
                    else {
                        g_cfg.toastCustomX = curX;
                        g_cfg.toastCustomY = curY;
                    }
                }
                if (toastSharesBadgePos) {
                    snap.badgeCustomX = curX;
                    snap.badgeCustomY = curY;
                }
                else {
                    snap.toastCustomX = curX;
                    snap.toastCustomY = curY;
                }
            }
        }

        std::string msg;
        if (g_toastActive) {
            std::lock_guard<std::mutex> lock(g_toastMutex);
            msg = g_toastText;
        }
        if (msg.empty()) msg = "Status Toast Preview";

        ImGuiWindowFlags toastFlags =
            ImGuiWindowFlags_NoDecoration |
            ImGuiWindowFlags_AlwaysAutoResize |
            ImGuiWindowFlags_NoSavedSettings |
            ImGuiWindowFlags_NoFocusOnAppearing |
            ImGuiWindowFlags_NoNav;
        if (!draggableNow) toastFlags |= ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoMove;

        ImGui::SetNextWindowBgAlpha(0.76f * toastAlpha);
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, toastAlpha);
        if (ImGui::Begin("##CSS_StatusToast", nullptr, toastFlags)) {
            if (draggableNow) {
                ImGui::Text("%s: %s  (Drag to move)", displayModTitle, msg.c_str());
            }
            else {
                ImGui::Text("%s: %s", displayModTitle, msg.c_str());
            }

            if (draggableNow && validDisplaySize) {
                const ImVec2 winPos = ImGui::GetWindowPos();
                const float maxX = (std::max)(0.0f, io.DisplaySize.x - 40.0f);
                const float maxY = (std::max)(0.0f, io.DisplaySize.y - 20.0f);
                const int nx = static_cast<int>(std::clamp(winPos.x, 0.0f, maxX));
                const int ny = static_cast<int>(std::clamp(winPos.y, 0.0f, maxY));
                bool& dirtyRef = toastSharesBadgePos ? g_badgePosDirty : g_toastPosDirty;
                if (nx != curX || ny != curY) {
                    {
                        std::lock_guard<std::mutex> lock(g_cfgMutex);
                        if (toastSharesBadgePos) {
                            g_cfg.badgeCustomX = nx;
                            g_cfg.badgeCustomY = ny;
                        }
                        else {
                            g_cfg.toastCustomX = nx;
                            g_cfg.toastCustomY = ny;
                        }
                    }
                    if (toastSharesBadgePos) {
                        snap.badgeCustomX = nx;
                        snap.badgeCustomY = ny;
                    }
                    else {
                        snap.toastCustomX = nx;
                        snap.toastCustomY = ny;
                    }
                    dirtyRef = true;
                }
                if (dirtyRef && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                    RequestConfigSave();
                    dirtyRef = false;
                }
            }
        }
        ImGui::End();
        ImGui::PopStyleVar();
    }
    else {
        ReleaseToastSlot();
    }

    // 3. First-Time Keybind Setup popup (cooperative stacking with other TK8 ASI mods)
    if (setupOpen) {
        const int slot = AcquireSetupSlot();
        const float offset = static_cast<float>(slot) * 40.0f;
        const char* setupTitle = kIsTestBuild
            ? "Tekken 8 Custom Title Screen [TEST] - First-Time Setup"
            : "Tekken 8 Custom Title Screen - First-Time Setup";
        const float minSetupW = std::clamp(ImGui::CalcTextSize(setupTitle).x + 68.0f, 480.0f, 680.0f);
        if (validDisplaySize) {
            ImGui::SetNextWindowPos(
                ImVec2(io.DisplaySize.x * 0.5f + offset, io.DisplaySize.y * 0.5f + offset),
                ImGuiCond_FirstUseEver,
                ImVec2(0.5f, 0.5f)
            );
        }
        ImGui::SetNextWindowSizeConstraints(ImVec2(minSetupW, 0.0f), ImVec2(720.0f, (std::max)(300.0f, io.DisplaySize.y - 40.0f)));
        ImGui::SetNextWindowSize(ImVec2(minSetupW, 0.0f), ImGuiCond_FirstUseEver);

        if (ImGui::Begin(setupTitle, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse)) {
            ImGui::TextWrapped("Set your main shortcuts for %s. Supports single keys or modifier + key combinations (e.g. L-Shift + F2).", kModDisplayName);
            ImGui::TextDisabled("Use distinct shortcuts if multiple ASI mods are installed.");
            ImGui::Separator();

            const int rebind = g_rebindMode.load(std::memory_order_relaxed);
            const std::string heldMods = (rebind != 0) ? FormatHeldModifiers(CaptureCurrentModifiers()) : "";
            auto drawSetupRebind = [&](const char* name, const KeyBind& kb, int rbId) {
                if (rebind == rbId) {
                    const std::string prompt = std::string(name) + ": " + heldMods + "Press key... (ESC to cancel)##setup_rb" + std::to_string(rbId);
                    if (ImGui::Button(prompt.c_str())) SetRebindMode(0);
                }
                else {
                    const std::string label = std::string(name) + ": " + KeyBindToString(kb) + " (Click to Rebind)##setup_rb" + std::to_string(rbId);
                    if (ImGui::Button(label.c_str())) SetRebindMode(rbId);
                }
                };

            drawSetupRebind("Overlay Menu", snap.menuBind, 2);
            drawSetupRebind("Cycle Camera Angle", snap.cycleCameraBind, 3);
            drawSetupRebind("Roll Random Now", snap.rollRandomBind, 6);

            ImGui::Separator();
            OverlayState ovSetup = GetOverlayStateCopy();
            if (ImGui::Checkbox("Show Overlay Menu on Launch", &ovSetup.showOnLaunch)) {
                {
                    std::lock_guard<std::mutex> lock(g_overlayStateMutex);
                    g_overlayState.showOnLaunch = ovSetup.showOnLaunch;
                }
                SaveOverlayIni(ovSetup);
            }
            ImGui::SameLine();
            HelpMarker("When enabled, the overlay menu opens automatically on the Title Screen when the game starts. You can change this anytime in Menu & Shortcuts.");

            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            ImGui::TextWrapped("More shortcuts (Keep Idle, Hide UI, Prev/Next Character & Outfit) and the launch option can be changed anytime in the Menu & Shortcuts section.");
            ImGui::PopStyleColor();
            ImGui::Separator();

            if (ImGui::Button("Save & Continue")) {
                SetRebindMode(0);
                {
                    std::lock_guard<std::mutex> lock(g_cfgMutex);
                    g_cfg.keybindsConfigured = true;
                    SyncFastAtomicsLocked(g_cfg);
                }
                snap.keybindsConfigured = true;
                RequestConfigSave();
                SaveOverlayIni(GetOverlayStateCopy());
                g_firstTimeSetupOpen.store(false, std::memory_order_relaxed);
                ReleaseSetupSlot();
                if (GetOverlayStateCopy().showOnLaunch) {
                    g_overlayAutoShowConsumed.store(true, std::memory_order_release);
                    g_menuOpen.store(true, std::memory_order_release);
                }
                UpdateEffectiveTitleInputBlock();
            }
            ImGui::SameLine();
            if (ImGui::Button("Reset Defaults")) {
                SetRebindMode(0);
                {
                    std::lock_guard<std::mutex> lock(g_cfgMutex);
                    g_cfg.menuBind = { VK_F2, MOD_NONE };
                    g_cfg.cycleCameraBind = { VK_F2, MOD_LSHIFT };
                    g_cfg.rollRandomBind = { VK_F2, MOD_LALT | MOD_LSHIFT };
                    SyncFastAtomicsLocked(g_cfg);
                }
                snap.menuBind = { VK_F2, MOD_NONE };
                snap.cycleCameraBind = { VK_F2, MOD_LSHIFT };
                snap.rollRandomBind = { VK_F2, MOD_LALT | MOD_LSHIFT };
                RequestConfigSave();
            }
        }
        ImGui::End();
    }
    else {
        ReleaseSetupSlot();
    }

    // 3b. New Update Available popup (cooperative stacking with other TK8 ASI mods)
    if (updatePopupOpen) {
        const UpdateInfo& updSnap = GetCachedUpdateInfo();

        const int slot = AcquireUpdateSlot();
        const float offset = static_cast<float>(slot) * 40.0f;
        ImGui::SetNextWindowPos(
            ImVec2(io.DisplaySize.x * 0.5f + offset, io.DisplaySize.y * 0.5f + offset),
            ImGuiCond_FirstUseEver,
            ImVec2(0.5f, 0.5f)
        );
        ImGui::SetNextWindowSize(ImVec2(480.0f, 0.0f), ImGuiCond_FirstUseEver);

        bool popupKeepOpen = true;
        const char* popupTitle = kIsTestBuild
            ? "Tekken 8 Custom Title Screen [TEST] - New Update Available"
            : "Tekken 8 Custom Title Screen - New Update Available";
        if (ImGui::Begin(popupTitle, &popupKeepOpen, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse)) {
            if (kIsTestBuild) {
                ImGui::TextColored(ImVec4(1.0f, 0.78f, 0.25f, 1.0f), "[TEST BUILD]");
                ImGui::SameLine();
            }
            ImGui::Text("Current: v%s  ->  Latest: v%s", kModVersion, updSnap.latestVersion.c_str());
            ImGui::Separator();

            ImGui::TextDisabled("Changelog:");
            ImGui::BeginChild("##CSS_ChangelogScroll", ImVec2(455.0f, 150.0f), true);
            const float wrapWidth = ImGui::GetContentRegionAvail().x;
            DrawChangelogWithLinks(updSnap.changelog, wrapWidth);
            ImGui::EndChild();

            ImGui::Separator();

            const bool workerBusy = g_updateWorkerRunning.load(std::memory_order_relaxed);
            const bool installedThisSession = g_updateInstalledInSession.load(std::memory_order_relaxed);
            if (updSnap.state == UpdateState::Checking) {
                ImGui::TextDisabled("%s", updSnap.statusMessage.empty() ? "Checking for updates..." : updSnap.statusMessage.c_str());
                if (ImGui::Button("Close")) {
                    popupKeepOpen = false;
                }
            }
            else if (updSnap.state == UpdateState::Downloading) {
                float frac = 0.0f;
                if (updSnap.totalBytes > 0) {
                    frac = std::clamp(static_cast<float>(updSnap.bytesDownloaded) / static_cast<float>(updSnap.totalBytes), 0.0f, 1.0f);
                }
                ImGui::ProgressBar(frac, ImVec2(-1.0f, 0.0f));
                ImGui::TextDisabled("%s", updSnap.statusMessage.c_str());
            }
            else if (updSnap.state == UpdateState::Installed) {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.45f, 0.95f, 0.45f, 1.0f));
                ImGui::TextWrapped("Update installed (v%s). Restart Tekken 8 to apply the new version.", updSnap.latestVersion.c_str());
                ImGui::PopStyleColor();

                if (!updSnap.backupAsiName.empty()) {
                    ImGui::TextDisabled("Backup saved: %s%s%s",
                        updSnap.backupAsiName.c_str(),
                        updSnap.backupIniName.empty() ? "" : " & ",
                        updSnap.backupIniName.c_str());
                }
                ImGui::TextDisabled("You can keep using the mod normally during this session.");

                if (ImGui::Button("Close")) {
                    popupKeepOpen = false;
                }
            }
            else if (updSnap.state == UpdateState::UpToDate) {
                ImGui::TextDisabled("%s", updSnap.statusMessage.empty() ? "Up to date." : updSnap.statusMessage.c_str());
                if (ImGui::Button("Close")) {
                    popupKeepOpen = false;
                }
            }
            else if (updSnap.state == UpdateState::Error) {
                ImGui::TextColored(ImVec4(1.0f, 0.38f, 0.38f, 1.0f), "Update failed: %s", updSnap.statusMessage.c_str());
                ImGui::BeginDisabled(workerBusy || installedThisSession);
                if (ImGui::Button("Retry")) {
                    if (updSnap.downloadUrl.empty()) {
                        StartUpdateCheckAsync(true);
                    }
                    else {
                        StartUpdateDownloadAsync();
                    }
                }
                ImGui::EndDisabled();
                ImGui::SameLine();
                if (ImGui::Button("Open Release Page") && IsHttpOrHttpsUrl(updSnap.releasePageUrl, kIsTestBuild)) {
                    g_pendingShellUrl = updSnap.releasePageUrl;
                }
                ImGui::SameLine();
                if (ImGui::Button("Close")) {
                    popupKeepOpen = false;
                }
            }
            else {
                ImGui::TextDisabled("Your settings will be preserved. The new version applies on next launch.");
                ImGui::BeginDisabled(workerBusy || updSnap.downloadUrl.empty() || installedThisSession);
                if (ImGui::Button("Update Now")) {
                    StartUpdateDownloadAsync();
                }
                ImGui::EndDisabled();
                ImGui::SameLine();
                if (ImGui::Button("Later")) {
                    popupKeepOpen = false;
                }
                ImGui::SameLine();
                if (ImGui::Button("Don't Show Again")) {
                    {
                        std::lock_guard<std::mutex> lock(g_cfgMutex);
                        g_cfg.checkForUpdatesOnLaunch = false;
                    }
                    snap.checkForUpdatesOnLaunch = false;
                    RequestConfigSave();
                    popupKeepOpen = false;
                }
            }
        }
        ImGui::End();

        if (!popupKeepOpen) {
            g_updatePopupOpen.store(false, std::memory_order_relaxed);
            ReleaseUpdateSlot();
        }
    }
    else {
        ReleaseUpdateSlot();
    }

    // 4. Main Interactive Overlay Window (square, auto-sized, matching other TK8 ASI mods)
    if (!menuOpen) return;

    bool openFlag = true;
    bool changed = false;
    bool needCharRefresh = false;
    bool needCamApply = false;
    bool resetShortcutsClicked = false;

    {
        OverlayState ov = GetOverlayStateCopy();
        if (ov.hasSavedPos && validDisplaySize) {
            const float maxX = (std::max)(0.0f, io.DisplaySize.x - 100.0f);
            const float maxY = (std::max)(0.0f, io.DisplaySize.y - 60.0f);
            const float cx = std::clamp(ov.posX, 0.0f, maxX);
            const float cy = std::clamp(ov.posY, 0.0f, maxY);
            ImGui::SetNextWindowPos(ImVec2(cx, cy), ImGuiCond_FirstUseEver, ImVec2(0.0f, 0.0f));
        }
        else if (validDisplaySize) {
            const float minRightX = (std::min)(io.DisplaySize.x - 14.0f, 474.0f);
            const float defRightX = std::clamp(io.DisplaySize.x * 0.83f, minRightX, (std::max)(minRightX, io.DisplaySize.x - 14.0f));
            ImGui::SetNextWindowPos(ImVec2(defRightX, 14.0f), ImGuiCond_FirstUseEver, ImVec2(1.0f, 0.0f));
        }
    }
    ImGui::SetNextWindowSizeConstraints(
        ImVec2(450.0f, 0.0f),
        ImVec2(680.0f, (std::max)(300.0f, io.DisplaySize.y - 40.0f))
    );
    ImGui::SetNextWindowSize(ImVec2(kIsTestBuild ? 520.0f : 460.0f, 0.0f), ImGuiCond_FirstUseEver);

    if (ImGui::Begin(displayModTitle, &openFlag, ImGuiWindowFlags_AlwaysAutoResize)) {
        {
            static bool   s_posInit = false;
            static ImVec2 s_anchorPos(0.0f, 0.0f);
            static bool   s_posDirty = false;
            const ImVec2 curPos = ImGui::GetWindowPos();
            if (!s_posInit) {
                s_anchorPos = curPos;
                s_posInit = true;
            }
            else if (std::fabs(curPos.x - s_anchorPos.x) > 1.0f || std::fabs(curPos.y - s_anchorPos.y) > 1.0f) {
                if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                    s_posDirty = true;
                }
                else if (s_posDirty) {
                    s_posDirty = false;
                    s_anchorPos = curPos;
                    OverlayState ovSave;
                    {
                        std::lock_guard<std::mutex> lock(g_overlayStateMutex);
                        g_overlayState.hasSavedPos = true;
                        g_overlayState.posX = curPos.x;
                        g_overlayState.posY = curPos.y;
                        ovSave = g_overlayState;
                    }
                    SaveOverlayIni(ovSave);
                }
            }
        }
        if (ImGui::Checkbox("Keep Title Screen Up When Idle", &snap.preventIdleTimeout)) {
            SetIdleTimeoutPatchEnabled(snap.preventIdleTimeout);
            changed = true;
        }
        ImGui::SameLine();
        HelpMarker("Prevents the Title Screen from timing out into the opening/intro movie after 30 seconds of inactivity. Unchecking starts a fresh 30-second countdown. Press Any Button continues to work normally at any time.");

        if (ImGui::Checkbox("Hide Title Screen UI", &snap.hideTitleUI)) {
            g_hideTitleUIFast.store(snap.hideTitleUI, std::memory_order_release);
            g_pendingApplyHideTitleUI.store(true, std::memory_order_release);
            changed = true;
        }
        ImGui::SameLine();
        HelpMarker("Hides the Title Screen logo, Press Any Button prompt, copyright, and version text.");

        if (ImGui::Checkbox("Block Title Screen Inputs", &snap.blockTitleInputs)) {
            g_blockTitleInputsFast.store(snap.blockTitleInputs, std::memory_order_release);
            UpdateEffectiveTitleInputBlock();
            changed = true;
        }
        ImGui::SameLine();
        HelpMarker("Blocks all game button/controller/mouse inputs on the Title Screen so pressing any button will not transition to the Main Menu. Mod hotkeys remain active.");

        if (ImGui::Checkbox("Ignore Inputs When Unfocused", &snap.ignoreUnfocusedInputs)) {
            g_ignoreUnfocusedInputsFast.store(snap.ignoreUnfocusedInputs, std::memory_order_release);
            UpdateEffectiveTitleInputBlock();
            changed = true;
        }
        ImGui::SameLine();
        HelpMarker("Prevents keypresses in other apps from triggering 'Press Any Button' while Tekken 8 is running in the background.");

        ImGui::Separator();

        const bool bootLocked = g_controlsLockedBoot.load(std::memory_order_acquire);
        const bool swapLocked = g_controlsLockedSwap.load(std::memory_order_acquire);
        const bool controlsLocked = bootLocked || swapLocked;
        if (controlsLocked) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.80f, 0.30f, 1.0f));
            ImGui::TextWrapped("%s", bootLocked
                ? "Waiting for game data and save slots to finish loading..."
                : "Loading character model & lighting... controls will unlock once ready.");
            ImGui::PopStyleColor();
        }

        ImGui::BeginDisabled(controlsLocked);
        // Sync with Main Menu Character Display Settings checkbox
        bool syncWithMainMenu = (snap.scopeMode == static_cast<int>(ScopeMode::FollowMainMenuSettings));
        if (ImGui::Checkbox("Sync with Main Menu Character Display Settings", &syncWithMainMenu)) {
            snap.scopeMode = syncWithMainMenu
                ? static_cast<int>(ScopeMode::FollowMainMenuSettings)
                : static_cast<int>(ScopeMode::StartScreenOnly);
            changed = true;
            needCharRefresh = true;
        }
        ImGui::SameLine();
        HelpMarker("When checked, automatically mirrors the character and outfit configured in Options > Screen Settings > Main Menu Character Display Settings right on launch (manual dropdowns below are disabled).\n\nWhen unchecked, lets you pick a separate Title Screen character and outfit below while still transitioning seamlessly into the Main Menu if it matches your Main Menu Character Display pick.");

        if (syncWithMainMenu) {
            const MainMenuDisplayInfo mm = GetMainMenuDisplayInfoCopy();
            const bool isCustomPick = (mm.known && mm.usesCustom && mm.fighterId >= 0);
            const bool isDefaultPick = (mm.known && !mm.usesCustom);
            const int32_t dispFid = isCustomPick ? mm.fighterId : (isDefaultPick ? g_bootVanillaFighterId.load(std::memory_order_acquire) : -1);

            if (dispFid >= 0) {
                std::string outfitDesc = "Default 01";
                char previewKind = 'P';
                int  previewIdx = 0; // 0-based preset/custom/shared index
                int32_t previewCostumeType = 0;

                if (isCustomPick) {
                    if (mm.costumeType == 50 && mm.slot >= 0) {
                        if (mm.slot < kMaxCustomSlots) {
                            outfitDesc = FormatTwoDigitSlotLabel("Custom Slot", mm.slot + 1);
                            previewKind = 'C';
                            previewIdx = mm.slot;
                        }
                        else {
                            outfitDesc = FormatTwoDigitSlotLabel("Shared Slot", mm.slot - kMaxCustomSlots + 1);
                            previewKind = 'S';
                            previewIdx = mm.slot - kMaxCustomSlots;
                        }
                    }
                    else if (mm.costumeType >= 0 && mm.costumeType != 55) {
                        previewCostumeType = mm.costumeType;
                        int presetIdx = -1;
                        {
                            std::lock_guard<std::mutex> lock(g_slotsMutex);
                            for (int i = 0; i < kMaxPresets; ++i) {
                                if (g_presetCostumeTypeIds[i] == mm.costumeType) {
                                    presetIdx = i;
                                    break;
                                }
                            }
                        }
                        if (presetIdx < 0) {
                            if (mm.costumeType == 0) presetIdx = 0;
                            else if (mm.costumeType == 1) presetIdx = 1;
                            else if (mm.costumeType == 10) presetIdx = 2;
                            else if (mm.costumeType == 20 || mm.costumeType == 30 || mm.costumeType == 11) presetIdx = 3;
                        }
                        if (presetIdx >= 0) {
                            outfitDesc = FormatTwoDigitSlotLabel("Default", presetIdx + 1);
                            previewIdx = presetIdx;
                        }
                        else {
                            outfitDesc = "Preset (Type " + std::to_string(mm.costumeType) + ")";
                            previewIdx = 0;
                        }
                    }
                }
                else {
                    outfitDesc = "Default 01 (Game Default)";
                }

                const std::string syncLine = "Synced: " + GetFighterLabelById(dispFid) + " - " + outfitDesc;
                ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                ImGui::TextWrapped("%s", syncLine.c_str());
                ImGui::PopStyleColor();

                if (ImGui::IsItemHovered()) {
                    ImTextureID texId = static_cast<ImTextureID>(0);
                    float tw = 0.0f, th = 0.0f;
                    bool hasPreview = false;
                    if (previewKind == 'P') {
                        const std::string fCode = GetFighterCodeById(dispFid);
                        if (!fCode.empty()) {
                            const std::string thumbPath = LookupPresetSlotThumbAssetPath(dispFid, previewIdx, fCode, previewCostumeType);
                            if (!thumbPath.empty() && EnsureUeTexturePreview(thumbPath, texId, tw, th) && tw > 0.0f && th > 0.0f) {
                                hasPreview = true;
                            }
                        }
                    }
                    else if (previewKind == 'C') {
                        if (EnsureSlotThumbnailPreview(dispFid, previewIdx, texId, tw, th) && tw > 0.0f && th > 0.0f) {
                            hasPreview = true;
                        }
                    }
                    else if (previewKind == 'S') {
                        if (EnsureSlotThumbnailPreview(60 + (previewIdx / 10), previewIdx % 10, texId, tw, th) && tw > 0.0f && th > 0.0f) {
                            hasPreview = true;
                        }
                    }
                    if (hasPreview) {
                        ImGui::BeginTooltip();
                        ImGui::Text("%s - %s", GetFighterLabelById(dispFid).c_str(), outfitDesc.c_str());
                        const float dispH = 136.0f;
                        ImGui::Image(texId, ImVec2(dispH * (tw / th), dispH));
                        ImGui::EndTooltip();
                    }
                }
            }
            else if (isDefaultPick) {
                ImGui::TextDisabled("Synced: Default Character");
            }
            else {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.80f, 0.30f, 1.0f));
                ImGui::TextWrapped("Reading Options > Main Menu Character Display Settings from save...");
                ImGui::PopStyleColor();
            }
        }

        // Character & Costume Selection (grayed out when Sync with Main Menu Character Display Settings is checked)
        ImGui::BeginDisabled(syncWithMainMenu);
        {
            std::vector<FighterEntry> rosterCopy;
            {
                std::lock_guard<std::mutex> lock(g_rosterMutex);
                rosterCopy = g_roster;
            }

            const bool customSavesReady = g_pathACustomSavesReady.load(std::memory_order_acquire);
            PathASlotIndex idxSnap{};
            if (customSavesReady) {
                std::lock_guard<std::mutex> lock(g_pathASlotIndexMutex);
                idxSnap = g_pathASlotIndex;
            }

            auto collectFighterSlots = [&](int32_t fid, std::vector<int>& outCustom, std::vector<int>& outShared) {
                outCustom.clear();
                outShared.clear();
                if (!customSavesReady || !idxSnap.ready) return;
                if (fid >= 0 && fid < 60) {
                    for (int s = 0; s < kMaxCustomSlots; ++s) {
                        if (idxSnap.customFilled[fid][s]) outCustom.push_back(s);
                    }
                }
                for (int s = 0; s < kMaxSharedSlots; ++s) {
                    if (!idxSnap.sharedFilled[s]) continue;
                    if (SharedSlotHiddenFor(idxSnap, s, fid)) continue;
                    outShared.push_back(s);
                }
                };

            auto containsI = [](const std::string& hay, const char* needle) -> bool {
                if (!needle || needle[0] == '\0') return true;
                std::string h = hay, n = needle;
                for (char& ch : h) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                for (char& ch : n) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                return h.find(n) != std::string::npos;
                };

            // Dynamically size Character & Outfit dropdowns to fit the longest fighter label without cramping
            float maxLabelTextW = 0.0f;
            for (const auto& f : rosterCopy) {
                maxLabelTextW = (std::max)(maxLabelTextW, ImGui::CalcTextSize(f.label.c_str()).x);
            }
            const std::string curLabel = (snap.fighterId >= 0) ? GetFighterLabelById(snap.fighterId) : "Loading...";
            maxLabelTextW = (std::max)(maxLabelTextW, ImGui::CalcTextSize(curLabel.c_str()).x);
            static char s_charSearchBuf[64]{};
            const float btnW = 24.0f;
            const float desiredComboW = maxLabelTextW + ImGui::GetFrameHeight() + ImGui::GetStyle().FramePadding.x * 2.0f + 18.0f;
            const float comboW = std::clamp(desiredComboW, 215.0f, kIsTestBuild ? 345.0f : 285.0f);
            ImGui::SetNextItemWidth(comboW);
            ImGui::SetNextWindowSizeConstraints(
                ImVec2((std::max)(comboW, 300.0f), 0.0f),
                ImVec2(450.0f, 410.0f)
            );
            if (ImGui::BeginCombo("##CharacterCombo", curLabel.c_str(), ImGuiComboFlags_HeightLargest)) {
                // Pinned search bar + sort controls at top of dropdown (stays fixed above the scrollable list)
                if (ImGui::IsWindowAppearing()) {
                    s_charSearchBuf[0] = '\0';
                    ImGui::SetKeyboardFocusHere();
                }
                ImGui::SetNextItemWidth(-1.0f);
                ImGui::InputTextWithHint("##CharSearch",
                    kIsTestBuild ? "Search name, codename, or ID..." : "Search character...",
                    s_charSearchBuf, sizeof(s_charSearchBuf));

                // Sort mode + Ascending / Descending controls
                {
                    const int maxSortMode = kIsTestBuild ? 3 : 1;
                    snap.charSortMode = std::clamp(snap.charSortMode, 0, maxSortMode);
                    static constexpr const char* kSortLabelsPublic[] = { "Alphabetical", "Base A-Z + DLC" };
                    static constexpr const char* kSortLabelsTest[] = { "Alphabetical", "Base A-Z + DLC", "Codename", "Fighter ID" };
                    const char* const* sortLabels = kIsTestBuild ? kSortLabelsTest : kSortLabelsPublic;
                    const int sortCount = kIsTestBuild ? 4 : 2;

                    ImGui::AlignTextToFramePadding();
                    ImGui::TextDisabled("Sort:");
                    ImGui::SameLine(0.0f, 6.0f);
                    const float dirBtnW = 46.0f;
                    const float sortComboW = (std::max)(115.0f, ImGui::GetContentRegionAvail().x - dirBtnW - 6.0f);
                    ImGui::SetNextItemWidth(sortComboW);
                    if (ImGui::BeginCombo("##CharSortMode", sortLabels[snap.charSortMode])) {
                        for (int sm = 0; sm < sortCount; ++sm) {
                            const bool isSel = (snap.charSortMode == sm);
                            if (ImGui::Selectable(sortLabels[sm], isSel)) {
                                snap.charSortMode = sm;
                                changed = true;
                            }
                            if (isSel) ImGui::SetItemDefaultFocus();
                        }
                        ImGui::EndCombo();
                    }
                    ImGui::SameLine(0.0f, 4.0f);
                    if (ImGui::Button(snap.charSortDesc ? "Desc##CharSortDir" : "Asc##CharSortDir", ImVec2(dirBtnW, 0.0f))) {
                        snap.charSortDesc = !snap.charSortDesc;
                        changed = true;
                    }
                    if (ImGui::IsItemHovered()) {
                        ImGui::SetTooltip(snap.charSortDesc ? "Descending order (click to switch to Ascending)" : "Ascending order (click to switch to Descending)");
                    }
                }
                ImGui::Separator();

                std::vector<const FighterEntry*> favFighters, otherFighters;
                for (const auto& f : rosterCopy) {
                    const bool matched = containsI(f.label, s_charSearchBuf) ||
                        (kIsTestBuild && containsI(f.code, s_charSearchBuf));
                    if (!matched) continue;
                    if (snap.favoriteFighters.find(f.id) != snap.favoriteFighters.end()) favFighters.push_back(&f);
                    else otherFighters.push_back(&f);
                }

                auto sortFighterPtrs = [&](std::vector<const FighterEntry*>& vec) {
                    const int mode = std::clamp(snap.charSortMode, 0, kIsTestBuild ? 3 : 1);
                    const bool desc = snap.charSortDesc;
                    auto cmpAsc = [mode](const FighterEntry* a, const FighterEntry* b) -> bool {
                        if (mode == 1) {
                            // Base roster (ID <= 31) alphabetical, then DLC (ID >= 33, Eddy onward) oldest to latest by ID
                            const bool aDlc = (a->id >= 33);
                            const bool bDlc = (b->id >= 33);
                            if (aDlc != bDlc) return !aDlc;
                            if (aDlc) return a->id < b->id;
                            return a->label < b->label;
                        }
                        if (mode == 2) {
                            if (a->code != b->code) return a->code < b->code;
                            return a->id < b->id;
                        }
                        if (mode == 3) {
                            return a->id < b->id;
                        }
                        return a->label < b->label;
                        };
                    std::sort(vec.begin(), vec.end(), [&](const FighterEntry* a, const FighterEntry* b) {
                        return desc ? cmpAsc(b, a) : cmpAsc(a, b);
                        });
                    };
                sortFighterPtrs(favFighters);
                sortFighterPtrs(otherFighters);

                ImGui::BeginChild("##CharDropScroll", ImVec2(0.0f, 260.0f), false);
                auto drawFighterRow = [&](const FighterEntry& f, bool isFav) {
                    const bool isSel = (f.id == snap.fighterId);
                    const std::string disp = isFav ? ("   " + f.label) : f.label;
                    const ImVec2 rowMin = ImGui::GetCursorScreenPos();
                    if (ImGui::Selectable((disp + "##f_" + std::to_string(f.id)).c_str(), isSel)) {
                        snap.fighterId = f.id;
                        std::vector<int> fCustom, fShared;
                        collectFighterSlots(f.id, fCustom, fShared);

                        auto itMem = snap.charSlotMemory.find(f.id);
                        if (itMem != snap.charSlotMemory.end() && itMem->second.costumeCategory >= 0) {
                            const auto& mem = itMem->second;
                            if (mem.costumeCategory == static_cast<int>(CostumeCategory::CustomSlot) && !fCustom.empty()) {
                                snap.costumeCategory = static_cast<int>(CostumeCategory::CustomSlot);
                                snap.customSlotIndex = (mem.customSlotIndex >= 0 && std::find(fCustom.begin(), fCustom.end(), mem.customSlotIndex) != fCustom.end())
                                    ? mem.customSlotIndex : fCustom.front();
                            }
                            else if (mem.costumeCategory == static_cast<int>(CostumeCategory::SharedSlot) && !fShared.empty()) {
                                snap.costumeCategory = static_cast<int>(CostumeCategory::SharedSlot);
                                snap.sharedSlotIndex = (mem.sharedSlotIndex >= 0 && std::find(fShared.begin(), fShared.end(), mem.sharedSlotIndex) != fShared.end())
                                    ? mem.sharedSlotIndex : fShared.front();
                            }
                            else {
                                snap.costumeCategory = static_cast<int>(CostumeCategory::Preset);
                                snap.presetCostumeType = std::clamp(mem.presetCostumeType, 0, kMaxPresets - 1);
                            }
                        }
                        else {
                            snap.costumeCategory = static_cast<int>(CostumeCategory::Preset);
                            snap.presetCostumeType = 0;
                        }
                        g_pendingProbeSlots.store(true, std::memory_order_release);
                        changed = true;
                        needCharRefresh = true;
                    }
                    if (isFav) {
                        const float lineH = ImGui::GetTextLineHeight();
                        DrawGoldStar(ImVec2(rowMin.x + 6.5f, rowMin.y + lineH * 0.5f), 4.6f);
                    }
                    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                        if (isFav) snap.favoriteFighters.erase(f.id);
                        else       snap.favoriteFighters.insert(f.id);
                        changed = true;
                    }
                    if (ImGui::IsItemHovered() && !f.code.empty()) {
                        const std::string selPath = "/Game/UI/Rep_Texture/CS_Character_Thumb_Selected/T_UI_CS_Character_Thumb_Selected_" + f.code + ".T_UI_CS_Character_Thumb_Selected_" + f.code;
                        ImTextureID texId = static_cast<ImTextureID>(0);
                        float tw = 0.0f, th = 0.0f;
                        if (EnsureUeTexturePreview(selPath, texId, tw, th) && tw > 0.0f && th > 0.0f) {
                            ImGui::BeginTooltip();
                            ImGui::Text("%s", f.label.c_str());
                            const float dispH = 136.0f;
                            ImGui::Image(texId, ImVec2(dispH * (tw / th), dispH));
                            ImGui::TextDisabled(isFav ? "Right-click to unfavorite" : "Right-click to favorite");
                            ImGui::EndTooltip();
                        }
                    }
                    if (isSel) ImGui::SetItemDefaultFocus();
                    };

                for (const FighterEntry* fp : favFighters) drawFighterRow(*fp, true);
                if (!favFighters.empty() && !otherFighters.empty()) ImGui::Separator();
                for (const FighterEntry* fp : otherFighters) drawFighterRow(*fp, false);
                if (favFighters.empty() && otherFighters.empty()) {
                    ImGui::TextDisabled("No matching characters");
                }
                ImGui::EndChild();
                ImGui::EndCombo();
            }
            ImGui::SameLine(0.0f, 3.0f);
            if (ImGui::Button("<##PrevChar", ImVec2(btnW, 0.0f))) {
                if (g_onTitleScreen.load(std::memory_order_acquire)) {
                    g_controlsLockedSwap.store(true, std::memory_order_release);
                }
                g_pendingStepChar.store(-1, std::memory_order_release);
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Previous Character");
            ImGui::SameLine(0.0f, 2.0f);
            if (ImGui::Button(">##NextChar", ImVec2(btnW, 0.0f))) {
                if (g_onTitleScreen.load(std::memory_order_acquire)) {
                    g_controlsLockedSwap.store(true, std::memory_order_release);
                }
                g_pendingStepChar.store(+1, std::memory_order_release);
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Next Character");
            ImGui::SameLine();
            ImGui::TextUnformatted("Character");
            ImGui::SameLine();
            HelpMarker("Pick any playable fighter. Open the dropdown to search or sort, hover for a portrait preview, or right-click any character to star it as a Favorite.");

            ProbedFighterSlots slotSnap;
            {
                std::lock_guard<std::mutex> lock(g_slotsMutex);
                slotSnap = g_probedSlots;
            }
            const bool slotsMatchFighter = slotSnap.probed && (slotSnap.fighterId == snap.fighterId);

            std::vector<int> filledCustom;
            std::vector<int> filledShared;
            collectFighterSlots(snap.fighterId, filledCustom, filledShared);

            // Build available Outfit Source options dynamically (hide Custom / Shared if 0 slots for this fighter)
            struct SourceOpt { int category; std::string label; };
            std::vector<SourceOpt> sourceOpts;
            sourceOpts.push_back({ static_cast<int>(CostumeCategory::Preset), "Preset Costumes (01-04)" });
            if (!filledCustom.empty()) {
                char buf[64]{};
                std::snprintf(buf, sizeof(buf), "Character Custom Slots (%zu)", filledCustom.size());
                sourceOpts.push_back({ static_cast<int>(CostumeCategory::CustomSlot), buf });
            }
            if (!filledShared.empty()) {
                char buf[64]{};
                std::snprintf(buf, sizeof(buf), "Shared Custom Slots (%zu)", filledShared.size());
                sourceOpts.push_back({ static_cast<int>(CostumeCategory::SharedSlot), buf });
            }

            int activeSrcIdx = 0;
            for (size_t i = 0; i < sourceOpts.size(); ++i) {
                if (sourceOpts[i].category == snap.costumeCategory) {
                    activeSrcIdx = static_cast<int>(i);
                    break;
                }
            }
            if (sourceOpts[activeSrcIdx].category != snap.costumeCategory) {
                snap.costumeCategory = static_cast<int>(CostumeCategory::Preset);
                snap.presetCostumeType = 0;
                activeSrcIdx = 0;
                if (g_pathACustomSavesReady.load(std::memory_order_acquire)) {
                    auto& mem = snap.charSlotMemory[snap.fighterId];
                    mem.costumeCategory = static_cast<int>(CostumeCategory::Preset);
                    mem.presetCostumeType = 0;
                    changed = true;
                    needCharRefresh = true;
                }
            }

            if (sourceOpts.size() > 1) {
                if (ImGui::BeginCombo("Outfit Source", sourceOpts[activeSrcIdx].label.c_str())) {
                    for (size_t i = 0; i < sourceOpts.size(); ++i) {
                        const bool isSel = (static_cast<int>(i) == activeSrcIdx);
                        if (ImGui::Selectable(sourceOpts[i].label.c_str(), isSel)) {
                            snap.costumeCategory = sourceOpts[i].category;
                            auto& mem = snap.charSlotMemory[snap.fighterId];
                            mem.costumeCategory = snap.costumeCategory;
                            if (snap.costumeCategory == static_cast<int>(CostumeCategory::Preset)) {
                                snap.presetCostumeType = std::clamp(mem.presetCostumeType, 0, kMaxPresets - 1);
                            }
                            else if (snap.costumeCategory == static_cast<int>(CostumeCategory::CustomSlot) && !filledCustom.empty()) {
                                if (mem.customSlotIndex >= 0 && std::find(filledCustom.begin(), filledCustom.end(), mem.customSlotIndex) != filledCustom.end()) {
                                    snap.customSlotIndex = mem.customSlotIndex;
                                }
                                else {
                                    snap.customSlotIndex = filledCustom.front();
                                    mem.customSlotIndex = snap.customSlotIndex;
                                }
                            }
                            else if (snap.costumeCategory == static_cast<int>(CostumeCategory::SharedSlot) && !filledShared.empty()) {
                                if (mem.sharedSlotIndex >= 0 && std::find(filledShared.begin(), filledShared.end(), mem.sharedSlotIndex) != filledShared.end()) {
                                    snap.sharedSlotIndex = mem.sharedSlotIndex;
                                }
                                else {
                                    snap.sharedSlotIndex = filledShared.front();
                                    mem.sharedSlotIndex = snap.sharedSlotIndex;
                                }
                            }
                            changed = true;
                            needCharRefresh = true;
                        }
                        if (isSel) ImGui::SetItemDefaultFocus();
                    }
                    ImGui::EndCombo();
                }
            }

            auto drawThumbPreview = [](int32_t bankId, int32_t subSlot, float targetHeight) {
                ImTextureID texId = static_cast<ImTextureID>(0);
                float tw = 0.0f, th = 0.0f;
                if (EnsureSlotThumbnailPreview(bankId, subSlot, texId, tw, th) && tw > 0.0f && th > 0.0f) {
                    const float dispH = targetHeight;
                    const float dispW = dispH * (tw / th);
                    ImGui::Image(texId, ImVec2(dispW, dispH));
                }
                };

            auto drawPrevNextOutfitBtns = [&](const char* labelText, const char* helpText) {
                ImGui::SameLine(0.0f, 3.0f);
                if (ImGui::Button("<##PrevOutfit", ImVec2(btnW, 0.0f))) {
                    if (g_onTitleScreen.load(std::memory_order_acquire)) {
                        g_controlsLockedSwap.store(true, std::memory_order_release);
                    }
                    g_pendingStepOutfit.store(-1, std::memory_order_release);
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Previous Outfit");
                ImGui::SameLine(0.0f, 2.0f);
                if (ImGui::Button(">##NextOutfit", ImVec2(btnW, 0.0f))) {
                    if (g_onTitleScreen.load(std::memory_order_acquire)) {
                        g_controlsLockedSwap.store(true, std::memory_order_release);
                    }
                    g_pendingStepOutfit.store(+1, std::memory_order_release);
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Next Outfit");
                ImGui::SameLine();
                ImGui::TextUnformatted(labelText);
                ImGui::SameLine();
                HelpMarker(helpText);
                };

            if (snap.costumeCategory == static_cast<int>(CostumeCategory::Preset)) {
                const int curPreset = std::clamp(snap.presetCostumeType, 0, kMaxPresets - 1);
                char presetPreview[96]{};
                if (slotsMatchFighter && !slotSnap.presets[curPreset].label.empty()) {
                    std::snprintf(presetPreview, sizeof(presetPreview), "%s", slotSnap.presets[curPreset].label.c_str());
                }
                else {
                    std::snprintf(presetPreview, sizeof(presetPreview), "Default %02d", curPreset + 1);
                }

                const std::string activeFighterCode = GetFighterCodeById(snap.fighterId);
                ImGui::SetNextItemWidth(comboW);
                if (ImGui::BeginCombo("##PresetCombo", presetPreview)) {
                    std::vector<int> favP, otherP;
                    for (int pIdx = 0; pIdx < kMaxPresets; ++pIdx) {
                        const std::string favKey = std::to_string(snap.fighterId) + "_P" + std::to_string(pIdx + 1);
                        if (snap.favoriteOutfits.find(favKey) != snap.favoriteOutfits.end()) favP.push_back(pIdx);
                        else otherP.push_back(pIdx);
                    }
                    auto drawPresetRow = [&](int pIdx, bool isFav) {
                        char buf[96]{};
                        if (slotsMatchFighter && !slotSnap.presets[pIdx].label.empty())
                            std::snprintf(buf, sizeof(buf), "%s", slotSnap.presets[pIdx].label.c_str());
                        else
                            std::snprintf(buf, sizeof(buf), "Default %02d", pIdx + 1);
                        const std::string favKey = std::to_string(snap.fighterId) + "_P" + std::to_string(pIdx + 1);
                        const std::string disp = isFav ? (std::string("   ") + buf) : std::string(buf);
                        const bool isSel = (snap.presetCostumeType == pIdx);
                        const ImVec2 rowMin = ImGui::GetCursorScreenPos();
                        if (ImGui::Selectable((disp + "##p_" + std::to_string(pIdx)).c_str(), isSel)) {
                            snap.presetCostumeType = pIdx;
                            auto& mem = snap.charSlotMemory[snap.fighterId];
                            mem.costumeCategory = static_cast<int>(CostumeCategory::Preset);
                            mem.presetCostumeType = pIdx;
                            changed = true;
                            needCharRefresh = true;
                        }
                        if (isFav) {
                            const float lineH = ImGui::GetTextLineHeight();
                            DrawGoldStar(ImVec2(rowMin.x + 6.5f, rowMin.y + lineH * 0.5f), 4.6f);
                        }
                        if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                            if (isFav) snap.favoriteOutfits.erase(favKey);
                            else       snap.favoriteOutfits.insert(favKey);
                            changed = true;
                        }
                        if (ImGui::IsItemHovered() && !activeFighterCode.empty()) {
                            const int32_t presetCt = slotsMatchFighter ? slotSnap.presets[pIdx].costumeType : -1;
                            const std::string thumbPath = LookupPresetSlotThumbAssetPath(snap.fighterId, pIdx, activeFighterCode, presetCt);
                            ImTextureID texId = static_cast<ImTextureID>(0);
                            float tw = 0.0f, th = 0.0f;
                            if (!thumbPath.empty() && EnsureUeTexturePreview(thumbPath, texId, tw, th) && tw > 0.0f && th > 0.0f) {
                                ImGui::BeginTooltip();
                                ImGui::Text("%s", buf);
                                const float dispH = 136.0f;
                                ImGui::Image(texId, ImVec2(dispH * (tw / th), dispH));
                                ImGui::TextDisabled(isFav ? "Right-click to unfavorite" : "Right-click to favorite");
                                ImGui::EndTooltip();
                            }
                        }
                        if (isSel) ImGui::SetItemDefaultFocus();
                        };
                    for (int pIdx : favP) drawPresetRow(pIdx, true);
                    if (!favP.empty() && !otherP.empty()) ImGui::Separator();
                    for (int pIdx : otherP) drawPresetRow(pIdx, false);
                    ImGui::EndCombo();
                }
                drawPrevNextOutfitBtns("Preset", sourceOpts.size() > 1
                    ? "Choose from Default 01-04, or switch Outfit Source to use populated Custom or Shared slots. Right-click any outfit to favorite."
                    : "Choose from Default 01-04. Right-click any outfit to favorite.");
            }
            else if (snap.costumeCategory == static_cast<int>(CostumeCategory::CustomSlot) && !filledCustom.empty()) {
                if (std::find(filledCustom.begin(), filledCustom.end(), snap.customSlotIndex) == filledCustom.end()) {
                    snap.customSlotIndex = filledCustom.front();
                    if (g_pathACustomSavesReady.load(std::memory_order_acquire)) {
                        snap.charSlotMemory[snap.fighterId].customSlotIndex = snap.customSlotIndex;
                        changed = true;
                        needCharRefresh = true;
                    }
                }
                char slotPreview[96]{};
                std::snprintf(slotPreview, sizeof(slotPreview), "Custom Slot %02d", snap.customSlotIndex + 1);
                ImGui::SetNextItemWidth(comboW);
                if (ImGui::BeginCombo("##CustomSlotCombo", slotPreview)) {
                    std::vector<int> favC, otherC;
                    for (int sIdx : filledCustom) {
                        const std::string favKey = std::to_string(snap.fighterId) + "_C" + std::to_string(sIdx + 1);
                        if (snap.favoriteOutfits.find(favKey) != snap.favoriteOutfits.end()) favC.push_back(sIdx);
                        else otherC.push_back(sIdx);
                    }
                    auto drawCustomRow = [&](int sIdx, bool isFav) {
                        char buf[96]{};
                        std::snprintf(buf, sizeof(buf), "Custom Slot %02d", sIdx + 1);
                        const std::string favKey = std::to_string(snap.fighterId) + "_C" + std::to_string(sIdx + 1);
                        const std::string disp = isFav ? (std::string("   ") + buf) : std::string(buf);
                        const bool isSel = (snap.customSlotIndex == sIdx);
                        const ImVec2 rowMin = ImGui::GetCursorScreenPos();
                        if (ImGui::Selectable((disp + "##c_" + std::to_string(sIdx)).c_str(), isSel)) {
                            snap.customSlotIndex = sIdx;
                            auto& mem = snap.charSlotMemory[snap.fighterId];
                            mem.costumeCategory = static_cast<int>(CostumeCategory::CustomSlot);
                            mem.customSlotIndex = sIdx;
                            changed = true;
                            needCharRefresh = true;
                        }
                        if (isFav) {
                            const float lineH = ImGui::GetTextLineHeight();
                            DrawGoldStar(ImVec2(rowMin.x + 6.5f, rowMin.y + lineH * 0.5f), 4.6f);
                        }
                        if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                            if (isFav) snap.favoriteOutfits.erase(favKey);
                            else       snap.favoriteOutfits.insert(favKey);
                            changed = true;
                        }
                        if (ImGui::IsItemHovered()) {
                            ImGui::BeginTooltip();
                            ImGui::Text("%s", buf);
                            drawThumbPreview(snap.fighterId, sIdx, 136.0f);
                            ImGui::TextDisabled(isFav ? "Right-click to unfavorite" : "Right-click to favorite");
                            ImGui::EndTooltip();
                        }
                        if (isSel) ImGui::SetItemDefaultFocus();
                        };
                    for (int sIdx : favC) drawCustomRow(sIdx, true);
                    if (!favC.empty() && !otherC.empty()) ImGui::Separator();
                    for (int sIdx : otherC) drawCustomRow(sIdx, false);
                    ImGui::EndCombo();
                }
                drawPrevNextOutfitBtns("Custom Slot", "Shows only populated personal customization slots for this character. Hover to preview, right-click to favorite.");
            }
            else if (!filledShared.empty()) {
                if (std::find(filledShared.begin(), filledShared.end(), snap.sharedSlotIndex) == filledShared.end()) {
                    snap.sharedSlotIndex = filledShared.front();
                    if (g_pathACustomSavesReady.load(std::memory_order_acquire)) {
                        snap.charSlotMemory[snap.fighterId].sharedSlotIndex = snap.sharedSlotIndex;
                        changed = true;
                        needCharRefresh = true;
                    }
                }
                char sharedPreview[96]{};
                std::snprintf(sharedPreview, sizeof(sharedPreview), "Shared Slot %02d", snap.sharedSlotIndex + 1);
                ImGui::SetNextItemWidth(comboW);
                if (ImGui::BeginCombo("##SharedSlotCombo", sharedPreview)) {
                    std::vector<int> favS, otherS;
                    for (int sIdx : filledShared) {
                        const std::string favKey = std::to_string(snap.fighterId) + "_S" + std::to_string(sIdx + 1);
                        if (snap.favoriteOutfits.find(favKey) != snap.favoriteOutfits.end()) favS.push_back(sIdx);
                        else otherS.push_back(sIdx);
                    }
                    auto drawSharedRow = [&](int sIdx, bool isFav) {
                        char buf[96]{};
                        std::snprintf(buf, sizeof(buf), "Shared Slot %02d", sIdx + 1);
                        const std::string favKey = std::to_string(snap.fighterId) + "_S" + std::to_string(sIdx + 1);
                        const std::string disp = isFav ? (std::string("   ") + buf) : std::string(buf);
                        const bool isSel = (snap.sharedSlotIndex == sIdx);
                        const ImVec2 rowMin = ImGui::GetCursorScreenPos();
                        if (ImGui::Selectable((disp + "##s_" + std::to_string(sIdx)).c_str(), isSel)) {
                            snap.sharedSlotIndex = sIdx;
                            auto& mem = snap.charSlotMemory[snap.fighterId];
                            mem.costumeCategory = static_cast<int>(CostumeCategory::SharedSlot);
                            mem.sharedSlotIndex = sIdx;
                            changed = true;
                            needCharRefresh = true;
                        }
                        if (isFav) {
                            const float lineH = ImGui::GetTextLineHeight();
                            DrawGoldStar(ImVec2(rowMin.x + 6.5f, rowMin.y + lineH * 0.5f), 4.6f);
                        }
                        if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                            if (isFav) snap.favoriteOutfits.erase(favKey);
                            else       snap.favoriteOutfits.insert(favKey);
                            changed = true;
                        }
                        if (ImGui::IsItemHovered()) {
                            ImGui::BeginTooltip();
                            ImGui::Text("%s", buf);
                            drawThumbPreview(60 + (sIdx / 10), sIdx % 10, 136.0f);
                            ImGui::TextDisabled(isFav ? "Right-click to unfavorite" : "Right-click to favorite");
                            ImGui::EndTooltip();
                        }
                        if (isSel) ImGui::SetItemDefaultFocus();
                        };
                    for (int sIdx : favS) drawSharedRow(sIdx, true);
                    if (!favS.empty() && !otherS.empty()) ImGui::Separator();
                    for (int sIdx : otherS) drawSharedRow(sIdx, false);
                    ImGui::EndCombo();
                }
                drawPrevNextOutfitBtns("Shared Slot", "Shows only populated Shared Customization slots for this character. Hover to preview, right-click to favorite.");
            }
        }
        ImGui::EndDisabled();

        ImGui::Separator();

        // Camera Angle Selector (Main Menu tab order: 0, 1, 2, 3, 5, 6, 4)
        const int activeCamIdx = std::clamp(snap.selectedCamera, 0, kNumCameras - 1);
        const int activeCam00Var = (activeCamIdx == 0) ? g_activeCam00Variant.load(std::memory_order_acquire) : 0;
        const bool activeCam00HasVariants = (activeCamIdx == 0) && g_activeCam00HasVariants.load(std::memory_order_acquire);
        const int32_t activeProfFighterId = GetActiveProfileFighterId(snap);
        const std::string activeProfSlotTag = GetActiveOutfitSlotTag(snap);
        const std::string activeProfFighterLabel = GetFighterLabelById(activeProfFighterId);
        const std::string activeProfSlotLabel = GetOutfitSlotFriendlyName(activeProfSlotTag);
        const std::string activeCamProfileLabel = FormatCameraProfileLabel(activeCamIdx, activeCam00Var, activeCam00HasVariants);

        ImGui::AlignTextToFramePadding();
        ImGui::Text("Camera Angle:");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(205.0f);
        if (ImGui::BeginCombo("##CameraAngle", GetCameraDisplayLabel(activeCamIdx))) {
            for (int dispIdx = 0; dispIdx < kNumCameras; ++dispIdx) {
                const int seqNo = kCameraDisplayOrder[dispIdx];
                const bool isSel = (snap.selectedCamera == seqNo);
                if (ImGui::Selectable(GetCameraDisplayLabel(seqNo), isSel)) {
                    snap.selectedCamera = seqNo;
                    changed = true;
                    needCamApply = true;
                }
                if (isSel) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        HelpMarker("Camera Settings and Lighting & Scene Settings are saved separately per character, per outfit slot (Preset, Custom, or Shared), per camera angle (including per Title Screen camera variant when a character has multiple), and per Steam account.");

        CameraLightingProfile profCopy = GetCameraProfileCopy(snap, activeProfFighterId, activeProfSlotTag, activeCamIdx, activeCam00Var);
        bool profModified = false;

        if (ImGui::CollapsingHeader("Camera & Lighting Settings")) {
            ImGui::TextDisabled("Profile: %s | %s | %s",
                activeProfFighterLabel.c_str(), activeProfSlotLabel.c_str(), activeCamProfileLabel.c_str());
            ImGui::TextDisabled("Tip: Right-click any slider to reset | Ctrl+Click to type exact value");

            auto sliderReset = [&](const char* label, float* val, float minV, float maxV, const char* fmt, float defVal) {
                if (ImGui::SliderFloat(label, val, minV, maxV, fmt)) profModified = true;
                if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                    *val = defVal;
                    profModified = true;
                }
                if (ImGui::IsItemHovered() && !ImGui::IsItemActive()) {
                    ImGui::SetTooltip("Right-click to reset | Ctrl+Click to type exact value");
                }
                };

            sliderReset("Camera Height", &profCopy.camHeight, -150.0f, 150.0f, "%.1f", 0.0f);
            sliderReset("Camera Rotation", &profCopy.camRotation, -180.0f, 180.0f, "%.1f deg", 0.0f);
            sliderReset("Camera Distance", &profCopy.camDistance, -200.0f, 200.0f, "%.1f", 0.0f);
            sliderReset("Camera Horizontal", &profCopy.camHorizontal, -150.0f, 150.0f, "%.1f", 0.0f);
            const char* apFmt = (profCopy.aperture <= 0.05f) ? "0.0 (Vanilla)" : "%.1f";
            sliderReset("Aperture", &profCopy.aperture, 0.0f, 22.0f, apFmt, 0.0f);

            ImGui::Separator();

            sliderReset("Light Rotation", &profCopy.lightRotation, -180.0f, 180.0f, "%.1f deg", 0.0f);
            sliderReset("Light Height", &profCopy.lightHeight, -150.0f, 150.0f, "%.1f", 0.0f);
            sliderReset("Light Distance", &profCopy.lightDistance, -200.0f, 200.0f, "%.1f", 0.0f);
            sliderReset("Scene Brightness", &profCopy.sceneBrightness, -5.0f, 5.0f, "%.2f", 0.0f);
            const char* skyFmt = (std::fabs(profCopy.skyLightIntensity - 30.0f) <= 0.05f) ? "30.0 (Vanilla)" : "%.1f";
            sliderReset("SkyLight Intensity", &profCopy.skyLightIntensity, 0.0f, 150.0f, skyFmt, 30.0f);
            sliderReset("Smoke Offset", &profCopy.smokeOffset, -300.0f, 300.0f, "%.1f", 0.0f);

            if (ImGui::Button("Reset Profile (This Slot & Angle)")) {
                profCopy = CameraLightingProfile{};
                profModified = true;
            }
            ImGui::SameLine();
            HelpMarker("Resets all Camera and Lighting & Scene settings for the currently active character, outfit slot, and camera angle back to default.");
        }

        if (ImGui::CollapsingHeader("Camera & Lighting Presets")) {
            // 1. Copy current Camera & Lighting profile to another Camera Angle (or all angles)
            static int s_copyTargetCam = 0;
            ImGui::TextDisabled("Copy Current Profile (%s | %s | %s)",
                activeProfFighterLabel.c_str(), activeProfSlotLabel.c_str(), activeCamProfileLabel.c_str());

            ImGui::SetNextItemWidth(190.0f);
            if (ImGui::BeginCombo("##CopyTargetCam", GetCameraDisplayLabel(s_copyTargetCam))) {
                for (int dispIdx = 0; dispIdx < kNumCameras; ++dispIdx) {
                    const int seqNo = kCameraDisplayOrder[dispIdx];
                    const bool isSel = (s_copyTargetCam == seqNo);
                    if (ImGui::Selectable(GetCameraDisplayLabel(seqNo), isSel)) {
                        s_copyTargetCam = seqNo;
                    }
                    if (isSel) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            if (ImGui::Button("Copy to Angle")) {
                const int dstVar = (s_copyTargetCam == 0) ? activeCam00Var : 0;
                GetOrCreateCameraProfile(snap, activeProfFighterId, activeProfSlotTag, s_copyTargetCam, dstVar) = profCopy;
                changed = true;
                if (snap.showStatusToast) {
                    PushStatusToast("Copied profile to " + FormatCameraProfileLabel(s_copyTargetCam, dstVar, s_copyTargetCam == 0 && activeCam00HasVariants));
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("All Angles")) {
                for (int c = 0; c < kNumCameras; ++c) {
                    GetOrCreateCameraProfile(snap, activeProfFighterId, activeProfSlotTag, c, (c == 0) ? activeCam00Var : 0) = profCopy;
                }
                changed = true;
                if (snap.showStatusToast) {
                    PushStatusToast("Copied profile to all camera angles");
                }
            }

            // 2. Copy current Camera & Lighting profile to another Outfit of this character (or all outfits)
            struct OutfitTarget { std::string tag; std::string label; };
            std::vector<OutfitTarget> charOutfits;
            charOutfits.reserve(44);
            for (int p = 0; p < kMaxPresets; ++p) {
                charOutfits.push_back({ "P" + std::to_string(p + 1), FormatTwoDigitSlotLabel("Default", p + 1) });
            }
            if (g_pathACustomSavesReady.load(std::memory_order_acquire)) {
                PathASlotIndex idxCopy{};
                {
                    std::lock_guard<std::mutex> lock(g_pathASlotIndexMutex);
                    idxCopy = g_pathASlotIndex;
                }
                if (idxCopy.ready) {
                    if (activeProfFighterId >= 0 && activeProfFighterId < 60) {
                        for (int s = 0; s < kMaxCustomSlots; ++s) {
                            if (idxCopy.customFilled[activeProfFighterId][s]) {
                                charOutfits.push_back({ "C" + std::to_string(s + 1), FormatTwoDigitSlotLabel("Custom Slot", s + 1) });
                            }
                        }
                    }
                    for (int s = 0; s < kMaxSharedSlots; ++s) {
                        if (!idxCopy.sharedFilled[s]) continue;
                        if (SharedSlotHiddenFor(idxCopy, s, activeProfFighterId)) continue;
                        charOutfits.push_back({ "S" + std::to_string(s + 1), FormatTwoDigitSlotLabel("Shared Slot", s + 1) });
                    }
                }
            }

            static int s_copyTargetOutfitIdx = 0;
            if (s_copyTargetOutfitIdx >= static_cast<int>(charOutfits.size())) s_copyTargetOutfitIdx = 0;
            ImGui::SetNextItemWidth(175.0f);
            if (ImGui::BeginCombo("##CopyTargetOutfit", charOutfits[s_copyTargetOutfitIdx].label.c_str())) {
                for (int i = 0; i < static_cast<int>(charOutfits.size()); ++i) {
                    const bool isSel = (i == s_copyTargetOutfitIdx);
                    if (ImGui::Selectable(charOutfits[i].label.c_str(), isSel)) {
                        s_copyTargetOutfitIdx = i;
                    }
                    if (isSel) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            if (ImGui::Button("Copy to Outfit")) {
                const auto& dst = charOutfits[s_copyTargetOutfitIdx];
                GetOrCreateCameraProfile(snap, activeProfFighterId, dst.tag, activeCamIdx, activeCam00Var) = profCopy;
                changed = true;
                if (snap.showStatusToast) {
                    PushStatusToast("Copied profile to " + dst.label);
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("All Outfits")) {
                for (const auto& dst : charOutfits) {
                    GetOrCreateCameraProfile(snap, activeProfFighterId, dst.tag, activeCamIdx, activeCam00Var) = profCopy;
                }
                changed = true;
                if (snap.showStatusToast) {
                    PushStatusToast("Copied profile to all outfits of " + activeProfFighterLabel);
                }
            }

            ImGui::Separator();

            // 3. Human-readable .txt Preset Import / Export (Presets\ only, auto-refreshed)
            if (!g_presetTxtScanned) RefreshPresetTxtFileList();
            PollPresetsFolderAutoRefresh();

            static bool        s_showAllPresets = false;
            static bool        s_openOverwritePopup = false;
            static std::string s_pendingOverwriteFileMsg;
            static bool        s_openRestoreBackupPopup = false;
            static std::string s_pendingRestoreFolder;
            static std::string s_pendingRestoreLabel;

            std::string dataParentPrefix;
            if (!g_modulePathW.empty()) {
                const size_t fileSlash = g_modulePathW.find_last_of(L"\\/");
                if (fileSlash != std::wstring::npos && fileSlash > 0) {
                    const size_t parentSlash = g_modulePathW.find_last_of(L"\\/", fileSlash - 1);
                    const std::wstring parentDir = (parentSlash != std::wstring::npos)
                        ? g_modulePathW.substr(parentSlash + 1, fileSlash - parentSlash - 1)
                        : g_modulePathW.substr(0, fileSlash);
                    if (!parentDir.empty()) {
                        dataParentPrefix = WideToUtf8(parentDir) + "\\";
                    }
                }
            }

            ImGui::TextDisabled("Presets");
            if (ImGui::Button("Export Current")) {
                std::string fileNameOnly;
                const std::string targetRel = BuildPresetRelativePath(
                    "Presets", activeProfFighterLabel, activeProfSlotTag,
                    activeCamIdx, activeCam00Var, activeCam00HasVariants, fileNameOnly);
                if (PresetFileExists(targetRel)) {
                    s_pendingOverwriteFileMsg = fileNameOnly;
                    s_openOverwritePopup = true;
                }
                else {
                    std::string exportedName;
                    if (ExportCameraProfileToTxt(activeProfFighterId, activeProfFighterLabel, activeProfSlotTag,
                        activeCamIdx, profCopy, exportedName, activeCam00Var, activeCam00HasVariants))
                    {
                        if (snap.showStatusToast) {
                            PushStatusToast("Exported preset: " + exportedName);
                        }
                    }
                    else if (snap.showStatusToast) {
                        PushStatusToast("Failed to export preset");
                    }
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("Open Folder")) {
                EnsureDirRecursive(g_presetsDirW);
                g_pendingShellUrl = WideToUtf8(g_presetsDirW);
            }
            ImGui::SameLine();
            {
                const std::string presetsLocLabel = dataParentPrefix + "TekkenCustomTitleScreen\\Presets\\";
                const std::string helpMsg =
                    "Exports the active character/outfit/camera preset to a human-readable .txt file inside " +
                    presetsLocLabel + "<Character>\\<Camera>\\.\n\n"
                    "You can edit values in a text editor or share .txt files with others. The list auto-refreshes when files change.";
                HelpMarker(helpMsg.c_str());
            }

            if (s_openOverwritePopup) {
                ImGui::OpenPopup("Overwrite Existing Preset?##OverwritePresetModal");
                s_openOverwritePopup = false;
            }
            if (ImGui::BeginPopupModal("Overwrite Existing Preset?##OverwritePresetModal", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
                ImGui::Text("A preset file with this name already exists:");
                ImGui::TextDisabled("%s", s_pendingOverwriteFileMsg.c_str());
                ImGui::Text("Do you want to overwrite it?");
                ImGui::Separator();
                if (ImGui::Button("Overwrite", ImVec2(110.0f, 0.0f))) {
                    std::string exportedName;
                    if (ExportCameraProfileToTxt(activeProfFighterId, activeProfFighterLabel, activeProfSlotTag,
                        activeCamIdx, profCopy, exportedName, activeCam00Var, activeCam00HasVariants))
                    {
                        if (snap.showStatusToast) {
                            PushStatusToast("Overwrote preset: " + exportedName);
                        }
                    }
                    else if (snap.showStatusToast) {
                        PushStatusToast("Failed to overwrite preset");
                    }
                    ImGui::CloseCurrentPopup();
                }
                ImGui::SameLine();
                if (ImGui::Button("Cancel", ImVec2(110.0f, 0.0f))) {
                    ImGui::CloseCurrentPopup();
                }
                ImGui::EndPopup();
            }

            ImGui::Checkbox("Show all presets", &s_showAllPresets);
            ImGui::SameLine();
            HelpMarker("When unchecked, only presets matching the active character and camera angle are shown (outfit slot is not locked).\n\nCheck to show all presets across characters and cameras inside Presets\\.");

            std::vector<const PresetTxtEntry*> visibleEntries;
            visibleEntries.reserve(g_presetTxtFiles.size());
            int selectedVisibleIdx = 0;
            for (const auto& entry : g_presetTxtFiles) {
                if (!s_showAllPresets) {
                    if (!entry.hasMetadata) continue;
                    if (entry.fighterId != activeProfFighterId) continue;
                    if (entry.camIdx != activeCamIdx) continue;
                    if (activeCamIdx == 0 && entry.camVariant != activeCam00Var) continue;
                }
                if (entry.relPath == g_selectedPresetRelPath) {
                    selectedVisibleIdx = static_cast<int>(visibleEntries.size());
                }
                visibleEntries.push_back(&entry);
            }

            if (visibleEntries.empty()) {
                if (s_showAllPresets) {
                    ImGui::TextDisabled("No .txt presets found in TekkenCustomTitleScreen\\Presets\\");
                }
                else {
                    ImGui::TextDisabled("No compatible .txt presets for %s / %s",
                        activeProfFighterLabel.c_str(), activeCamProfileLabel.c_str());
                }
            }
            else {
                selectedVisibleIdx = std::clamp(selectedVisibleIdx, 0, static_cast<int>(visibleEntries.size()) - 1);
                const PresetTxtEntry* curEntry = visibleEntries[selectedVisibleIdx];
                g_selectedPresetRelPath = curEntry->relPath;

                ImGui::SetNextItemWidth(285.0f);
                if (ImGui::BeginCombo("##PresetTxtCombo", curEntry->displayLabel.c_str())) {
                    for (int i = 0; i < static_cast<int>(visibleEntries.size()); ++i) {
                        const PresetTxtEntry* e = visibleEntries[i];
                        const bool isSel = (i == selectedVisibleIdx);
                        if (ImGui::Selectable(e->displayLabel.c_str(), isSel)) {
                            g_selectedPresetRelPath = e->relPath;
                            curEntry = e;
                        }
                        if (isSel) ImGui::SetItemDefaultFocus();
                    }
                    ImGui::EndCombo();
                }
                ImGui::SameLine();
                if (ImGui::Button("Import")) {
                    const std::string relPath = curEntry->relPath;
                    const std::string dispName = curEntry->displayLabel;
                    CameraLightingProfile imported{};
                    bool hasMeta = false;
                    int32_t impFid = -1;
                    int impCam = -1;
                    int impVar = 0;
                    if (ImportCameraProfileFromTxt(relPath, imported, &hasMeta, &impFid, &impCam, &impVar)) {
                        const bool isMismatch = hasMeta && (
                            impFid != activeProfFighterId ||
                            impCam != activeCamIdx ||
                            (activeCamIdx == 0 && impVar != activeCam00Var));
                        profCopy = imported;
                        profModified = true;
                        if (snap.showStatusToast) {
                            PushStatusToast(std::string(isMismatch ? "Imported (cross-character/camera): " : "Imported preset: ") + dispName);
                        }
                    }
                    else if (snap.showStatusToast) {
                        PushStatusToast("Failed to import preset: " + dispName);
                    }
                }
            }

            // 4. Full Backups (Backups\ only, timestamped snapshots)
            ImGui::Separator();
            ImGui::TextDisabled("Backups");

            if (ImGui::Button("Export All")) {
                const int count = ExportAllModifiedCameraProfilesToBackup(snap);
                if (snap.showStatusToast) {
                    if (count > 0) {
                        PushStatusToast("Exported " + std::to_string(count) + " presets");
                    }
                    else if (count == 0) {
                        PushStatusToast("No modified presets to export");
                    }
                    else {
                        PushStatusToast("Failed to export presets");
                    }
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("Open Backups")) {
                EnsureDirRecursive(g_backupsDirW);
                g_pendingShellUrl = WideToUtf8(g_backupsDirW);
            }
            ImGui::SameLine();
            {
                const std::string backupsLocLabel = dataParentPrefix + "TekkenCustomTitleScreen\\Backups\\";
                const std::string helpMsg =
                    "Export All saves every edited Camera & Lighting profile into a timestamped snapshot folder inside " +
                    backupsLocLabel + ".\n\n"
                    "Select any snapshot below and click Restore Backup to restore all saved profiles back to their original character, outfit slot, and camera angle.";
                HelpMarker(helpMsg.c_str());
            }

            if (g_backupSnapshots.empty()) {
                ImGui::TextDisabled("No backups found in TekkenCustomTitleScreen\\Backups\\");
            }
            else {
                int selectedBackupIdx = 0;
                for (int i = 0; i < static_cast<int>(g_backupSnapshots.size()); ++i) {
                    if (g_backupSnapshots[i].folderName == g_selectedBackupFolder) {
                        selectedBackupIdx = i;
                        break;
                    }
                }
                const BackupSnapshotEntry* curBackup = &g_backupSnapshots[selectedBackupIdx];
                g_selectedBackupFolder = curBackup->folderName;

                ImGui::SetNextItemWidth(250.0f);
                if (ImGui::BeginCombo("##BackupSnapshotCombo", curBackup->displayLabel.c_str())) {
                    for (int i = 0; i < static_cast<int>(g_backupSnapshots.size()); ++i) {
                        const BackupSnapshotEntry* b = &g_backupSnapshots[i];
                        const bool isSel = (i == selectedBackupIdx);
                        if (ImGui::Selectable(b->displayLabel.c_str(), isSel)) {
                            g_selectedBackupFolder = b->folderName;
                            curBackup = b;
                        }
                        if (isSel) ImGui::SetItemDefaultFocus();
                    }
                    ImGui::EndCombo();
                }
                ImGui::SameLine();
                if (ImGui::Button("Restore Backup")) {
                    s_pendingRestoreFolder = curBackup->folderName;
                    s_pendingRestoreLabel = curBackup->displayLabel;
                    s_openRestoreBackupPopup = true;
                }
            }

            if (s_openRestoreBackupPopup) {
                ImGui::OpenPopup("Restore Backup?##RestoreBackupModal");
                s_openRestoreBackupPopup = false;
            }
            if (ImGui::BeginPopupModal("Restore Backup?##RestoreBackupModal", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
                ImGui::Text("Restore all presets from this backup snapshot?");
                ImGui::TextDisabled("%s", s_pendingRestoreLabel.c_str());
                ImGui::TextWrapped("Matching character/outfit/camera profiles will be overwritten.");
                ImGui::Separator();
                if (ImGui::Button("Restore", ImVec2(110.0f, 0.0f))) {
                    const int restored = RestoreBackupSnapshot(s_pendingRestoreFolder, snap);
                    if (restored > 0) {
                        profCopy = GetCameraProfileCopy(snap, activeProfFighterId, activeProfSlotTag, activeCamIdx, activeCam00Var);
                        changed = true;
                        if (snap.showStatusToast) {
                            PushStatusToast("Restored " + std::to_string(restored) + (restored == 1 ? " preset from backup" : " presets from backup"));
                        }
                    }
                    else if (snap.showStatusToast) {
                        PushStatusToast("Failed to restore backup");
                    }
                    ImGui::CloseCurrentPopup();
                }
                ImGui::SameLine();
                if (ImGui::Button("Cancel", ImVec2(110.0f, 0.0f))) {
                    ImGui::CloseCurrentPopup();
                }
                ImGui::EndPopup();
            }
        }

        if (profModified) {
            GetOrCreateCameraProfile(snap, activeProfFighterId, activeProfSlotTag, activeCamIdx, activeCam00Var) = profCopy;
            changed = true;
        }

        {
            char favHeader[64]{};
            std::snprintf(favHeader, sizeof(favHeader), "Favorites (%zu chars, %zu outfits)###FavoritesSection",
                snap.favoriteFighters.size(), snap.favoriteOutfits.size());
            if (ImGui::CollapsingHeader(favHeader)) {
                const bool favJumpDisabled = (snap.scopeMode == static_cast<int>(ScopeMode::FollowMainMenuSettings));
                if (snap.favoriteFighters.empty() && snap.favoriteOutfits.empty()) {
                    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                    ImGui::TextWrapped("No favorites yet. Right-click any character or outfit in the dropdowns above to star it.");
                    ImGui::PopStyleColor();
                }
                else {
                    if (favJumpDisabled) {
                        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                        ImGui::TextWrapped("Uncheck 'Sync with Main Menu Character Display Settings' to jump to favorites.");
                        ImGui::PopStyleColor();
                    }
                    else {
                        ImGui::TextDisabled("Click any favorite to equip it. Click [x] or right-click to remove.");
                    }
                    if (ImGui::SmallButton("Clear All Favorites##clearAllFavs")) {
                        snap.favoriteFighters.clear();
                        snap.favoriteOutfits.clear();
                        changed = true;
                    }

                    if (!snap.favoriteFighters.empty()) {
                        ImGui::Separator();
                        ImGui::TextUnformatted("Favorite Characters:");
                        std::vector<std::pair<std::string, int32_t>> sortedChars;
                        sortedChars.reserve(snap.favoriteFighters.size());
                        for (int32_t fid : snap.favoriteFighters) {
                            sortedChars.emplace_back(GetFighterLabelById(fid), fid);
                        }
                        std::sort(sortedChars.begin(), sortedChars.end());

                        int32_t removeCharId = -999;
                        const float listH = std::min(125.0f, std::max(28.0f, static_cast<float>(sortedChars.size()) * 22.0f + 6.0f));
                        ImGui::BeginChild("##FavCharsList", ImVec2(0.0f, listH), true);
                        for (const auto& [label, fid] : sortedChars) {
                            const bool isCur = (!favJumpDisabled && snap.fighterId == fid);
                            const float rmW = 22.0f;
                            const ImVec2 rowMin = ImGui::GetCursorScreenPos();
                            ImGui::BeginDisabled(favJumpDisabled);
                            if (ImGui::Selectable(("   " + label + "##favc_" + std::to_string(fid)).c_str(), isCur, 0,
                                ImVec2(std::max(60.0f, ImGui::GetContentRegionAvail().x - rmW - 6.0f), 0.0f)))
                            {
                                snap.fighterId = fid;
                                auto itMem = snap.charSlotMemory.find(fid);
                                if (itMem != snap.charSlotMemory.end() && itMem->second.costumeCategory >= 0) {
                                    snap.costumeCategory = itMem->second.costumeCategory;
                                    snap.presetCostumeType = std::clamp(itMem->second.presetCostumeType, 0, kMaxPresets - 1);
                                    snap.customSlotIndex = std::clamp(itMem->second.customSlotIndex, 0, kMaxCustomSlots - 1);
                                    snap.sharedSlotIndex = std::clamp(itMem->second.sharedSlotIndex, 0, kMaxSharedSlots - 1);
                                }
                                else {
                                    snap.costumeCategory = static_cast<int>(CostumeCategory::Preset);
                                    snap.presetCostumeType = 0;
                                }
                                changed = true;
                                needCharRefresh = true;
                            }
                            ImGui::EndDisabled();
                            DrawGoldStar(ImVec2(rowMin.x + 6.5f, rowMin.y + ImGui::GetTextLineHeight() * 0.5f), 4.6f);
                            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                                removeCharId = fid;
                            }
                            if (ImGui::IsItemHovered()) {
                                const std::string fCode = GetFighterCodeById(fid);
                                ImTextureID texId = static_cast<ImTextureID>(0);
                                float tw = 0.0f, th = 0.0f;
                                if (!fCode.empty()) {
                                    const std::string selPath = "/Game/UI/Rep_Texture/CS_Character_Thumb_Selected/T_UI_CS_Character_Thumb_Selected_" + fCode + ".T_UI_CS_Character_Thumb_Selected_" + fCode;
                                    if (EnsureUeTexturePreview(selPath, texId, tw, th) && tw > 0.0f && th > 0.0f) {
                                        ImGui::BeginTooltip();
                                        ImGui::Text("%s", label.c_str());
                                        const float dispH = 136.0f;
                                        ImGui::Image(texId, ImVec2(dispH * (tw / th), dispH));
                                        ImGui::TextDisabled("Click to select | Right-click to remove");
                                        ImGui::EndTooltip();
                                    }
                                }
                            }
                            ImGui::SameLine(0.0f, 4.0f);
                            if (ImGui::SmallButton(("x##rmfavc_" + std::to_string(fid)).c_str())) {
                                removeCharId = fid;
                            }
                        }
                        ImGui::EndChild();
                        if (removeCharId != -999) {
                            snap.favoriteFighters.erase(removeCharId);
                            changed = true;
                        }
                    }

                    if (!snap.favoriteOutfits.empty()) {
                        ImGui::Separator();
                        ImGui::TextUnformatted("Favorite Outfits:");
                        struct FavOutfitRow {
                            std::string key;
                            std::string sortLabel;
                            int32_t     fid = 0;
                            char        kind = 'P';
                            int         slot1Based = 1;
                        };
                        std::vector<FavOutfitRow> sortedOutfits;
                        sortedOutfits.reserve(snap.favoriteOutfits.size());
                        for (const auto& fk : snap.favoriteOutfits) {
                            const size_t us = fk.find('_');
                            if (us == std::string::npos || us + 2 > fk.size()) continue;
                            try {
                                const int32_t fid = std::stoi(fk.substr(0, us));
                                const std::string tag = fk.substr(us + 1);
                                const char kind = tag[0];
                                const int num = std::stoi(tag.substr(1));
                                FavOutfitRow r{};
                                r.key = fk;
                                r.fid = fid;
                                r.kind = kind;
                                r.slot1Based = num;
                                r.sortLabel = GetFighterLabelById(fid) + " - " + GetOutfitSlotFriendlyName(tag);
                                sortedOutfits.push_back(std::move(r));
                            }
                            catch (...) {}
                        }
                        std::sort(sortedOutfits.begin(), sortedOutfits.end(),
                            [](const FavOutfitRow& a, const FavOutfitRow& b) { return a.sortLabel < b.sortLabel; });

                        std::string removeOutfitKey;
                        const float listH = std::min(150.0f, std::max(28.0f, static_cast<float>(sortedOutfits.size()) * 22.0f + 6.0f));
                        ImGui::BeginChild("##FavOutfitsList", ImVec2(0.0f, listH), true);
                        for (const auto& r : sortedOutfits) {
                            const bool isCur = (!favJumpDisabled && snap.fighterId == r.fid && (
                                (r.kind == 'P' && snap.costumeCategory == static_cast<int>(CostumeCategory::Preset) && snap.presetCostumeType == r.slot1Based - 1) ||
                                (r.kind == 'C' && snap.costumeCategory == static_cast<int>(CostumeCategory::CustomSlot) && snap.customSlotIndex == r.slot1Based - 1) ||
                                (r.kind == 'S' && snap.costumeCategory == static_cast<int>(CostumeCategory::SharedSlot) && snap.sharedSlotIndex == r.slot1Based - 1)));
                            const float rmW = 22.0f;
                            const ImVec2 rowMin = ImGui::GetCursorScreenPos();
                            ImGui::BeginDisabled(favJumpDisabled);
                            if (ImGui::Selectable(("   " + r.sortLabel + "##favo_" + r.key).c_str(), isCur, 0,
                                ImVec2(std::max(60.0f, ImGui::GetContentRegionAvail().x - rmW - 6.0f), 0.0f)))
                            {
                                snap.fighterId = r.fid;
                                auto& mem = snap.charSlotMemory[r.fid];
                                if (r.kind == 'P') {
                                    snap.costumeCategory = static_cast<int>(CostumeCategory::Preset);
                                    snap.presetCostumeType = std::clamp(r.slot1Based - 1, 0, kMaxPresets - 1);
                                    mem.costumeCategory = snap.costumeCategory;
                                    mem.presetCostumeType = snap.presetCostumeType;
                                }
                                else if (r.kind == 'C') {
                                    snap.costumeCategory = static_cast<int>(CostumeCategory::CustomSlot);
                                    snap.customSlotIndex = std::clamp(r.slot1Based - 1, 0, kMaxCustomSlots - 1);
                                    mem.costumeCategory = snap.costumeCategory;
                                    mem.customSlotIndex = snap.customSlotIndex;
                                }
                                else if (r.kind == 'S') {
                                    snap.costumeCategory = static_cast<int>(CostumeCategory::SharedSlot);
                                    snap.sharedSlotIndex = std::clamp(r.slot1Based - 1, 0, kMaxSharedSlots - 1);
                                    mem.costumeCategory = snap.costumeCategory;
                                    mem.sharedSlotIndex = snap.sharedSlotIndex;
                                }
                                changed = true;
                                needCharRefresh = true;
                            }
                            ImGui::EndDisabled();
                            DrawGoldStar(ImVec2(rowMin.x + 6.5f, rowMin.y + ImGui::GetTextLineHeight() * 0.5f), 4.6f);
                            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                                removeOutfitKey = r.key;
                            }
                            if (ImGui::IsItemHovered()) {
                                ImTextureID texId = static_cast<ImTextureID>(0);
                                float tw = 0.0f, th = 0.0f;
                                bool hasPreview = false;
                                if (r.kind == 'P') {
                                    const std::string fCode = GetFighterCodeById(r.fid);
                                    const int pIdx = std::clamp(r.slot1Based - 1, 0, kMaxPresets - 1);
                                    if (!fCode.empty()) {
                                        const std::string thumbPath = LookupPresetSlotThumbAssetPath(r.fid, pIdx, fCode, -1);
                                        if (!thumbPath.empty() && EnsureUeTexturePreview(thumbPath, texId, tw, th) && tw > 0.0f && th > 0.0f) {
                                            hasPreview = true;
                                        }
                                    }
                                }
                                else if (r.kind == 'C') {
                                    const int sIdx = std::clamp(r.slot1Based - 1, 0, kMaxCustomSlots - 1);
                                    if (EnsureSlotThumbnailPreview(r.fid, sIdx, texId, tw, th) && tw > 0.0f && th > 0.0f) {
                                        hasPreview = true;
                                    }
                                }
                                else if (r.kind == 'S') {
                                    const int sIdx = std::clamp(r.slot1Based - 1, 0, kMaxSharedSlots - 1);
                                    if (EnsureSlotThumbnailPreview(60 + (sIdx / 10), sIdx % 10, texId, tw, th) && tw > 0.0f && th > 0.0f) {
                                        hasPreview = true;
                                    }
                                }
                                if (hasPreview) {
                                    ImGui::BeginTooltip();
                                    ImGui::Text("%s", r.sortLabel.c_str());
                                    const float dispH = 136.0f;
                                    ImGui::Image(texId, ImVec2(dispH * (tw / th), dispH));
                                    ImGui::TextDisabled("Click to equip | Right-click to remove");
                                    ImGui::EndTooltip();
                                }
                            }
                            ImGui::SameLine(0.0f, 4.0f);
                            if (ImGui::SmallButton(("x##rmfavo_" + r.key).c_str())) {
                                removeOutfitKey = r.key;
                            }
                        }
                        ImGui::EndChild();
                        if (!removeOutfitKey.empty()) {
                            snap.favoriteOutfits.erase(removeOutfitKey);
                            changed = true;
                        }
                    }
                }
            }
        }

        if (ImGui::CollapsingHeader("Randomize & Auto-Cycle")) {
            const bool randDisabled = (snap.scopeMode == static_cast<int>(ScopeMode::FollowMainMenuSettings));
            if (randDisabled) {
                ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                ImGui::TextWrapped("Uncheck 'Sync with Main Menu Character Display Settings' to use Randomize & Auto-Cycle.");
                ImGui::PopStyleColor();
            }
            ImGui::BeginDisabled(randDisabled);
            if (ImGui::Checkbox("Enable Randomize on Boot", &snap.randomizeOnBoot)) changed = true;
            ImGui::SameLine();
            HelpMarker("Automatically picks a random character and outfit each time Tekken 8 launches, or cycles automatically while on the Title Screen.\n\nRight-click any Character or Outfit in the dropdowns above to mark it as a Favorite.");

            if (ImGui::Button("Roll Random Now")) {
                if (g_onTitleScreen.load(std::memory_order_acquire)) {
                    g_controlsLockedSwap.store(true, std::memory_order_release);
                }
                g_pendingRollRandom.store(true, std::memory_order_release);
            }

            // Dynamic Include/Exclude Current Outfit button
            {
                const std::string curSlotTag = (snap.costumeCategory == static_cast<int>(CostumeCategory::Preset))
                    ? ("P" + std::to_string(std::clamp(snap.presetCostumeType, 0, kMaxPresets - 1) + 1))
                    : (snap.costumeCategory == static_cast<int>(CostumeCategory::CustomSlot))
                    ? ("C" + std::to_string(std::clamp(snap.customSlotIndex, 0, kMaxCustomSlots - 1) + 1))
                    : ("S" + std::to_string(std::clamp(snap.sharedSlotIndex, 0, kMaxSharedSlots - 1) + 1));
                const std::string curOutfitKey = std::to_string(snap.fighterId) + "_" + curSlotTag;
                const bool inList = (snap.randomizeOutfitList.find(curOutfitKey) != snap.randomizeOutfitList.end());
                const bool isWL = (snap.randomizeListMode == 1);
                const char* dynLabel = isWL
                    ? (inList ? "Remove Current##dynRand" : "Include Current##dynRand")
                    : (inList ? "Re-include Current##dynRand" : "Exclude Current##dynRand");
                ImGui::SameLine();
                if (ImGui::Button(dynLabel)) {
                    if (inList) snap.randomizeOutfitList.erase(curOutfitKey);
                    else        snap.randomizeOutfitList.insert(curOutfitKey);
                    changed = true;
                    if (snap.showStatusToast) {
                        const char* verb = isWL
                            ? (inList ? "Removed from Whitelist: " : "Added to Whitelist: ")
                            : (inList ? "Removed from Blacklist: " : "Added to Blacklist: ");
                        PushStatusToast(std::string(verb) + GetFighterLabelById(snap.fighterId) + " - " + GetOutfitSlotFriendlyName(curSlotTag));
                    }
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip(isWL
                        ? "Quickly add or remove the current character & outfit from your Whitelist."
                        : "Quickly exclude or re-include the current character & outfit in your Blacklist.");
                }
            }

            const char* modeItems[] = { "Blacklist (Exclude Checked)", "Whitelist (Only Checked)" };
            ImGui::SetNextItemWidth(220.0f);
            if (ImGui::Combo("Filter Mode", &snap.randomizeListMode, modeItems, 2)) changed = true;

            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("Outfit Pools:");
            ImGui::SameLine();
            if (ImGui::Checkbox("Presets##randP", &snap.randomizeIncludePresets)) changed = true;
            ImGui::SameLine();
            if (ImGui::Checkbox("Custom##randC", &snap.randomizeIncludeCustom)) changed = true;
            ImGui::SameLine();
            if (ImGui::Checkbox("Shared##randS", &snap.randomizeIncludeShared)) changed = true;
            ImGui::SameLine();
            HelpMarker("Choose which outfit categories can be rolled by the Randomizer: Default Presets (01-04), Character Custom Slots, and/or Shared Custom Slots.");

            // Favorites Weighting & Favorites-Only Toggle
            if (ImGui::Checkbox("Favorites Only##randFavOnly", &snap.randomizeFavoritesOnly)) changed = true;
            ImGui::SameLine();
            HelpMarker("Restricts random rolls to your starred Favorite Characters and Favorite Outfits. When unchecked, use Fav Weight (1x-5x) to make Favorites appear more frequently.");
            if (!snap.randomizeFavoritesOnly) {
                ImGui::SameLine();
                ImGui::SetNextItemWidth(110.0f);
                if (ImGui::SliderInt("Fav Weight##randFavW", &snap.randomizeFavoriteWeight, 1, 5, "%dx")) changed = true;
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("1x = equal odds. 2x-5x makes starred Favorites appear more often in rolls.");
                }
            }
            ImGui::TextDisabled("Favorites: %zu chars, %zu outfits (manage in Favorites above)",
                snap.favoriteFighters.size(), snap.favoriteOutfits.size());

            // Randomize Camera Angle
            ImGui::Separator();
            if (ImGui::Checkbox("Randomize Camera Angle##randCam", &snap.randomizeCameraAngle)) changed = true;
            ImGui::SameLine();
            HelpMarker("Also picks a random camera angle from the checked angles below on boot, on Roll Random Now, or during Auto-Cycle.");
            if (snap.randomizeCameraAngle) {
                ImGui::Indent(12.0f);
                if (ImGui::BeginTable("##RandCamGrid", 2, ImGuiTableFlags_SizingStretchSame)) {
                    for (int dispIdx = 0; dispIdx < kNumCameras; ++dispIdx) {
                        const int seqNo = kCameraDisplayOrder[dispIdx];
                        ImGui::TableNextColumn();
                        bool camAllowed = ((snap.randomizeCameraMask & (1u << seqNo)) != 0);
                        char cbLabel[64]{};
                        std::snprintf(cbLabel, sizeof(cbLabel), "%s##randCam%d", kCameraPublicLabels[seqNo], seqNo);
                        if (ImGui::Checkbox(cbLabel, &camAllowed)) {
                            if (camAllowed) snap.randomizeCameraMask |= (1u << seqNo);
                            else            snap.randomizeCameraMask &= ~(1u << seqNo);
                            if ((snap.randomizeCameraMask & 0x7Fu) == 0) snap.randomizeCameraMask = (1u << seqNo);
                            changed = true;
                        }
                    }
                    ImGui::EndTable();
                }
                ImGui::Unindent(12.0f);
            }

            // Auto-Cycle / Slideshow Mode
            ImGui::Separator();
            if (ImGui::Checkbox("Auto-Cycle on Title Screen##autoCycle", &snap.autoCycleEnabled)) {
                g_autoCycleLastActionMs.store(GetTickCount64(), std::memory_order_relaxed);
                changed = true;
            }
            ImGui::SameLine();
            HelpMarker("Automatically switches character/outfit every X minutes while idling on the Title Screen (pairs great with 'Keep Title Screen Up When Idle').\n\nAutomatically pauses whenever you leave the Title Screen or while this overlay is open.");
            if (snap.autoCycleEnabled) {
                ImGui::Indent(12.0f);
                ImGui::SetNextItemWidth(160.0f);
                if (ImGui::SliderFloat("Interval (min)##acInt", &snap.autoCycleIntervalMin, 0.5f, 30.0f, "%.1f min")) {
                    g_autoCycleLastActionMs.store(GetTickCount64(), std::memory_order_relaxed);
                    changed = true;
                }
                const char* acModes[] = { "Random (Respects Filters)", "Next Outfit", "Next Character" };
                ImGui::SetNextItemWidth(190.0f);
                if (ImGui::Combo("Cycle Mode##acMode", &snap.autoCycleMode, acModes, 3)) changed = true;
                ImGui::TextDisabled("Status: Paused while overlay is open or off Title Screen");
                ImGui::Unindent(12.0f);
            }

            ImGui::Separator();
            ImGui::TextDisabled("%s: %zu characters, %zu outfits",
                snap.randomizeListMode == 1 ? "Whitelisted" : "Blacklisted",
                snap.randomizeCharList.size(), snap.randomizeOutfitList.size());

            // Character Filter List (compact scrollable child)
            std::vector<FighterEntry> randRoster;
            {
                std::lock_guard<std::mutex> lock(g_rosterMutex);
                randRoster = g_roster;
            }
            if (ImGui::TreeNode("Filter Characters")) {
                if (ImGui::SmallButton("Clear Characters")) {
                    snap.randomizeCharList.clear();
                    changed = true;
                }
                ImGui::BeginChild("##RandCharList", ImVec2(0.0f, 150.0f), true);
                for (const auto& f : randRoster) {
                    bool checked = (snap.randomizeCharList.find(f.id) != snap.randomizeCharList.end());
                    if (ImGui::Checkbox(f.label.c_str(), &checked)) {
                        if (checked) snap.randomizeCharList.insert(f.id);
                        else         snap.randomizeCharList.erase(f.id);
                        changed = true;
                    }
                }
                ImGui::EndChild();
                ImGui::TreePop();
            }

            // Per-Character Outfit Filter List (Default 1-4, populated Custom Slots, populated Shared Slots)
            if (ImGui::TreeNode("Filter Character Outfits")) {
                static int32_t s_randOutfitFighterId = -1;
                if (s_randOutfitFighterId < 0) s_randOutfitFighterId = snap.fighterId;
                const std::string rfLabel = GetFighterLabelById(s_randOutfitFighterId);
                ImGui::SetNextItemWidth(210.0f);
                if (ImGui::BeginCombo("Fighter##RandOutfitFighter", rfLabel.c_str())) {
                    for (const auto& f : randRoster) {
                        const bool isSel = (f.id == s_randOutfitFighterId);
                        if (ImGui::Selectable(f.label.c_str(), isSel)) {
                            s_randOutfitFighterId = f.id;
                        }
                        if (isSel) ImGui::SetItemDefaultFocus();
                    }
                    ImGui::EndCombo();
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Clear All Outfits")) {
                    snap.randomizeOutfitList.clear();
                    changed = true;
                }

                PathASlotIndex idxSnapRand{};
                const bool randSavesReady = g_pathACustomSavesReady.load(std::memory_order_acquire);
                if (randSavesReady) {
                    std::lock_guard<std::mutex> lock(g_pathASlotIndexMutex);
                    idxSnapRand = g_pathASlotIndex;
                }

                auto drawOutfitFilterCheckbox = [&](const std::string& tag, const std::string& label, int32_t thumbBank, int32_t thumbSub) {
                    const std::string key = std::to_string(s_randOutfitFighterId) + "_" + tag;
                    bool checked = (snap.randomizeOutfitList.find(key) != snap.randomizeOutfitList.end());
                    if (ImGui::Checkbox((label + "##ro_" + key).c_str(), &checked)) {
                        if (checked) snap.randomizeOutfitList.insert(key);
                        else         snap.randomizeOutfitList.erase(key);
                        changed = true;
                    }
                    if (thumbBank >= 0 && ImGui::IsItemHovered()) {
                        ImTextureID texId = static_cast<ImTextureID>(0);
                        float tw = 0.0f, th = 0.0f;
                        if (EnsureSlotThumbnailPreview(thumbBank, thumbSub, texId, tw, th) && tw > 0.0f && th > 0.0f) {
                            ImGui::BeginTooltip();
                            ImGui::TextUnformatted(label.c_str());
                            ImGui::Image(texId, ImVec2(120.0f * (tw / th), 120.0f));
                            ImGui::EndTooltip();
                        }
                    }
                    };

                ImGui::BeginChild("##RandOutfitList", ImVec2(0.0f, 150.0f), true);
                for (int p = 0; p < kMaxPresets; ++p) {
                    drawOutfitFilterCheckbox("P" + std::to_string(p + 1), FormatTwoDigitSlotLabel("Default", p + 1), -1, -1);
                }
                if (randSavesReady && idxSnapRand.ready) {
                    if (s_randOutfitFighterId >= 0 && s_randOutfitFighterId < 60) {
                        for (int s = 0; s < kMaxCustomSlots; ++s) {
                            if (idxSnapRand.customFilled[s_randOutfitFighterId][s]) {
                                drawOutfitFilterCheckbox("C" + std::to_string(s + 1), FormatTwoDigitSlotLabel("Custom Slot", s + 1), s_randOutfitFighterId, s);
                            }
                        }
                    }
                    for (int s = 0; s < kMaxSharedSlots; ++s) {
                        if (!idxSnapRand.sharedFilled[s]) continue;
                        if (SharedSlotHiddenFor(idxSnapRand, s, s_randOutfitFighterId)) continue;
                        drawOutfitFilterCheckbox("S" + std::to_string(s + 1), FormatTwoDigitSlotLabel("Shared Slot", s + 1), 60 + (s / 10), s % 10);
                    }
                }
                ImGui::EndChild();
                ImGui::TreePop();
            }
            ImGui::EndDisabled();
        }
        ImGui::EndDisabled(); // controlsLocked

        ImGui::Separator();

        // --- Collapsible Section: Notifications ---
        if (ImGui::CollapsingHeader("Notifications")) {
            ImGui::TextDisabled("Startup Confirmation Badge");

            if (ImGui::Checkbox("Show Startup Badge", &snap.showStartupBadge)) changed = true;
            ImGui::SameLine();
            HelpMarker("Displays a brief confirmation badge on launch showing your Open Menu shortcut. Automatically stacks cleanly with other Tekken 8 ASI mods.");
            if (ImGui::SliderInt("Badge Duration (sec)", &snap.startupBadgeSeconds, 1, 15)) changed = true;

            static constexpr const char* kAnchorLabels[] = {
                "Bottom-Left (Auto-Stack)",
                "Bottom-Right (Auto-Stack)",
                "Top-Left (Auto-Stack)",
                "Top-Right (Auto-Stack)",
                "Custom (Draggable)"
            };
            if (ImGui::Combo("Badge Position", &snap.badgeAnchor, kAnchorLabels, 5)) {
                ReleaseBadgeSlot();
                if (snap.badgeAnchor == static_cast<int>(BadgeAnchor::Custom)) {
                    g_applyBadgeCustomPosOnce = true;
                }
                changed = true;
            }
            ImGui::SameLine();
            HelpMarker("Auto-Stack corners coordinate automatically with other Tekken 8 ASI mods. Choose Custom (Draggable) to drag the preview badge anywhere on screen while this menu is open.");

            if (snap.badgeAnchor == static_cast<int>(BadgeAnchor::Custom)) {
                if (ImGui::Button("Reset Custom Badge Position")) {
                    const float maxY = (std::max)(12.0f, io.DisplaySize.y - 20.0f);
                    snap.badgeCustomX = 12;
                    snap.badgeCustomY = static_cast<int>(std::clamp(io.DisplaySize.y - 52.0f, 12.0f, maxY));
                    g_applyBadgeCustomPosOnce = true;
                    changed = true;
                }
            }

            ImGui::Separator();
            ImGui::TextDisabled("Status Toast Overlay");

            if (ImGui::Checkbox("Show Status Toast", &snap.showStatusToast)) changed = true;
            ImGui::SameLine();
            HelpMarker("Shows a brief toast notification when toggling Title Screen options, cycling camera angles, rolling random, or importing/exporting profiles.");
            if (ImGui::SliderInt("Status Duration (sec)", &snap.statusToastSeconds, 1, 15)) changed = true;

            static constexpr const char* kToastAnchorLabels[] = {
                "Same as Startup Badge",
                "Bottom-Left (Auto-Stack)",
                "Bottom-Right (Auto-Stack)",
                "Top-Left (Auto-Stack)",
                "Top-Right (Auto-Stack)",
                "Custom (Draggable)"
            };
            if (ImGui::Combo("Status Position", &snap.statusToastAnchor, kToastAnchorLabels, 6)) {
                ReleaseToastSlot();
                if (snap.statusToastAnchor == static_cast<int>(StatusToastAnchor::Custom)) {
                    g_applyToastCustomPosOnce = true;
                }
                changed = true;
            }
            ImGui::SameLine();
            HelpMarker("Follows the Startup Badge position by default, or select an independent corner/custom draggable position.");

            if (snap.statusToastAnchor == static_cast<int>(StatusToastAnchor::Custom)) {
                if (ImGui::Button("Reset Custom Status Position")) {
                    const float maxY = (std::max)(12.0f, io.DisplaySize.y - 20.0f);
                    snap.toastCustomX = 12;
                    snap.toastCustomY = static_cast<int>(std::clamp(io.DisplaySize.y - 92.0f, 12.0f, maxY));
                    g_applyToastCustomPosOnce = true;
                    changed = true;
                }
            }
        }

        // --- Collapsible Section: Menu & Shortcuts (Open Menu always on; all other hotkeys toggleable) ---
        if (ImGui::CollapsingHeader("Menu & Shortcuts")) {
            {
                OverlayState ovUi = GetOverlayStateCopy();
                if (ImGui::Checkbox("Show Overlay Menu on Launch", &ovUi.showOnLaunch)) {
                    {
                        std::lock_guard<std::mutex> lock(g_overlayStateMutex);
                        g_overlayState.showOnLaunch = ovUi.showOnLaunch;
                    }
                    SaveOverlayIni(ovUi);
                }
                ImGui::SameLine();
                HelpMarker("When enabled, opens the overlay menu automatically on the Title Screen when the game starts. Stored in TekkenCustomTitleScreen\\overlay.ini along with the saved menu position.");
            }
            ImGui::Separator();

            const int rebind = g_rebindMode.load(std::memory_order_relaxed);
            const std::string heldMods = (rebind != 0) ? FormatHeldModifiers(CaptureCurrentModifiers()) : "";

            // Open Menu is always enabled (no checkbox)
            {
                if (rebind == 2) {
                    const std::string prompt = "Open Menu: " + heldMods + "Press key... (ESC to cancel)##rb2";
                    if (ImGui::Button(prompt.c_str())) SetRebindMode(0);
                }
                else {
                    const std::string label = "Open Menu Shortcut: " + KeyBindToString(snap.menuBind) + " (Rebind)##rb2";
                    if (ImGui::Button(label.c_str())) SetRebindMode(2);
                }
                ImGui::SameLine();
                HelpMarker("Opens or closes this overlay menu (always enabled). Supports single keys or modifier + key combinations (e.g. Shift + F2).");
            }

            ImGui::Separator();

            auto drawToggleableShortcutRow = [&](const char* actionName, bool& enabledFlag, KeyBind& kb, int rbId, bool allowClear) {
                char cbId[48]{};
                std::snprintf(cbId, sizeof(cbId), "##enHotkey_%d", rbId);
                if (ImGui::Checkbox(cbId, &enabledFlag)) {
                    changed = true;
                }
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                    ImGui::SetTooltip(enabledFlag ? "Shortcut enabled (click to disable)" : "Shortcut disabled (click to enable)");
                }
                ImGui::SameLine();

                ImGui::BeginDisabled(!enabledFlag);
                if (rebind == rbId) {
                    const std::string prompt = std::string(actionName) + ": " + heldMods + "Press key... (ESC to cancel)##rb" + std::to_string(rbId);
                    if (ImGui::Button(prompt.c_str())) SetRebindMode(0);
                }
                else {
                    const std::string label = std::string(actionName) + ": " + KeyBindToString(kb) + " (Rebind)##rb" + std::to_string(rbId);
                    if (ImGui::Button(label.c_str())) SetRebindMode(rbId);
                }
                if (allowClear && kb.vk > 0) {
                    ImGui::SameLine();
                    char clrBuf[24]{};
                    std::snprintf(clrBuf, sizeof(clrBuf), "Clear##clr%d", rbId);
                    if (ImGui::SmallButton(clrBuf)) {
                        kb = { 0, MOD_NONE };
                        resetShortcutsClicked = true;
                        changed = true;
                    }
                }
                ImGui::EndDisabled();
                };

            drawToggleableShortcutRow("Cycle Camera Angle", snap.enableCycleCameraBind, snap.cycleCameraBind, 3, true);
            drawToggleableShortcutRow("Keep Title Screen Up When Idle", snap.enableToggleIdleBind, snap.toggleIdleBind, 4, true);
            drawToggleableShortcutRow("Hide Title Screen UI", snap.enableToggleHideUIBind, snap.toggleHideUIBind, 5, true);
            drawToggleableShortcutRow("Roll Random Now", snap.enableRollRandomBind, snap.rollRandomBind, 6, true);
            drawToggleableShortcutRow("Previous Character", snap.enablePrevCharBind, snap.prevCharBind, 7, true);
            drawToggleableShortcutRow("Next Character", snap.enableNextCharBind, snap.nextCharBind, 8, true);
            drawToggleableShortcutRow("Previous Outfit", snap.enablePrevOutfitBind, snap.prevOutfitBind, 9, true);
            drawToggleableShortcutRow("Next Outfit", snap.enableNextOutfitBind, snap.nextOutfitBind, 10, true);

            if (ImGui::Button("Reset Shortcuts to Defaults")) {
                SetRebindMode(0);
                snap.menuBind = { VK_F2, MOD_NONE };
                snap.cycleCameraBind = { VK_F2, MOD_LSHIFT };
                snap.toggleIdleBind = { VK_F2, MOD_LCTRL };
                snap.toggleHideUIBind = { VK_F2, MOD_LCTRL | MOD_LSHIFT };
                snap.rollRandomBind = { VK_F2, MOD_LALT | MOD_LSHIFT };
                snap.prevCharBind = { 0, MOD_NONE };
                snap.nextCharBind = { 0, MOD_NONE };
                snap.prevOutfitBind = { 0, MOD_NONE };
                snap.nextOutfitBind = { 0, MOD_NONE };
                snap.enableCycleCameraBind = true;
                snap.enableToggleIdleBind = true;
                snap.enableToggleHideUIBind = true;
                snap.enableRollRandomBind = true;
                snap.enablePrevCharBind = true;
                snap.enableNextCharBind = true;
                snap.enablePrevOutfitBind = true;
                snap.enableNextOutfitBind = true;
                resetShortcutsClicked = true;
                changed = true;
            }
            ImGui::SameLine();
            HelpMarker("Use the checkboxes to individually enable or disable each hotkey (Open Menu is always enabled). Click Clear to unbind a hotkey or Reset to restore defaults.");
        }

        // --- Collapsible Section: Updates (GitHub Releases Auto-Updater) ---
        if (ImGui::CollapsingHeader("Updates")) {
            const UpdateInfo& updSnap = GetCachedUpdateInfo();

            ImGui::TextDisabled("Current Version: v%s", kModVersion);
            if (kIsTestBuild) {
                ImGui::SameLine();
                ImGui::TextColored(ImVec4(1.0f, 0.78f, 0.25f, 1.0f), "[TEST]");
                if (!snap.customUpdateUrl.empty()) {
                    ImGui::SameLine();
                    ImGui::TextDisabled("(Custom UpdateUrl)");
                }
            }

            if (ImGui::Checkbox("Check for Updates on Launch", &snap.checkForUpdatesOnLaunch)) changed = true;
            ImGui::SameLine();
            HelpMarker("Automatically checks GitHub Releases on startup and opens a prompt if a newer version is available.");

            if (ImGui::Checkbox("Keep Old Version Backups (.old)", &snap.keepOldBackups)) changed = true;
            ImGui::SameLine();
            HelpMarker("Saves your previous .asi and .ini as TekkenCustomTitleScreen_vX.Y.Z.asi.old and TekkenCustomTitleScreen_vX.Y.Z.ini.old when updating so you can manually revert if needed. Uncheck to automatically remove old backups on next launch.");

            const bool workerBusy = g_updateWorkerRunning.load(std::memory_order_relaxed);
            ImGui::BeginDisabled(workerBusy);
            if (ImGui::Button("Check for Updates")) {
                StartUpdateCheckAsync(true);
            }
            ImGui::EndDisabled();

            if (updSnap.state == UpdateState::Available && !updatePopupOpen) {
                ImGui::SameLine();
                if (ImGui::Button("View Update")) {
                    g_updatePopupOpen.store(true, std::memory_order_relaxed);
                }
            }

            if (!updSnap.statusMessage.empty()) {
                if (updSnap.state == UpdateState::Error) {
                    ImGui::TextColored(ImVec4(1.0f, 0.38f, 0.38f, 1.0f), "%s", updSnap.statusMessage.c_str());
                }
                else if (updSnap.state == UpdateState::Installed || updSnap.state == UpdateState::Available) {
                    ImGui::TextColored(ImVec4(0.45f, 0.90f, 0.45f, 1.0f), "%s", updSnap.statusMessage.c_str());
                }
                else {
                    ImGui::TextDisabled("%s", updSnap.statusMessage.c_str());
                }
            }
        }

        // --- Footer: Profile | Credits & right-aligned Version ---
        ImGui::Separator();
        ImGui::TextDisabled("Profile");
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::BeginTooltip();
            if (g_activeSteamId64 != 0) {
                if (!g_activeSteamName.empty()) {
                    ImGui::Text("Steam: %s", g_activeSteamName.c_str());
                }
                ImGui::Text("Steam ID: %llu", static_cast<unsigned long long>(g_activeSteamId64));
            }
            else {
                ImGui::TextUnformatted("Profile: Default (no active Steam ID detected)");
            }
            if (!g_iniPathW.empty()) {
                const size_t slash = g_iniPathW.find_last_of(L"\\/");
                const std::wstring iniName = (slash != std::wstring::npos) ? g_iniPathW.substr(slash + 1) : g_iniPathW;
                ImGui::TextDisabled("Config: %s", WideToUtf8(iniName).c_str());
            }
            ImGui::EndTooltip();
        }
        ImGui::SameLine(0.0f, 6.0f);
        ImGui::TextDisabled("|");
        ImGui::SameLine(0.0f, 6.0f);
        ImGui::TextDisabled("Credits:");
        ImGui::SameLine(0.0f, 4.0f);
        TextLink(kAuthorName, kAuthorUrl);
        ImGui::SameLine(0.0f, 4.0f);
        ImGui::TextDisabled("(ASI Mod)");

        // Version number in footer (far right-aligned on the same row)
        {
            char verText[32]{};
            std::snprintf(verText, sizeof(verText), kIsTestBuild ? "v%s [TEST]" : "v%s", kModVersion);
            ImGui::SameLine(0.0f, 18.0f);
            const float minX = ImGui::GetCursorPosX();
            const float verWidth = ImGui::CalcTextSize(verText).x;
            const float targetX = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - verWidth;
            if (targetX > minX) {
                ImGui::SetCursorPosX(targetX);
            }
            if (kIsTestBuild) {
                ImGui::TextColored(ImVec4(1.0f, 0.78f, 0.25f, 1.0f), "%s", verText);
            }
            else {
                ImGui::TextDisabled("%s", verText);
            }
        }
    }
    ImGui::End();

    if (!openFlag) {
        SetRebindMode(0);
        g_menuOpen.store(false, std::memory_order_release);
    }

    if (changed) {
        {
            std::lock_guard<std::mutex> lock(g_cfgMutex);
            // Preserve any concurrent WndProc keybind rebinds unless Reset/Clear was clicked in UI
            if (!resetShortcutsClicked) {
                snap.menuBind = g_cfg.menuBind;
                snap.cycleCameraBind = g_cfg.cycleCameraBind;
                snap.toggleIdleBind = g_cfg.toggleIdleBind;
                snap.toggleHideUIBind = g_cfg.toggleHideUIBind;
                snap.rollRandomBind = g_cfg.rollRandomBind;
                snap.prevCharBind = g_cfg.prevCharBind;
                snap.nextCharBind = g_cfg.nextCharBind;
                snap.prevOutfitBind = g_cfg.prevOutfitBind;
                snap.nextOutfitBind = g_cfg.nextOutfitBind;
            }
            g_cfg = snap;
            SyncFastAtomicsLocked(g_cfg);
        }
        RequestConfigSave();
    }
    if (needCharRefresh) {
        if (g_onTitleScreen.load(std::memory_order_acquire)) {
            g_controlsLockedSwap.store(true, std::memory_order_release);
        }
        g_pendingRefreshCharacter.store(true, std::memory_order_release);
    }
    if (needCamApply) g_pendingApplyCamera.store(true, std::memory_order_release);
}

// ------------------------- Text-Input Keyboard Hooks (Blocks Game Keys ONLY While Typing) -------------------------

using GetAsyncKeyStateFn = SHORT(WINAPI*)(int);
using GetKeyStateFn = SHORT(WINAPI*)(int);
using GetKeyboardStateFn = BOOL(WINAPI*)(PBYTE);

static GetAsyncKeyStateFn oGetAsyncKeyState = nullptr;
static GetKeyStateFn      oGetKeyState = nullptr;
static GetKeyboardStateFn oGetKeyboardState = nullptr;

static inline bool IsCallerInGameExecutable(void* retAddr) {
    const uintptr_t ra = reinterpret_cast<uintptr_t>(retAddr);
    const uintptr_t base = g_gameImgBaseFast.load(std::memory_order_relaxed);
    const uintptr_t end = g_gameImgEndFast.load(std::memory_order_relaxed);
    return (base != 0 && ra >= base && ra < end);
}

static SHORT WINAPI hkGetAsyncKeyState(int vKey) {
    if (vKey > 6 && g_imguiWantTextInput.load(std::memory_order_relaxed) &&
        IsCallerInGameExecutable(_ReturnAddress()))
    {
        return 0;
    }
    return oGetAsyncKeyState(vKey);
}

static SHORT WINAPI hkGetKeyState(int vKey) {
    if (vKey > 6 && g_imguiWantTextInput.load(std::memory_order_relaxed) &&
        IsCallerInGameExecutable(_ReturnAddress()))
    {
        return 0;
    }
    return oGetKeyState(vKey);
}

static BOOL WINAPI hkGetKeyboardState(PBYTE lpKeyState) {
    const BOOL ok = oGetKeyboardState(lpKeyState);
    if (ok && lpKeyState && g_imguiWantTextInput.load(std::memory_order_relaxed) &&
        IsCallerInGameExecutable(_ReturnAddress()))
    {
        // Zero keyboard VKs (7..255) while preserving mouse button states (0..6)
        std::memset(lpKeyState + 7, 0, 256 - 7);
    }
    return ok;
}

using DIGetDeviceStateFn = HRESULT(STDMETHODCALLTYPE*)(void* self, DWORD cbData, LPVOID lpvData);
using DIGetDeviceDataFn = HRESULT(STDMETHODCALLTYPE*)(void* self, DWORD cbObjectData, LPVOID rgdod, LPDWORD pdwInOut, DWORD dwFlags);

static DIGetDeviceStateFn oDIGetDeviceState = nullptr;
static DIGetDeviceDataFn  oDIGetDeviceData = nullptr;
static std::atomic<void*> g_diKeyboardDeviceFast{ nullptr };

static HRESULT STDMETHODCALLTYPE hkDIGetDeviceState(void* self, DWORD cbData, LPVOID lpvData) {
    const HRESULT hr = oDIGetDeviceState(self, cbData, lpvData);
    if (SUCCEEDED(hr) && cbData == 256 && lpvData) {
        if (g_diKeyboardDeviceFast.load(std::memory_order_relaxed) != self) {
            g_diKeyboardDeviceFast.store(self, std::memory_order_relaxed);
        }
        if (g_imguiWantTextInput.load(std::memory_order_relaxed)) {
            std::memset(lpvData, 0, 256);
        }
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE hkDIGetDeviceData(void* self, DWORD cbObjectData, LPVOID rgdod, LPDWORD pdwInOut, DWORD dwFlags) {
    const HRESULT hr = oDIGetDeviceData(self, cbObjectData, rgdod, pdwInOut, dwFlags);
    if (SUCCEEDED(hr) && pdwInOut && *pdwInOut > 0 &&
        g_imguiWantTextInput.load(std::memory_order_relaxed) &&
        self == g_diKeyboardDeviceFast.load(std::memory_order_relaxed))
    {
        *pdwInOut = 0;
    }
    return hr;
}

static void InstallDirectInputKeyboardHooks() {
    HMODULE hDInput8 = GetModuleHandleW(L"dinput8.dll");
    if (!hDInput8) hDInput8 = LoadLibraryW(L"dinput8.dll");
    if (!hDInput8) return;

    using DirectInput8CreateFn = HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, LPVOID*, void*);
    auto pCreate = reinterpret_cast<DirectInput8CreateFn>(GetProcAddress(hDInput8, "DirectInput8Create"));
    if (!pCreate) return;

    // IID_IDirectInput8W: {BF798031-483A-4DA2-AA99-5D64ED369700}
    static constexpr GUID kIID_IDirectInput8W =
    { 0xBF798031, 0x483A, 0x4DA2, { 0xAA, 0x99, 0x5D, 0x64, 0xED, 0x36, 0x97, 0x00 } };
    // GUID_SysKeyboard: {6F1D2B61-D5A0-11CF-BFC7-444553540000}
    static constexpr GUID kGUID_SysKeyboard =
    { 0x6F1D2B61, 0xD5A0, 0x11CF, { 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 } };

    void* di8 = nullptr;
    if (FAILED(pCreate(GetModuleHandleW(nullptr), 0x0800, kIID_IDirectInput8W, &di8, nullptr)) || !di8) {
        return;
    }

    using CreateDeviceFn = HRESULT(STDMETHODCALLTYPE*)(void*, REFGUID, void**, void*);
    using ReleaseFn = ULONG(STDMETHODCALLTYPE*)(void*);
    void** diVtbl = *reinterpret_cast<void***>(di8);
    void* kbdDev = nullptr;
    int hooked = 0;
    if (diVtbl && SUCCEEDED(reinterpret_cast<CreateDeviceFn>(diVtbl[3])(di8, kGUID_SysKeyboard, &kbdDev, nullptr)) && kbdDev) {
        void** devVtbl = *reinterpret_cast<void***>(kbdDev);
        if (devVtbl) {
            void* pGetState = devVtbl[9];  // IDirectInputDevice8W::GetDeviceState
            void* pGetData = devVtbl[10]; // IDirectInputDevice8W::GetDeviceData
            if (pGetState && MH_CreateHook(pGetState, reinterpret_cast<void*>(&hkDIGetDeviceState), reinterpret_cast<void**>(&oDIGetDeviceState)) == MH_OK &&
                MH_EnableHook(pGetState) == MH_OK) ++hooked;
            if (pGetData && MH_CreateHook(pGetData, reinterpret_cast<void*>(&hkDIGetDeviceData), reinterpret_cast<void**>(&oDIGetDeviceData)) == MH_OK &&
                MH_EnableHook(pGetData) == MH_OK) ++hooked;
            reinterpret_cast<ReleaseFn>(devVtbl[2])(kbdDev);
        }
    }
    if (diVtbl) {
        reinterpret_cast<ReleaseFn>(diVtbl[2])(di8);
    }
    DebugLog("[INPUT] Installed %d/2 DirectInput8 keyboard hooks", hooked);
}

static void InstallTextInputKeyboardHooks() {
    const uintptr_t imgBase = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    if (imgBase) {
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(imgBase);
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(imgBase + dos->e_lfanew);
        g_gameImgBaseFast.store(imgBase, std::memory_order_relaxed);
        g_gameImgEndFast.store(imgBase + nt->OptionalHeader.SizeOfImage, std::memory_order_relaxed);
    }

    HMODULE hUser32 = GetModuleHandleW(L"user32.dll");
    if (hUser32) {
        void* pAsync = reinterpret_cast<void*>(GetProcAddress(hUser32, "GetAsyncKeyState"));
        void* pKey = reinterpret_cast<void*>(GetProcAddress(hUser32, "GetKeyState"));
        void* pKbd = reinterpret_cast<void*>(GetProcAddress(hUser32, "GetKeyboardState"));

        int hooked = 0;
        if (pAsync && MH_CreateHook(pAsync, reinterpret_cast<void*>(&hkGetAsyncKeyState), reinterpret_cast<void**>(&oGetAsyncKeyState)) == MH_OK &&
            MH_EnableHook(pAsync) == MH_OK) ++hooked;
        if (pKey && MH_CreateHook(pKey, reinterpret_cast<void*>(&hkGetKeyState), reinterpret_cast<void**>(&oGetKeyState)) == MH_OK &&
            MH_EnableHook(pKey) == MH_OK) ++hooked;
        if (pKbd && MH_CreateHook(pKbd, reinterpret_cast<void*>(&hkGetKeyboardState), reinterpret_cast<void**>(&oGetKeyboardState)) == MH_OK &&
            MH_EnableHook(pKbd) == MH_OK) ++hooked;
        DebugLog("[INPUT] Installed %d/3 user32 text-input keyboard hooks (game range 0x%llX..0x%llX)",
            hooked,
            static_cast<unsigned long long>(g_gameImgBaseFast.load(std::memory_order_relaxed)),
            static_cast<unsigned long long>(g_gameImgEndFast.load(std::memory_order_relaxed)));
    }

    InstallDirectInputKeyboardHooks();
}

// ------------------------- WndProc & Hotkey Handling -------------------------

static LRESULT CALLBACK hkWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_CLOSE || msg == WM_DESTROY) {
        g_shuttingDown.store(true, std::memory_order_release);
        FlushPendingConfigSync();
    }
    else if (msg == WM_KILLFOCUS || (msg == WM_ACTIVATEAPP && wParam == FALSE)) {
        SetRebindMode(0);
    }

    if (!g_shuttingDown.load(std::memory_order_acquire) && g_imguiInit.load(std::memory_order_acquire)) {
        // Keybind capture / hotkeys on keydown
        if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
            const int vk = static_cast<int>(wParam);
            const bool isRepeat = (lParam & (1 << 30)) != 0;

            const int rebind = g_rebindMode.load(std::memory_order_acquire);
            if (rebind != 0) {
                if (vk == VK_ESCAPE) {
                    SetRebindMode(0);
                    return 0;
                }
                if (!IsModifierVk(vk)) {
                    const KeyBind nb{ vk, CaptureCurrentModifiers() };
                    {
                        std::lock_guard<std::mutex> lock(g_cfgMutex);
                        if (rebind == 2)  g_cfg.menuBind = nb;
                        else if (rebind == 3)  g_cfg.cycleCameraBind = nb;
                        else if (rebind == 4)  g_cfg.toggleIdleBind = nb;
                        else if (rebind == 5)  g_cfg.toggleHideUIBind = nb;
                        else if (rebind == 6)  g_cfg.rollRandomBind = nb;
                        else if (rebind == 7)  g_cfg.prevCharBind = nb;
                        else if (rebind == 8)  g_cfg.nextCharBind = nb;
                        else if (rebind == 9)  g_cfg.prevOutfitBind = nb;
                        else if (rebind == 10) g_cfg.nextOutfitBind = nb;
                    }
                    SetRebindMode(0);
                    RequestConfigSave();
                    return 0;
                }
            }
            else if (!isRepeat &&
                !g_firstTimeSetupOpen.load(std::memory_order_relaxed) &&
                !g_imguiWantTextInput.load(std::memory_order_relaxed) &&
                !IsModifierVk(vk))
            {
                KeyBind menuKb{}, cycleKb{}, idleKb{}, hideKb{}, randKb{};
                KeyBind prevCharKb{}, nextCharKb{}, prevOutKb{}, nextOutKb{};
                bool enCycle = true, enIdle = true, enHide = true, enRand = true;
                bool enPrevChar = true, enNextChar = true, enPrevOut = true, enNextOut = true;
                bool showToast = true;
                int  scopeMode = 0;
                {
                    std::lock_guard<std::mutex> lock(g_cfgMutex);
                    menuKb = g_cfg.menuBind;
                    cycleKb = g_cfg.cycleCameraBind;
                    idleKb = g_cfg.toggleIdleBind;
                    hideKb = g_cfg.toggleHideUIBind;
                    randKb = g_cfg.rollRandomBind;
                    prevCharKb = g_cfg.prevCharBind;
                    nextCharKb = g_cfg.nextCharBind;
                    prevOutKb = g_cfg.prevOutfitBind;
                    nextOutKb = g_cfg.nextOutfitBind;
                    enCycle = g_cfg.enableCycleCameraBind;
                    enIdle = g_cfg.enableToggleIdleBind;
                    enHide = g_cfg.enableToggleHideUIBind;
                    enRand = g_cfg.enableRollRandomBind;
                    enPrevChar = g_cfg.enablePrevCharBind;
                    enNextChar = g_cfg.enableNextCharBind;
                    enPrevOut = g_cfg.enablePrevOutfitBind;
                    enNextOut = g_cfg.enableNextOutfitBind;
                    showToast = g_cfg.showStatusToast;
                    scopeMode = g_cfg.scopeMode;
                }
                const int mods = CaptureCurrentModifiers();

                const bool anyMatch =
                    KeyBindMatches(menuKb, vk, mods) ||
                    (enCycle && KeyBindMatches(cycleKb, vk, mods)) ||
                    (enIdle && KeyBindMatches(idleKb, vk, mods)) ||
                    (enHide && KeyBindMatches(hideKb, vk, mods)) ||
                    (enRand && KeyBindMatches(randKb, vk, mods)) ||
                    (enPrevChar && KeyBindMatches(prevCharKb, vk, mods)) ||
                    (enNextChar && KeyBindMatches(nextCharKb, vk, mods)) ||
                    (enPrevOut && KeyBindMatches(prevOutKb, vk, mods)) ||
                    (enNextOut && KeyBindMatches(nextOutKb, vk, mods));

                if (anyMatch && !IsAnotherModRebinding()) {
                    // Open Menu is always enabled (e.g., F2)
                    if (KeyBindMatches(menuKb, vk, mods)) {
                        const bool next = !g_menuOpen.load(std::memory_order_relaxed);
                        g_menuOpen.store(next, std::memory_order_release);
                        if (!next) SetRebindMode(0);
                        UpdateEffectiveTitleInputBlock();
                        return 0;
                    }

                    // Lock all other hotkeys until initial game data & Title Screen model/lighting finish loading
                    if (IsControlsLocked()) {
                        return 0;
                    }

                    if (enCycle && KeyBindMatches(cycleKb, vk, mods)) {
                        if (g_onTitleScreen.load(std::memory_order_acquire)) {
                            int nextCam = 0;
                            {
                                std::lock_guard<std::mutex> lock(g_cfgMutex);
                                g_cfg.selectedCamera = GetNextCameraInDisplayOrder(g_cfg.selectedCamera);
                                nextCam = g_cfg.selectedCamera;
                            }
                            g_pendingApplyCamera.store(true, std::memory_order_release);
                            RequestConfigSave();
                            if (showToast) {
                                PushStatusToast(std::string("Camera Angle: ") + GetCameraDisplayLabel(nextCam));
                            }
                        }
                        return 0;
                    }

                    if (enIdle && KeyBindMatches(idleKb, vk, mods)) {
                        bool nextIdle = false;
                        {
                            std::lock_guard<std::mutex> lock(g_cfgMutex);
                            g_cfg.preventIdleTimeout = !g_cfg.preventIdleTimeout;
                            nextIdle = g_cfg.preventIdleTimeout;
                        }
                        SetIdleTimeoutPatchEnabled(nextIdle);
                        RequestConfigSave();
                        if (showToast) {
                            PushStatusToast(std::string("Keep Title Screen Up When Idle: ") + (nextIdle ? "ON" : "OFF"));
                        }
                        return 0;
                    }

                    if (enHide && KeyBindMatches(hideKb, vk, mods)) {
                        bool nextHide = false;
                        {
                            std::lock_guard<std::mutex> lock(g_cfgMutex);
                            g_cfg.hideTitleUI = !g_cfg.hideTitleUI;
                            nextHide = g_cfg.hideTitleUI;
                        }
                        g_hideTitleUIFast.store(nextHide, std::memory_order_release);
                        g_pendingApplyHideTitleUI.store(true, std::memory_order_release);
                        RequestConfigSave();
                        if (showToast) {
                            PushStatusToast(std::string("Hide Title Screen UI: ") + (nextHide ? "ON" : "OFF"));
                        }
                        return 0;
                    }

                    if (enRand && KeyBindMatches(randKb, vk, mods)) {
                        if (g_onTitleScreen.load(std::memory_order_acquire)) {
                            if (scopeMode == static_cast<int>(ScopeMode::FollowMainMenuSettings)) {
                                if (showToast) {
                                    PushStatusToast("Uncheck 'Sync with Main Menu Character Display Settings' to roll random");
                                }
                            }
                            else {
                                g_controlsLockedSwap.store(true, std::memory_order_release);
                                g_pendingRollRandom.store(true, std::memory_order_release);
                            }
                        }
                        return 0;
                    }

                    const bool matchPrevChar = enPrevChar && KeyBindMatches(prevCharKb, vk, mods);
                    const bool matchNextChar = enNextChar && KeyBindMatches(nextCharKb, vk, mods);
                    if (matchPrevChar || matchNextChar) {
                        if (g_onTitleScreen.load(std::memory_order_acquire) &&
                            scopeMode != static_cast<int>(ScopeMode::FollowMainMenuSettings)) {
                            g_controlsLockedSwap.store(true, std::memory_order_release);
                            g_pendingStepChar.store(matchNextChar ? +1 : -1, std::memory_order_release);
                        }
                        return 0;
                    }

                    const bool matchPrevOut = enPrevOut && KeyBindMatches(prevOutKb, vk, mods);
                    const bool matchNextOut = enNextOut && KeyBindMatches(nextOutKb, vk, mods);
                    if (matchPrevOut || matchNextOut) {
                        if (g_onTitleScreen.load(std::memory_order_acquire) &&
                            scopeMode != static_cast<int>(ScopeMode::FollowMainMenuSettings)) {
                            g_controlsLockedSwap.store(true, std::memory_order_release);
                            g_pendingStepOutfit.store(matchNextOut ? +1 : -1, std::memory_order_release);
                        }
                        return 0;
                    }
                }
            }
        }

        if (AnyOverlayUiOpen()) {
            std::lock_guard<std::recursive_mutex> lock(g_imguiMutex);
            ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam);
            const ImGuiIO& io = ImGui::GetIO();
            if (io.WantCaptureMouse &&
                (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP || msg == WM_LBUTTONDBLCLK ||
                    msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP || msg == WM_RBUTTONDBLCLK ||
                    msg == WM_MBUTTONDOWN || msg == WM_MBUTTONUP || msg == WM_MOUSEWHEEL || msg == WM_MOUSEHWHEEL)) {
                return 0;
            }
            // Block game keyboard messages ONLY while typing in an active text/number input box (regardless of mouse position)
            if (io.WantTextInput &&
                (msg == WM_KEYDOWN || msg == WM_KEYUP || msg == WM_CHAR ||
                    msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP || msg == WM_DEADCHAR || msg == WM_SYSDEADCHAR)) {
                return 0;
            }
            // Block Raw Input keyboard packets ONLY while typing in an input box, and mouse packets while hovering the overlay
            if (msg == WM_INPUT && (io.WantCaptureMouse || io.WantTextInput)) {
                UINT sz = 0;
                if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lParam), RID_HEADER, nullptr, &sz, sizeof(RAWINPUTHEADER)) == 0 &&
                    sz == sizeof(RAWINPUTHEADER)) {
                    RAWINPUTHEADER hdr{};
                    if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lParam), RID_HEADER, &hdr, &sz, sizeof(RAWINPUTHEADER)) == sizeof(RAWINPUTHEADER)) {
                        if ((hdr.dwType == RIM_TYPEKEYBOARD && io.WantTextInput) ||
                            (hdr.dwType == RIM_TYPEMOUSE && io.WantCaptureMouse)) {
                            return 0;
                        }
                    }
                }
            }
        }

        // When Block Title Screen Inputs is active (or Tekken 8 is unfocused with Ignore Unfocused Inputs),
        // block game button/key/HID inputs on the Title Screen so they don't start the game (Alt+F4 still works).
        const bool unfocusedBlock = g_ignoreUnfocusedInputsFast.load(std::memory_order_acquire) && (GetForegroundWindow() != hWnd);
        if ((g_blockTitleInputsFast.load(std::memory_order_acquire) || unfocusedBlock) &&
            g_onTitleScreen.load(std::memory_order_acquire)) {
            if (msg == WM_SYSKEYDOWN && wParam == VK_F4) {
                // Allow Alt+F4 to close the game normally
            }
            else if (msg == WM_KEYDOWN || msg == WM_KEYUP || msg == WM_CHAR ||
                msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP || msg == WM_DEADCHAR || msg == WM_SYSDEADCHAR ||
                msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP || msg == WM_LBUTTONDBLCLK ||
                msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP || msg == WM_RBUTTONDBLCLK ||
                msg == WM_MBUTTONDOWN || msg == WM_MBUTTONUP || msg == WM_MBUTTONDBLCLK ||
                msg == WM_XBUTTONDOWN || msg == WM_XBUTTONUP || msg == WM_INPUT) {
                return 0;
            }
        }
    }

    WNDPROC prev = oWndProc.load(std::memory_order_acquire);
    return prev ? CallWindowProcW(prev, hWnd, msg, wParam, lParam) : DefWindowProcW(hWnd, msg, wParam, lParam);
}

static void EnsureWndProcHooked(HWND hwnd) {
    if (!hwnd || oWndProc.load(std::memory_order_acquire)) return;
    WNDPROC prev = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&hkWndProc)));
    if (prev) oWndProc.store(prev, std::memory_order_release);
}

// ------------------------- DX12 Hooks -------------------------

static void __stdcall hkExecuteCommandLists(ID3D12CommandQueue* queue, UINT numLists, ID3D12CommandList* const* lists) {
    if (!g_shuttingDown.load(std::memory_order_acquire) && queue && !g_cmdQueue.load(std::memory_order_acquire)) {
        ID3D12Device* dev = g_d3dDevice.load(std::memory_order_acquire);
        if (dev && queue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT) {
            ID3D12Device* qDev = nullptr;
            if (SUCCEEDED(queue->GetDevice(IID_PPV_ARGS(&qDev))) && qDev) {
                bool sameDev = (qDev == dev);
                if (!sameDev) {
                    IUnknown* unkA = nullptr;
                    IUnknown* unkB = nullptr;
                    if (SUCCEEDED(qDev->QueryInterface(IID_PPV_ARGS(&unkA))) &&
                        SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&unkB)))) {
                        sameDev = (unkA == unkB);
                    }
                    if (unkA) unkA->Release();
                    if (unkB) unkB->Release();
                }
                if (sameDev) {
                    ID3D12CommandQueue* expected = nullptr;
                    if (g_cmdQueue.compare_exchange_strong(expected, queue, std::memory_order_release)) {
                        queue->AddRef();
                    }
                }
                qDev->Release();
            }
        }
    }
    oExecuteCommandLists(queue, numLists, lists);
}

static HRESULT __stdcall hkResizeBuffers(IDXGISwapChain3* swapChain, UINT count, UINT w, UINT h, DXGI_FORMAT fmt, UINT flags) {
    if (!g_shuttingDown.load(std::memory_order_acquire)) {
        std::lock_guard<std::recursive_mutex> lock(g_dxMutex);
        if (g_imguiInit.load(std::memory_order_acquire) && (!g_swapChain || swapChain == g_swapChain)) {
            WaitForGpuIdle();
            ReleaseRenderTargets();
            g_recreateTargets = true;
            if ((fmt != DXGI_FORMAT_UNKNOWN && g_rtvFormat != DXGI_FORMAT_UNKNOWN && fmt != g_rtvFormat) ||
                (count != 0 && g_numFramesInFlight != 0 && count != g_numFramesInFlight)) {
                g_reinitImGui = true;
            }
        }
    }
    return oResizeBuffers(swapChain, count, w, h, fmt, flags);
}

static HRESULT __stdcall hkPresent(IDXGISwapChain3* swapChain, UINT syncInterval, UINT flags) {
    if ((flags & DXGI_PRESENT_TEST) != 0)
        return oPresent(swapChain, syncInterval, flags);

    HWND hwndToHook = nullptr;
    std::string urlToOpen;

    if (!g_shuttingDown.load(std::memory_order_acquire)) {
        std::lock_guard<std::recursive_mutex> dxLock(g_dxMutex);

        bool targetSwapChain = (!g_swapChain || swapChain == g_swapChain);
        if (!targetSwapChain && g_imguiHwnd) {
            DXGI_SWAP_CHAIN_DESC sd{};
            if (SUCCEEDED(swapChain->GetDesc(&sd)) && sd.OutputWindow == g_imguiHwnd) {
                WaitForGpuIdle();
                ShutdownImGuiDX12();
                g_initTries = 0;
                targetSwapChain = true;
            }
        }

        if (targetSwapChain) {
            if (!g_d3dDevice.load(std::memory_order_acquire)) {
                DXGI_SWAP_CHAIN_DESC desc{};
                HWND expectedHwnd = g_unrealHwnd.load(std::memory_order_relaxed);
                if (SUCCEEDED(swapChain->GetDesc(&desc)) && desc.OutputWindow) {
                    bool hwndOk = (!expectedHwnd || desc.OutputWindow == expectedHwnd);
                    if (!hwndOk && IsWindowVisible(desc.OutputWindow)) {
                        DWORD outPid = 0;
                        GetWindowThreadProcessId(desc.OutputWindow, &outPid);
                        wchar_t cls[64]{};
                        if (outPid == GetCurrentProcessId() &&
                            GetClassNameW(desc.OutputWindow, cls, 64) > 0 &&
                            std::wcscmp(cls, L"UnrealWindow") == 0) {
                            g_unrealHwnd.store(desc.OutputWindow, std::memory_order_relaxed);
                            hwndOk = true;
                            DebugLog("[DX12] Re-synced g_unrealHwnd to live SwapChain UnrealWindow=%p", desc.OutputWindow);
                        }
                    }
                    if (hwndOk) {
                        ID3D12Device* dev = nullptr;
                        if (SUCCEEDED(swapChain->GetDevice(IID_PPV_ARGS(&dev))) && dev) {
                            ID3D12Device* expectedDev = nullptr;
                            if (!g_d3dDevice.compare_exchange_strong(expectedDev, dev, std::memory_order_release))
                                dev->Release();
                        }
                    }
                }
            }

            if (g_reinitImGui && g_imguiInit.load(std::memory_order_acquire)) {
                WaitForGpuIdle();
                ShutdownImGuiDX12();
                g_initTries = 0;
            }

            if (!g_imguiInit.load(std::memory_order_acquire)) {
                if (g_d3dDevice.load(std::memory_order_acquire) && g_cmdQueue.load(std::memory_order_acquire))
                    InitImGuiDX12(swapChain);
            }
            else if (g_recreateTargets) {
                CreateRenderTargets(swapChain);
            }

            if (g_imguiInit.load(std::memory_order_acquire) && g_imguiHwnd && !oWndProc.load(std::memory_order_acquire))
                hwndToHook = g_imguiHwnd;

            ID3D12CommandQueue* queue = g_cmdQueue.load(std::memory_order_acquire);
            if (g_imguiInit.load(std::memory_order_acquire) && queue && !g_frames.empty() && g_cmdList && g_fence && g_fenceEvent) {
                const bool uiIdle =
                    !g_menuOpen.load(std::memory_order_relaxed) &&
                    !g_wasMenuOpen &&
                    !g_firstTimeSetupOpen.load(std::memory_order_relaxed) &&
                    !g_wasSetupOpen &&
                    !g_updatePopupOpen.load(std::memory_order_relaxed) &&
                    !g_wasUpdatePopupOpen &&
                    !g_toastActive &&
                    (g_badgeExpired || !g_showStartupBadgeFast.load(std::memory_order_relaxed)) &&
                    (g_statusToastSeq.load(std::memory_order_acquire) == g_lastHandledToastSeq);

                if (!uiIdle) {
                    const UINT idx = swapChain->GetCurrentBackBufferIndex();
                    if (idx < g_frames.size() && g_frames[idx].allocator && g_frames[idx].resource) {
                        FrameCtx& frame = g_frames[idx];
                        const UINT64 completedBefore = g_fence->GetCompletedValue();
                        if (completedBefore != UINT64_MAX && frame.fenceValue != 0 && completedBefore < frame.fenceValue) {
                            if (SUCCEEDED(g_fence->SetEventOnCompletion(frame.fenceValue, g_fenceEvent)))
                                WaitForSingleObject(g_fenceEvent, 2000);
                        }

                        const UINT64 completedAfter = g_fence->GetCompletedValue();
                        const bool gpuReady = (completedAfter != UINT64_MAX) &&
                            (frame.fenceValue == 0 || completedAfter >= frame.fenceValue);

                        bool submitted = false;
                        {
                            std::lock_guard<std::recursive_mutex> imguiLock(g_imguiMutex);
                            ImGui_ImplDX12_NewFrame();
                            ImGui_ImplWin32_NewFrame();
                            ImGui::NewFrame();

                            DrawOverlayUI();
                            g_imguiWantTextInput.store(ImGui::GetIO().WantTextInput, std::memory_order_relaxed);

                            ImGui::Render();
                            ImDrawData* drawData = ImGui::GetDrawData();

                            if (!g_pendingShellUrl.empty()) urlToOpen.swap(g_pendingShellUrl);

                            if (gpuReady && drawData && drawData->CmdListsCount > 0 &&
                                SUCCEEDED(frame.allocator->Reset()) &&
                                SUCCEEDED(g_cmdList->Reset(frame.allocator, nullptr))) {
                                D3D12_RESOURCE_BARRIER barrier{};
                                barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                                barrier.Transition.pResource = frame.resource;
                                barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                                barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
                                barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;

                                g_cmdList->ResourceBarrier(1, &barrier);
                                g_cmdList->OMSetRenderTargets(1, &frame.rtv, FALSE, nullptr);
                                g_cmdList->SetDescriptorHeaps(1, &g_srvHeap);
                                ImGui_ImplDX12_RenderDrawData(drawData, g_cmdList);

                                barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
                                barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
                                g_cmdList->ResourceBarrier(1, &barrier);
                                g_cmdList->Close();
                                submitted = true;
                            }
                        }

                        if (submitted) {
                            ID3D12CommandList* cmdLists[] = { g_cmdList };
                            if (oExecuteCommandLists) oExecuteCommandLists(queue, 1, cmdLists);
                            else queue->ExecuteCommandLists(1, cmdLists);

                            const UINT64 sig = ++g_fenceValue;
                            if (SUCCEEDED(queue->Signal(g_fence, sig))) frame.fenceValue = sig;
                        }
                    }
                }
            }
        }
    }

    if (hwndToHook) EnsureWndProcHooked(hwndToHook);
    if (!urlToOpen.empty()) OpenUrlAsync(urlToOpen);
    return oPresent(swapChain, syncInterval, flags);
}

// ------------------------- Initialization & Entrypoint -------------------------

static HWND FindGameWindow() {
    struct FindCtx { DWORD pid; HWND visibleHwnd; HWND anyHwnd; } ctx{ GetCurrentProcessId(), nullptr, nullptr };
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        auto* c = reinterpret_cast<FindCtx*>(lp);
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid != c->pid) return TRUE;
        wchar_t cls[64]{};
        if (GetClassNameW(h, cls, 64) > 0 && std::wcscmp(cls, L"UnrealWindow") == 0) {
            if (!c->anyHwnd) c->anyHwnd = h;
            RECT rc{};
            if (IsWindowVisible(h) && GetClientRect(h, &rc) && (rc.right - rc.left) > 0 && (rc.bottom - rc.top) > 0) {
                c->visibleHwnd = h;
                return FALSE;
            }
        }
        return TRUE;
        }, reinterpret_cast<LPARAM>(&ctx));
    return ctx.visibleHwnd ? ctx.visibleHwnd : ctx.anyHwnd;
}

static bool TryInitDX12HooksOnce() {
    HANDLE initMutex = OpenHookInitMutex();
    bool locked = false;
    if (initMutex) {
        const DWORD wr = WaitForSingleObject(initMutex, 15000);
        if (wr == WAIT_OBJECT_0 || wr == WAIT_ABANDONED) locked = true;
        else { CloseHandle(initMutex); return false; }
    }

    WNDCLASSEXW wc{ sizeof(WNDCLASSEXW), CS_CLASSDC, DefWindowProcW, 0, 0,
        GetModuleHandleW(nullptr), nullptr, nullptr, nullptr, nullptr, L"TK8_CSS_DummyDX12", nullptr };
    RegisterClassExW(&wc);
    HWND dummyHwnd = CreateWindowW(wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW,
        0, 0, 100, 100, nullptr, nullptr, wc.hInstance, nullptr);

    IDXGIFactory4* factory = nullptr;
    ID3D12Device* device = nullptr;
    ID3D12CommandQueue* queue = nullptr;
    IDXGISwapChain* swapChain = nullptr;
    bool ok = false;

    if (dummyHwnd &&
        SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) &&
        SUCCEEDED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) {
        D3D12_COMMAND_QUEUE_DESC qd{};
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        if (SUCCEEDED(device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue)))) {
            DXGI_SWAP_CHAIN_DESC sd{};
            sd.BufferCount = 2;
            sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            sd.OutputWindow = dummyHwnd;
            sd.SampleDesc.Count = 1;
            sd.Windowed = TRUE;
            sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;

            if (SUCCEEDED(factory->CreateSwapChain(queue, &sd, &swapChain))) {
                void** qVtbl = *reinterpret_cast<void***>(queue);
                void** sVtbl = *reinterpret_cast<void***>(swapChain);

                const MH_STATUS s1 = MH_CreateHook(qVtbl[10], reinterpret_cast<void*>(&hkExecuteCommandLists), reinterpret_cast<void**>(&oExecuteCommandLists));
                const MH_STATUS s2 = MH_CreateHook(sVtbl[8], reinterpret_cast<void*>(&hkPresent), reinterpret_cast<void**>(&oPresent));
                const MH_STATUS s3 = MH_CreateHook(sVtbl[13], reinterpret_cast<void*>(&hkResizeBuffers), reinterpret_cast<void**>(&oResizeBuffers));

                if ((s1 == MH_OK || s1 == MH_ERROR_ALREADY_CREATED) &&
                    (s2 == MH_OK || s2 == MH_ERROR_ALREADY_CREATED) &&
                    (s3 == MH_OK || s3 == MH_ERROR_ALREADY_CREATED)) {
                    const MH_STATUS e1 = MH_EnableHook(qVtbl[10]);
                    const MH_STATUS e2 = MH_EnableHook(sVtbl[8]);
                    const MH_STATUS e3 = MH_EnableHook(sVtbl[13]);
                    ok = ((e1 == MH_OK || e1 == MH_ERROR_ENABLED) &&
                        (e2 == MH_OK || e2 == MH_ERROR_ENABLED) &&
                        (e3 == MH_OK || e3 == MH_ERROR_ENABLED));
                }
            }
        }
    }

    if (swapChain) swapChain->Release();
    if (queue)     queue->Release();
    if (device)    device->Release();
    if (factory)   factory->Release();
    if (dummyHwnd) DestroyWindow(dummyHwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);

    if (locked) ReleaseMutex(initMutex);
    if (initMutex) CloseHandle(initMutex);
    return ok;
}

static DWORD WINAPI MainThread(LPVOID) {
    InitFilePaths();
    ResetDebugLogFile();
    LoadConfigFromDisk();
    LoadOverlayIni();
    CleanupStaleUpdateFilesOnLaunch();
    if (g_activeSteamId64 != 0) {
        DebugLog("[BOOT] Config loaded: TekkenCustomTitleScreen_<SteamID>.ini (per-Steam profile)");
    }
    else {
        DebugLog("[BOOT] Config loaded: %s (fallback)", WideToUtf8(kIniFileName).c_str());
    }

    g_configSaveEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (g_configSaveEvent) {
        HANDLE cfgThread = CreateThread(nullptr, 0, ConfigWriterThread, nullptr, 0, nullptr);
        if (cfgThread) CloseHandle(cfgThread);
    }

    const MH_STATUS mh = MH_Initialize();
    if (mh != MH_OK && mh != MH_ERROR_ALREADY_INITIALIZED) {
        DebugLog("[BOOT] MH_Initialize failed (%d)", static_cast<int>(mh));
        return 1;
    }

    InstallTextInputKeyboardHooks();

    HWND gameHwnd = nullptr;
    while (!gameHwnd && g_running.load(std::memory_order_acquire)) {
        gameHwnd = FindGameWindow();
        if (!gameHwnd) Sleep(200);
    }
    if (!gameHwnd || !g_running.load(std::memory_order_acquire)) return 0;

    g_unrealHwnd.store(gameHwnd, std::memory_order_relaxed);
    const DWORD tid = GetWindowThreadProcessId(gameHwnd, nullptr);
    if (tid != 0) g_gameThreadId.store(tid, std::memory_order_relaxed);

    for (int wait = 0; wait < 150 && g_running.load(std::memory_order_acquire); ++wait) {
        HWND cur = FindGameWindow();
        if (cur) gameHwnd = cur;
        RECT rc{};
        if (IsWindowVisible(gameHwnd) && GetClientRect(gameHwnd, &rc) &&
            (rc.right - rc.left) > 0 && (rc.bottom - rc.top) > 0) {
            break;
        }
        Sleep(100);
    }
    if (!g_running.load(std::memory_order_acquire)) return 0;

    // Re-sync HWND and GameThread TID after visibility settles (avoids latching onto early splash window)
    if (HWND liveHwnd = FindGameWindow()) {
        gameHwnd = liveHwnd;
        g_unrealHwnd.store(gameHwnd, std::memory_order_relaxed);
        const DWORD liveTid = GetWindowThreadProcessId(gameHwnd, nullptr);
        if (liveTid != 0) g_gameThreadId.store(liveTid, std::memory_order_relaxed);
    }

    void* peAddr = nullptr;
    for (int attempt = 0; attempt < 160 && g_running.load(std::memory_order_acquire); ++attempt) {
        if (TryResolveProcessEventAddrSEH(&peAddr)) break;
        Sleep(250);
    }
    if (!peAddr || !g_running.load(std::memory_order_acquire)) {
        DebugLog("[BOOT] Failed to resolve UE5 ProcessEvent.");
        return 0;
    }

    // Attach to shared ProcessEvent bus early so we don't miss the very first Title Screen character load
    {
        HANDLE initMutex = OpenHookInitMutex();
        const bool peOk = AttachToSharedProcessEventBus(gameHwnd, peAddr, initMutex, &OnCustomStartScreenProcessEvent);
        if (initMutex) CloseHandle(initMutex);
        DebugLog("[BOOT] Shared ProcessEvent bus attach: %s", peOk ? "OK" : "FAILED");
    }

    StartSaveFolderWatcher();

    // Brief settle window so other ASI mods/overlays finish early-boot DX12 init cleanly
    Sleep(1500);
    if (!g_running.load(std::memory_order_acquire)) return 0;

    for (int attempt = 0; attempt < 30 && g_running.load(std::memory_order_acquire); ++attempt) {
        if (TryInitDX12HooksOnce()) {
            DebugLog("[BOOT] DX12 hooks installed on attempt %d (hwnd=%p)", attempt + 1, gameHwnd);
            break;
        }
        DebugLog("[BOOT] DX12 hook attempt %d failed, retrying...", attempt + 1);
        Sleep(500);
    }

    // Wait briefly for ImGui readiness, then run silent GitHub Releases update check if enabled
    for (int wait = 0; wait < 100 && !g_imguiInit.load(std::memory_order_acquire) && g_running.load(std::memory_order_acquire); ++wait) {
        Sleep(100);
    }
    bool checkUpdatesOnLaunch = true;
    {
        std::lock_guard<std::mutex> lock(g_cfgMutex);
        checkUpdatesOnLaunch = g_cfg.checkForUpdatesOnLaunch;
    }
    if (checkUpdatesOnLaunch && g_running.load(std::memory_order_acquire) && !g_shuttingDown.load(std::memory_order_acquire)) {
        StartUpdateCheckAsync(false);
    }

    return 0;
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID lpReserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = hModule;
        DisableThreadLibraryCalls(hModule);
        HANDLE t = CreateThread(nullptr, 0, MainThread, nullptr, 0, nullptr);
        if (t) CloseHandle(t);
    }
    else if (reason == DLL_PROCESS_DETACH) {
        g_shuttingDown.store(true, std::memory_order_release);
        g_running.store(false, std::memory_order_release);
        if (g_configSaveEvent) SetEvent(g_configSaveEvent);
        if (g_saveWatcherStopEvent) SetEvent(g_saveWatcherStopEvent);
        if (lpReserved == nullptr) {
            SetIdleTimeoutPatchEnabled(false);
            SetTitleInputBlockPatchEnabled(false);
            SetRebindMode(0);
            ReleaseBadgeSlot();
            ReleaseToastSlot();
            ReleaseSetupSlot();
            ReleaseUpdateSlot();
            ClosePresetsFolderWatcher();
        }
    }
    return TRUE;
}
