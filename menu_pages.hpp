// What the mod puts in Options > Custom Title Screen. Drawing and input are in native_menu.hpp.
#pragma once

namespace menu {
using native::Row; using native::Page;
using native::kSelect; using native::kButton; using native::kOpens;

// ---- Settings ----
static Config Cfg() { std::lock_guard<std::mutex> lock(g_cfgMutex); return g_cfg; }
template <class F> static void Edit(F change) {
    {
        std::lock_guard<std::mutex> lock(g_cfgMutex);
        change(g_cfg);
        SyncFastAtomicsLocked(g_cfg);
    }
    RequestConfigSave();
}
static bool Synced() { return Cfg().scopeMode == static_cast<int>(ScopeMode::FollowMainMenuSettings); }
static bool NotSynced() { return !Synced(); }
static bool CanPick() { return NotSynced() && g_rosterScanned && !g_controlsLockedBoot.load(std::memory_order_acquire); }
static void ReloadCharacter() {
    if (g_onTitleScreen.load(std::memory_order_acquire)) g_controlsLockedSwap.store(true, std::memory_order_release);
    g_pendingRefreshCharacter.store(true, std::memory_order_release);
}
static void TellLast() {
    std::string text;
    { std::lock_guard<std::mutex> lock(g_messageMutex); text = g_lastMessage; }
    if (!text.empty()) native::Tell(text);
}
static std::string Cut(const std::string& s) { return s.size() > 40 ? s.substr(0, 37) + "..." : s; }

// ---- Row makers ----
static Row Toggle(const char* label, const char* help, bool Config::* field, std::function<void(bool)> after = {}, std::function<bool()> usable = {}) {
    auto set = [=](bool on) { Edit([=](Config& c) { c.*field = on; }); if (after) after(on); };
    return { label, help, kSelect, [=] { set(!(Cfg().*field)); }, [=] { return std::string(Cfg().*field ? "On" : "Off"); },
        [=](int dir, int) { set(dir > 0); }, [=] { return Cfg().*field ? 1 : -1; }, usable };
}
static Row Choice(const char* label, const char* help, std::vector<std::string> names, std::function<int()> get, std::function<void(int)> set, std::function<bool()> usable = {}) {
    const int last = static_cast<int>(names.size()) - 1;
    return { label, help, kSelect, [=] { set(get() >= last ? 0 : get() + 1); }, [=] { return names[std::clamp(get(), 0, last)]; },
        [=](int dir, int) { set(std::clamp(get() + dir, 0, last)); }, [=] { return get() <= 0 ? -1 : get() >= last ? 1 : 0; }, usable };
}
static Row Button(const char* label, const char* help, std::function<void()> act, std::function<bool()> usable = {}) {
    return { label, help, kButton, std::move(act), {}, {}, {}, std::move(usable) };
}
static Row Opens(const char* label, const char* help, Page(*page)()) { return Button(label, help, [=] { native::Run(page); }); }
// Steps through a list that can change, and acts on the one shown
static Row Browse(const char* label, const char* help, int* index, std::function<std::vector<std::string>()> names, std::function<void(int)> act, const char* empty) {
    auto clampTo = [=](const std::vector<std::string>& n) { return *index = std::clamp(*index, 0, std::max(0, static_cast<int>(n.size()) - 1)); };
    return { label, help, kSelect, [=] { const auto n = names(); if (!n.empty()) act(clampTo(n)); },
        [=] { const auto n = names(); return n.empty() ? std::string(empty) : Cut(n[clampTo(n)]); },
        [=](int dir, int speed) { *index += dir * speed; clampTo(names()); },
        [=] { const auto n = names(); const int i = clampTo(n); return i <= 0 ? -1 : i + 1 >= static_cast<int>(n.size()) ? 1 : 0; },
        [=] { return !names().empty(); } };
}
static std::vector<std::string> CameraNames() {
    std::vector<std::string> n;
    for (int seq : kCameraDisplayOrder) n.push_back(GetCameraDisplayLabel(seq));
    return n;
}
static int CameraPlace(int seq) { for (int i = 0; i < kNumCameras; ++i) if (kCameraDisplayOrder[i] == seq) return i; return 0; }

// ---- Characters and outfits. An outfit is "<fighter>_P1..4 | C1..10 | S1..30" ----
static std::string OutfitKey(int fighter, const std::string& tag) { return std::to_string(fighter) + "_" + tag; }
static std::string OutfitLabel(const std::string& key) {
    const size_t u = key.find('_');
    return u == std::string::npos ? key : GetFighterLabelById(std::atoi(key.c_str())) + " - " + GetOutfitSlotFriendlyName(key.substr(u + 1));
}
static std::vector<int32_t> ByName(const std::unordered_set<int32_t>& ids) {
    std::vector<int32_t> v(ids.begin(), ids.end());
    std::sort(v.begin(), v.end(), [](int32_t a, int32_t b) { return GetFighterLabelById(a) < GetFighterLabelById(b); });
    return v;
}
static std::vector<std::string> ByName(const std::unordered_set<std::string>& keys) {
    std::vector<std::string> v(keys.begin(), keys.end());
    std::sort(v.begin(), v.end(), [](const std::string& a, const std::string& b) { return OutfitLabel(a) < OutfitLabel(b); });
    return v;
}
template <class T, class F> static std::vector<std::string> Labels(const std::vector<T>& v, F label) {
    std::vector<std::string> n; for (const auto& x : v) n.push_back(label(x)); return n;
}
static std::vector<std::string> OutfitsOf(int fighter) {     // every filled slot the fighter can wear
    std::vector<std::string> tags{ "P1", "P2", "P3", "P4" };
    std::lock_guard<std::mutex> lock(g_pathASlotIndexMutex);
    const auto& idx = g_pathASlotIndex;
    if (!idx.ready || fighter < 0) return tags;
    if (fighter < 60) for (int s = 0; s < kMaxCustomSlots; ++s) if (idx.customFilled[fighter][s]) tags.push_back("C" + std::to_string(s + 1));
    for (int s = 0; s < kMaxSharedSlots; ++s) if (idx.sharedFilled[s] && !SharedSlotHiddenFor(idx, s, fighter)) tags.push_back("S" + std::to_string(s + 1));
    return tags;
}
static void WearOutfit(Config& c, const std::string& tag) {
    const int n = std::max(1, std::atoi(tag.c_str() + 1)) - 1;
    if (tag[0] == 'C') { c.costumeCategory = 1; c.customSlotIndex = std::min(n, kMaxCustomSlots - 1); }
    else if (tag[0] == 'S') { c.costumeCategory = 2; c.sharedSlotIndex = std::min(n, kMaxSharedSlots - 1); }
    else { c.costumeCategory = 0; c.presetCostumeType = std::min(n, kMaxPresets - 1); }
    c.charSlotMemory[c.fighterId] = { c.costumeCategory, c.presetCostumeType, c.customSlotIndex, c.sharedSlotIndex };
}
static void SelectFighter(int fighter) {                     // in the outfit it wore last, if that slot is still filled
    const auto tags = OutfitsOf(fighter);
    Edit([&](Config& c) {
        c.fighterId = fighter;
        std::string tag = "P1";
        if (auto it = c.charSlotMemory.find(fighter); it != c.charSlotMemory.end()) {
            const auto& m = it->second;
            tag = m.costumeCategory == 1 ? "C" + std::to_string(m.customSlotIndex + 1) : m.costumeCategory == 2 ? "S" + std::to_string(m.sharedSlotIndex + 1)
                : "P" + std::to_string(std::clamp(m.presetCostumeType, 0, kMaxPresets - 1) + 1);
            if (std::find(tags.begin(), tags.end(), tag) == tags.end()) {
                auto same = std::find_if(tags.begin(), tags.end(), [&](const std::string& t) { return t[0] == tag[0]; });
                tag = same != tags.end() ? *same : "P1";
            }
        }
        WearOutfit(c, tag);
    });
    g_pendingProbeSlots.store(true, std::memory_order_release);
    ReloadCharacter();
}
// The game's costume types for Default 01-04. The fourth differs per fighter.
static int PresetType(int fighter, int preset) {
    if (preset < 2) return preset;
    if (preset == 2) return 10;
    for (int t : { 30, 20, 11 }) if (CallGetCharacterCustomizeSlotText(fighter, t, 0) == "Default 04") return t;
    return 30;
}
static bool PickOutfit(int fighter, std::string& tag) {      // the game's costume picker, in and out as a tag
    int type = 0, slot = -1;
    const int n = tag.size() > 1 ? std::max(1, std::atoi(tag.c_str() + 1)) - 1 : 0;
    if (tag[0] == 'C') { type = 50; slot = n; }
    else if (tag[0] == 'S') { type = 50; slot = kMaxCustomSlots + n; }
    else type = PresetType(fighter, n);
    if (!native::PickCostume(fighter, type, slot)) return false;
    const int preset = type == 0 ? 1 : type == 1 ? 2 : type == 10 ? 3 : type == 20 || type == 30 || type == 11 ? 4 : 0;
    if (type == 50 && slot >= 0 && slot < kMaxCustomSlots) tag = "C" + std::to_string(slot + 1);
    else if (type == 50 && slot >= 0 && slot < kMaxCustomSlots + kMaxSharedSlots) tag = "S" + std::to_string(slot - kMaxCustomSlots + 1);
    else if (preset) tag = "P" + std::to_string(preset);
    else { native::Tell("This outfit cannot be shown on the Title Screen."); return false; }
    return true;
}
static bool PickCharacter(int& fighter) {
    if (!native::PickFighter(fighter)) return false;
    std::lock_guard<std::mutex> lock(g_rosterMutex);
    return std::any_of(g_roster.begin(), g_roster.end(), [&](const FighterEntry& f) { return f.id == fighter; });
}

// ---- Character & Outfit ----
static Row FavoriteRow(const char* label, const char* help, bool outfit) {
    auto is = [=] { const Config c = Cfg(); const int f = GetActiveProfileFighterId(c);
        return outfit ? c.favoriteOutfits.count(OutfitKey(f, GetActiveOutfitSlotTag(c))) > 0 : c.favoriteFighters.count(f) > 0; };
    auto set = [=](bool on) { Edit([=](Config& c) {
        const int f = GetActiveProfileFighterId(c); const std::string key = OutfitKey(f, GetActiveOutfitSlotTag(c));
        if (outfit) { if (on) c.favoriteOutfits.insert(key); else c.favoriteOutfits.erase(key); }
        else if (on) c.favoriteFighters.insert(f); else c.favoriteFighters.erase(f); }); };
    return { label, help, kSelect, [=] { set(!is()); }, [=] { return std::string(is() ? "On" : "Off"); }, [=](int dir, int) { set(dir > 0); }, [=] { return is() ? 1 : -1; } };
}
static Page CharacterPage() {
    return { "Character & Outfit", {
        Choice("Character Source", "Main Menu shows the character from Screen Settings > Main Menu Character Display Settings. Custom lets you pick one here.",
            { "Custom", "Main Menu" }, [] { return Cfg().scopeMode; }, [](int v) { if (v == Cfg().scopeMode) return; Edit([=](Config& c) { c.scopeMode = v; }); ReloadCharacter(); }),
        { "Character", "Choose the character for the Title Screen.", kOpens,
            [] { int f = GetActiveProfileFighterId(Cfg()); if (PickCharacter(f) && f != Cfg().fighterId) SelectFighter(f); },
            [] { return GetFighterLabelById(GetActiveProfileFighterId(Cfg())); }, {}, {}, CanPick },
        { "Costume", "Choose the costume for the Title Screen.", kOpens,
            [] { const Config c = Cfg(); std::string tag = GetActiveOutfitSlotTag(c);
                if (PickOutfit(c.fighterId, tag)) { Edit([&](Config& e) { WearOutfit(e, tag); }); ReloadCharacter(); } },
            [] { return GetOutfitSlotFriendlyName(GetActiveOutfitSlotTag(Cfg())); }, {}, {}, CanPick },
        FavoriteRow("Favorite Character", "Mark this character as a favorite. Favorites can come up more often in the randomizer.", false),
        FavoriteRow("Favorite Costume", "Mark this costume as a favorite. Favorites can come up more often in the randomizer.", true),
    } };
}

// ---- Camera & Lighting. Saved per character, costume and camera angle ----
struct Active { int fighter; std::string tag; int camera; int variant; bool variants; };
static Active Now(const Config& c) {
    return { GetActiveProfileFighterId(c), GetActiveOutfitSlotTag(c), c.selectedCamera,
        c.selectedCamera == 0 ? g_activeCam00Variant.load() : 0, c.selectedCamera == 0 && g_activeCam00HasVariants.load() };
}
static CameraLightingProfile Profile() { const Config c = Cfg(); const Active a = Now(c); return GetCameraProfileCopy(c, a.fighter, a.tag, a.camera, a.variant); }
static void SetProfile(const CameraLightingProfile& p) { Edit([&](Config& c) { const Active a = Now(c); GetOrCreateCameraProfile(c, a.fighter, a.tag, a.camera, a.variant) = p; }); }
static Row CameraRow() {
    return Choice("Camera Angle", "Choose the camera angle for the Title Screen.", CameraNames(), [] { return CameraPlace(Cfg().selectedCamera); },
        [](int v) { Edit([=](Config& c) { c.selectedCamera = kCameraDisplayOrder[v]; }); g_pendingApplyCamera.store(true, std::memory_order_release); });
}
static Row Slider(const char* label, const char* help, float CameraLightingProfile::* field, float low, float high, float unit) {
    return { label, help, kSelect, {}, [=] {
            const float v = Profile().*field; char s[32];
            if (field == &CameraLightingProfile::aperture && v < 0.001f) return std::string("Default");
            if (std::fabs(v) < unit / 2) return std::string("0");
            std::snprintf(s, sizeof(s), low < 0 ? (unit < 0.1f ? "%+.2f" : "%+.0f") : unit < 1.0f ? "%.1f" : "%.0f", v); return std::string(s);
        }, [=](int dir, int speed) {
            CameraLightingProfile p = Profile();
            p.*field = std::clamp(std::round(p.*field / unit + static_cast<float>(dir * speed)) * unit, low, high);
            SetProfile(p);
        }, [=] { const float v = Profile().*field; return v <= low ? -1 : v >= high ? 1 : 0; } };
}
static Page CameraPage() {
    using P = CameraLightingProfile;
    return { "Camera & Lighting", {
        CameraRow(),
        Slider("Camera Height", "Move the camera up or down.", &P::camHeight, -150, 150, 1),
        Slider("Camera Side", "Move the camera left or right.", &P::camHorizontal, -150, 150, 1),
        Slider("Camera Distance", "Move the camera closer or further away.", &P::camDistance, -200, 200, 1),
        Slider("Camera Rotation", "Turn the camera around the character.", &P::camRotation, -180, 180, 1),
        Slider("Aperture", "Set the background blur. Lower values blur more.", &P::aperture, 0, 22, 0.1f),
        Slider("Light Height", "Move the lights up or down.", &P::lightHeight, -150, 150, 1),
        Slider("Light Distance", "Move the lights closer or further away.", &P::lightDistance, -200, 200, 1),
        Slider("Light Rotation", "Turn the lights around the character.", &P::lightRotation, -180, 180, 1),
        Slider("Scene Brightness", "Set the overall brightness.", &P::sceneBrightness, -5, 5, 0.05f),
        Slider("Ambient Light", "Set the strength of the light that comes from all sides.", &P::skyLightIntensity, 0, 150, 1),
        Slider("Smoke Height", "Move the smoke up or down.", &P::smokeOffset, -300, 300, 1),
        Button("Restore Default Settings", "Reset the camera and lighting for this character, costume and camera angle.",
            [] { if (native::Confirm("Restore the default camera and lighting for this character, costume and camera angle?", "Restore")) SetProfile({}); }),
    }, true };
}

// ---- Presets & Backups ----
static int s_copyAngle = 0, s_preset = 0, s_backup = 0, s_allPresets = 0;
static std::vector<PresetTxtEntry> PresetFiles() {
    const Active a = Now(Cfg());
    std::vector<PresetTxtEntry> v;
    for (const auto& e : g_presetTxtFiles)
        if (s_allPresets || (e.hasMetadata && e.fighterId == a.fighter && e.camIdx == a.camera && (a.camera || e.camVariant == a.variant))) v.push_back(e);
    return v;
}
static void CopyTo(const std::vector<std::string>& tags, const std::vector<int>& cameras) {
    const CameraLightingProfile p = Profile();
    Edit([&](Config& c) { const Active a = Now(c);
        for (const auto& t : tags) for (int cam : cameras) GetOrCreateCameraProfile(c, a.fighter, t, cam, cam == 0 ? g_activeCam00Variant.load() : 0) = p; });
}
static void ExportPreset() {
    const Active a = Now(Cfg()); const std::string name = GetFighterLabelById(a.fighter); std::string file;
    const std::string path = BuildPresetRelativePath("Presets", name, a.tag, a.camera, a.variant, a.variants, file);
    if (PresetFileExists(path) && !native::Confirm(file + " already exists. Overwrite it?", "Overwrite")) return;
    native::Tell(ExportCameraProfileToTxt(a.fighter, name, a.tag, a.camera, Profile(), file, a.variant, a.variants) ? "Exported " + file : "The preset could not be exported.");
    RefreshPresetTxtFileList();
}
static Page PresetsPage() {
    RefreshPresetTxtFileList();
    return { "Presets & Backups", {
        Browse("Copy to Camera Angle", "Copy the current camera and lighting settings to another camera angle.", &s_copyAngle, CameraNames,
            [](int i) { CopyTo({ Now(Cfg()).tag }, { kCameraDisplayOrder[i] }); native::Tell(std::string("Copied to ") + GetCameraDisplayLabel(kCameraDisplayOrder[i])); }, ""),
        Button("Copy to All Camera Angles", "Copy the current camera and lighting settings to every camera angle.",
            [] { if (!native::Confirm("Copy the current settings to all camera angles?", "Copy")) return; CopyTo({ Now(Cfg()).tag }, { 0, 1, 2, 3, 4, 5, 6 }); }),
        Button("Copy to Costume", "Copy the current camera and lighting settings to another costume of this character.",
            [] { const Active a = Now(Cfg()); std::string tag = a.tag; if (PickOutfit(a.fighter, tag) && tag != a.tag) CopyTo({ tag }, { a.camera }); }),
        Button("Copy to All Costumes", "Copy the current camera and lighting settings to every costume of this character.",
            [] { if (!native::Confirm("Copy the current settings to all costumes of this character?", "Copy")) return; const Active a = Now(Cfg()); CopyTo(OutfitsOf(a.fighter), { a.camera }); }),
        Button("Export Preset", "Save the current camera and lighting settings to a file you can share.", ExportPreset),
        Choice("Preset Files Shown", "Show only files for this character and camera angle, or all files.", { "Matching", "All" }, [] { return s_allPresets; }, [](int v) { s_allPresets = v; }),
        Browse("Import Preset", "Load camera and lighting settings from a file.", &s_preset, [] { return Labels(PresetFiles(), [](const auto& e) { return e.displayLabel; }); },
            [](int i) { const auto files = PresetFiles(); CameraLightingProfile p{}; bool meta = false; int32_t fighter = -1; int camera = -1, variant = 0;
                const bool ok = i < static_cast<int>(files.size()) && ImportCameraProfileFromTxt(files[i].relPath, p, &meta, &fighter, &camera, &variant);
                if (ok) SetProfile(p);
                native::Tell(ok ? "Imported " + files[i].displayLabel : "The preset could not be imported."); }, "None"),
        Button("Open Presets Folder", "Open the folder with your preset files.", [] { EnsureDirRecursive(g_presetsDirW); OpenUrlAsync(WideToUtf8(g_presetsDirW)); }),
        Button("Create Backup", "Back up every changed camera and lighting setting.",
            [] { const int n = ExportAllModifiedCameraProfilesToBackup(Cfg()); RefreshPresetTxtFileList();
                native::Tell(n > 0 ? "Backed up " + std::to_string(n) + " settings." : n == 0 ? "There are no changed settings to back up." : "The backup could not be created."); }),
        Browse("Restore Backup", "Restore the settings from a backup.", &s_backup, [] { return Labels(g_backupSnapshots, [](const auto& b) { return b.displayLabel; }); },
            [](int i) { if (i >= static_cast<int>(g_backupSnapshots.size())) return;
                const std::string folder = g_backupSnapshots[i].folderName;
                if (!native::Confirm("Restore this backup? Current settings in it will be replaced.", "Restore")) return;
                int n = 0; Edit([&](Config& c) { n = RestoreBackupSnapshot(folder, c); });
                native::Tell(n > 0 ? "Restored " + std::to_string(n) + " settings." : "The backup could not be restored."); }, "None"),
        Button("Open Backups Folder", "Open the folder with your backups.", [] { EnsureDirRecursive(g_backupsDirW); OpenUrlAsync(WideToUtf8(g_backupsDirW)); }),
    } };
}

// ---- Favorites and the randomizer's filter: the same page over two different lists ----
static Page ListPage(bool favorites) {
    static int s_fighter[2], s_outfit[2];
    const auto fighters = favorites ? &Config::favoriteFighters : &Config::randomizeCharList;
    const auto outfits = favorites ? &Config::favoriteOutfits : &Config::randomizeOutfitList;
    int* fi = &s_fighter[favorites], * oi = &s_outfit[favorites];
    auto F = [=] { return ByName(Cfg().*fighters); };
    auto O = [=] { return ByName(Cfg().*outfits); };
    auto at = [](const auto& v, int* i) { return v[std::clamp(*i, 0, static_cast<int>(v.size()) - 1)]; };
    auto wear = [=](int fighter, const std::string& tag) {
        if (!favorites) return;
        if (!CanPick()) { native::Tell("Set Character Source to Custom to use a favorite."); return; }
        SelectFighter(fighter);
        if (!tag.empty()) { Edit([&](Config& c) { WearOutfit(c, tag); }); ReloadCharacter(); }
        native::Tell((tag.empty() ? GetFighterLabelById(fighter) : OutfitLabel(OutfitKey(fighter, tag))) + " is now on the Title Screen.");
    };
    auto ready = [] { return static_cast<bool>(g_rosterScanned); };
    Page p{ favorites ? "Favorites" : "Randomizer Filter", {
        Browse("Characters", favorites ? "Your favorite characters. Confirm to show the selected one on the Title Screen." : "The characters in the filter.", fi,
            [=] { return Labels(F(), GetFighterLabelById); }, [=](int i) { wear(F()[i], ""); }, "None"),
        Button("Add Character", "Add a character to the list.", [=] { int f = GetActiveProfileFighterId(Cfg()); if (PickCharacter(f)) Edit([=](Config& c) { (c.*fighters).insert(f); }); }, ready),
        Button("Remove Character", "Remove the character shown above from the list.", [=] { const int f = at(F(), fi); Edit([=](Config& c) { (c.*fighters).erase(f); }); }, [=] { return !F().empty(); }),
        Browse("Costumes", favorites ? "Your favorite costumes. Confirm to show the selected one on the Title Screen." : "The costumes in the filter.", oi,
            [=] { return Labels(O(), OutfitLabel); }, [=](int i) { const std::string k = O()[i]; wear(std::atoi(k.c_str()), k.substr(k.find('_') + 1)); }, "None"),
        Button("Add Costume", "Choose a character, then the costume to add to the list.", [=] { int f = GetActiveProfileFighterId(Cfg()); std::string tag = "P1";
            if (PickCharacter(f) && PickOutfit(f, tag)) Edit([&](Config& c) { (c.*outfits).insert(OutfitKey(f, tag)); }); }, ready),
        Button("Remove Costume", "Remove the costume shown above from the list.", [=] { const std::string k = at(O(), oi); Edit([&](Config& c) { (c.*outfits).erase(k); }); }, [=] { return !O().empty(); }),
        Button("Clear List", "Remove everything from the list.", [=] { if (native::Confirm("Remove every character and costume from this list?", "Clear")) Edit([=](Config& c) { (c.*fighters).clear(); (c.*outfits).clear(); }); },
            [=] { return !F().empty() || !O().empty(); }),
    } };
    return p;
}

// ---- Randomizer ----
static Page AnglesPage() {
    Page p{ "Random Camera Angles", {} };
    for (int seq : kCameraDisplayOrder) {
        auto on = [=] { return (Cfg().randomizeCameraMask >> seq & 1u) != 0; };
        auto set = [=](bool v) { Edit([=](Config& c) { const uint32_t m = v ? c.randomizeCameraMask | 1u << seq : c.randomizeCameraMask & ~(1u << seq); if (m & 0x7Fu) c.randomizeCameraMask = m; }); };
        p.rows.push_back({ GetCameraDisplayLabel(seq), "Allow this camera angle when randomizing. At least one stays on.", kSelect, [=] { set(!on()); },
            [=] { return std::string(on() ? "On" : "Off"); }, [=](int dir, int) { set(dir > 0); }, [=] { return on() ? 1 : -1; } });
    }
    return p;
}
static void RestartCycle() { g_autoCycleLastActionMs.store(GetTickCount64(), std::memory_order_relaxed); }
static Page CyclePage() {
    auto on = [] { return Cfg().autoCycleEnabled; };
    return { "Auto-Cycle", {
        Toggle("Auto-Cycle", "Change the Title Screen character by itself while it is up.", &Config::autoCycleEnabled, [](bool) { RestartCycle(); }, NotSynced),
        { "Interval", "Time between changes.", kSelect, {}, [] { char s[32]; std::snprintf(s, sizeof(s), "%.1f min", Cfg().autoCycleIntervalMin); return std::string(s); },
            [](int dir, int speed) { Edit([=](Config& c) { c.autoCycleIntervalMin = std::clamp(c.autoCycleIntervalMin + 0.5f * static_cast<float>(dir * speed), 0.5f, 30.0f); }); RestartCycle(); },
            [] { const float v = Cfg().autoCycleIntervalMin; return v <= 0.5f ? -1 : v >= 30.0f ? 1 : 0; }, on },
        Choice("Order", "What comes next.", { "Random", "Next Costume", "Next Character" }, [] { return Cfg().autoCycleMode; }, [](int v) { Edit([=](Config& c) { c.autoCycleMode = v; }); RestartCycle(); }, on),
    } };
}
static Page RandomPage() {
    return { "Randomizer", {
        Toggle("Randomize on Launch", "Start the game with a random character on the Title Screen.", &Config::randomizeOnBoot, {}, NotSynced),
        Button("Randomize Now", "Pick a random character and costume for the Title Screen.",
            [] { RollRandomTitleCharacterOnGameThread(/*triggerReload=*/g_onTitleScreen.load(std::memory_order_acquire), /*showToastMsg=*/true); TellLast(); }, CanPick),
        Choice("Filter Mode", "Leave out what is in the filter, or use only that.", { "Exclude Listed", "Only Listed" }, [] { return Cfg().randomizeListMode; }, [](int v) { Edit([=](Config& c) { c.randomizeListMode = v; }); }),
        Opens("Filter", "Choose the characters and costumes in the filter.", [] { return ListPage(false); }),
        Toggle("Preset Costumes", "Include preset costumes.", &Config::randomizeIncludePresets),
        Toggle("Custom Slots", "Include each character's own customizations.", &Config::randomizeIncludeCustom),
        Toggle("Shared Slots", "Include shared customizations.", &Config::randomizeIncludeShared),
        Toggle("Favorites Only", "Use only favorite characters and costumes.", &Config::randomizeFavoritesOnly),
        Choice("Favorites Chance", "How much more often favorites come up.", { "x1", "x2", "x3", "x4", "x5" }, [] { return Cfg().randomizeFavoriteWeight - 1; }, [](int v) { Edit([=](Config& c) { c.randomizeFavoriteWeight = v + 1; }); }),
        Toggle("Randomize Camera Angle", "Also pick a random camera angle.", &Config::randomizeCameraAngle),
        Opens("Allowed Camera Angles", "Choose which camera angles can come up.", AnglesPage),
        Opens("Auto-Cycle", "Change the Title Screen character by itself.", CyclePage),
    } };
}

// ---- Shortcuts ----
struct Shortcut { int mode; const char* label; KeyBind Config::* key; bool Config::* on; };
static constexpr Shortcut kShortcuts[] = {
    { 3, "Cycle Camera Angle", &Config::cycleCameraBind, &Config::enableCycleCameraBind },
    { 4, "Keep Title Screen Up", &Config::toggleIdleBind, &Config::enableToggleIdleBind },
    { 5, "Hide Title Screen UI", &Config::toggleHideUIBind, &Config::enableToggleHideUIBind },
    { 6, "Randomize Now", &Config::rollRandomBind, &Config::enableRollRandomBind },
    { 7, "Previous Character", &Config::prevCharBind, &Config::enablePrevCharBind },
    { 8, "Next Character", &Config::nextCharBind, &Config::enableNextCharBind },
    { 9, "Previous Costume", &Config::prevOutfitBind, &Config::enablePrevOutfitBind },
    { 10, "Next Costume", &Config::nextOutfitBind, &Config::enableNextOutfitBind },
};
static void AssignKey(int mode) {
    native::WaitFrames(native::g_ui.fiber, 12);              // let go of the button that got us here
    SetRebindMode(mode);
    for (int i = 0; i < 600 && g_rebindMode.load(std::memory_order_acquire) == mode; ++i) { native::Refresh(); native::WaitFrames(native::g_ui.fiber, 1); }
    SetRebindMode(0);
    native::WaitFrames(native::g_ui.fiber, 12);
}
static Page ShortcutsPage() {
    Page p{ "Shortcuts", {} };
    for (const Shortcut& s : kShortcuts)
        p.rows.push_back({ s.label, "Confirm to assign a key. Backspace clears it and Esc cancels. Left and right turn the shortcut off and on.", kSelect, [&s] { AssignKey(s.mode); },
            [&s] { if (g_rebindMode.load(std::memory_order_acquire) == s.mode) return std::string("Press a key..."); const Config c = Cfg(); return (c.*s.on ? "" : "Off: ") + KeyBindToString(c.*s.key); },
            [&s](int dir, int) { Edit([&](Config& c) { c.*s.on = dir > 0; }); }, [&s] { return Cfg().*s.on ? 1 : -1; } });
    p.rows.push_back(Button("Restore Default Settings", "Reset every shortcut.", [] { if (native::Confirm("Restore the default shortcuts?", "Restore"))
        Edit([](Config& c) { const Config d; for (const Shortcut& s : kShortcuts) { c.*s.key = d.*s.key; c.*s.on = d.*s.on; } }); }));
    return p;
}

// ---- Updates ----
static UpdateInfo Update() { std::lock_guard<std::mutex> lock(g_updateMutex); return g_updateInfo; }
static std::string UpdateStatus() {
    const UpdateInfo u = Update();
    switch (u.state) {
    case UpdateState::Checking: return "Checking...";
    case UpdateState::UpToDate: return "Up to date";
    case UpdateState::Available: return "v" + u.latestVersion + " available";
    case UpdateState::Downloading: return "Downloading...";
    case UpdateState::Installed: return "Restart the game";
    case UpdateState::Error: return "Failed";
    default: return std::string("v") + kModVersion;
    }
}
static Page UpdatesPage() {
    return { "Updates", {
        Toggle("Check on Launch", "Look for a new version when the game starts.", &Config::checkForUpdatesOnLaunch),
        Toggle("Keep Old Versions", "Keep a copy of the old version when updating.", &Config::keepOldBackups),
        { "Check for Updates", "Look for a new version of Custom Title Screen now.", kOpens, [] { StartUpdateCheckAsync(true); }, UpdateStatus, {}, {}, [] { return !g_updateWorkerRunning.load(); } },
        Button("Install Update", "Download the new version. It is used from the next launch.", [] { if (native::Confirm("Install v" + Update().latestVersion + "?", "Install")) StartUpdateDownloadAsync(); },
            [] { return Update().state == UpdateState::Available; }),
        Button("Open Release Page", "Open the release page in your browser.", [] { const std::string u = Update().releasePageUrl; OpenUrlAsync(u.empty() ? kDefaultReleasePageUrl : u); }),
    } };
}

static Page MainPage() {
    g_pendingSaveWatcherRefresh.store(true, std::memory_order_release);
    return { "Custom Title Screen", {
        Opens("Character & Outfit", "Choose who is on the Title Screen and what they wear.", CharacterPage),
        CameraRow(),
        Opens("Camera & Lighting", "Adjust the camera and lighting for the current character, costume and camera angle.", CameraPage),
        Opens("Presets & Backups", "Copy, share and back up camera and lighting settings.", PresetsPage),
        Opens("Favorites", "Manage your favorite characters and costumes.", [] { return ListPage(true); }),
        Opens("Randomizer", "Show random characters on the Title Screen.", RandomPage),
        Toggle("Keep Title Screen Up", "Stay on the Title Screen instead of playing the opening movie.", &Config::preventIdleTimeout, [](bool on) { SetIdleTimeoutPatchEnabled(on); }),
        Toggle("Hide Title Screen UI", "Hide the logo and text on the Title Screen.", &Config::hideTitleUI, [](bool) { g_pendingApplyHideTitleUI.store(true, std::memory_order_release); }),
        Toggle("Block Title Screen Inputs", "Ignore every button on the Title Screen except the shortcuts. Press F2 there to turn this off again.", &Config::blockTitleInputs, [](bool) { UpdateEffectiveTitleInputBlock(); }),
        Toggle("Ignore Inputs in Background", "Ignore buttons on the Title Screen while another window is in front.", &Config::ignoreUnfocusedInputs, [](bool) { UpdateEffectiveTitleInputBlock(); }),
        Opens("Shortcuts", "Assign keyboard shortcuts for the Title Screen.", ShortcutsPage),
        Opens("Updates", "Check for new versions.", UpdatesPage),
    } };
}
}

static void SetShortcut(int mode, const KeyBind& key) {
    for (const auto& s : menu::kShortcuts) if (s.mode == mode) menu::Edit([&](Config& c) { c.*s.key = key; });
}
static void InstallMenu() { native::Install("Custom Title Screen", "Change the character, camera and lighting of the Title Screen.", menu::MainPage); }
