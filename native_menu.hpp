// Draws pages with Tekken 8's own Options window, dialogs, fighter grid and costume picker, and adds an entry to the Options list.
// Everything here runs in the game's menu fiber. Include after the engine helpers of dllmain.cpp.
#pragma once
#include <functional>
#include "signatures.hpp"

namespace native {

// ---- The game's objects: virtual functions by byte offset in their table ----
template <class R = void, class... A> R Call(void* o, int slot, A... a) {
    return reinterpret_cast<R(*)(void*, A...)>((*static_cast<void***>(o))[slot / 8])(o, a...);
}
struct GameValue { uint32_t id; std::string text; int32_t a, b; };
struct GameRow { uint32_t id, type; std::string title; std::vector<GameValue> values; std::string help; uint32_t guide; };
struct GamePage { uint32_t id; std::string title; uint32_t type; std::vector<GameRow> rows; };
struct GameEntry { uint32_t id; std::string title; uint32_t condition; std::string help; uint32_t guide; };
static_assert(sizeof(GameValue) == 48 && sizeof(GameRow) == 104 && sizeof(GamePage) == 72 && sizeof(GameEntry) == 88);
enum : uint32_t { kSelect = 1476535279u, kButton = 1527036283u, kOpens = 1433082518u };     // row types: < value >, button, value that opens something
enum : int { kSndCursor = 273, kSndDecide = 10923, kSndCancel = 239, kSndDenied = 10928 };
constexpr uint32_t kPageId = 0x54535450, kEntryId = 0x54535445;
constexpr int kOptionsTable = 66;

static void** g_input, ** g_sound, ** g_guide, ** g_help, ** g_tables;
static void  (*WaitFrames)(void* fiber, int frames);
static bool  (*IsDecide)(const uint32_t*);
static bool  (*IsCancel)(const uint32_t*);
static uint32_t (*MoveRows)(const uint32_t* repeat, int* cursor, int count, const uint8_t* usable, const uint32_t* pressed);
static uint8_t* (*TableGet)(void* tables, int id);
static void* (*WindowNew)();
static void* (*DialogNew)(int);
static void* (*FighterPickerNew)();
static void* (*CostumePickerNew)();
static void* (*OptionsInit)(void* list);

static void Sound(int id) {
    if (void* s = *g_sound) if (void* player = static_cast<void**>(s)[1]) Call(player, 40, id, -1);
}

// ---- Our pages ----
struct Row {
    const char* label; const char* help; uint32_t type = kButton;
    std::function<void()> decide;
    std::function<std::string()> value;
    std::function<void(int dir, int speed)> step;           // left / right; speed grows while held
    std::function<int()> at;                                // -1 first value, 1 last value, 0 in between or endless
    std::function<bool()> usable;
};
struct Page { const char* title; std::vector<Row> rows; bool clears = false; };     // clears: the menu fades while a value changes

static struct {
    void* fiber = nullptr; void* window = nullptr;
    const Page* page = nullptr;                             // the one on screen
    GamePage game;
    std::vector<std::string> shown;                         // what every row says now
    int click = -1, hover = -1, arrowRow = -1, arrowDir = 0;
} g_ui;

static bool Usable(const Row& r) { return !r.usable || r.usable(); }

// The game looks its texts up by id. Ours carry the text itself ("TS:...").
struct TextId { const wchar_t* data; int32_t num, max; };
static bool (*o_TextFind)(void*, uint64_t, const TextId*, SDK::FText*);
static bool hkTextFind(void* self, uint64_t hash, const TextId* id, SDK::FText* out) {
    if (id && id->num > 3 && id->data[0] == L'T' && id->data[1] == L'S' && id->data[2] == L':' && MakeText(id->data + 3, *out)) return true;
    return o_TextFind(self, hash, id, out);
}
static std::string Id(const std::string& text) { return "TS:" + text; }

static uint32_t GuideOf(uint32_t type) {                     // the button guide the game itself shows on such a row
    uint8_t* table = TableGet(*g_tables, kOptionsTable);
    if (!table) return 0;
    for (const GamePage& p : *reinterpret_cast<std::vector<GamePage>*>(table + 56))
        for (const GameRow& r : p.rows) if (r.type == type && r.guide) return r.guide;
    return 0;
}
static GamePage* (*o_PageFind)(void*, uint32_t);
static GamePage* hkPageFind(void* table, uint32_t id) { return id == kPageId ? &g_ui.game : o_PageFind(table, id); }

// Values are drawn as they are, not looked up. The window keeps its own copy of the rows, in the game's memory: write
// inside the room the copy was made with, so nothing of the game's is ever allocated or freed here.
constexpr size_t kValueRoom = 95;
static void PutValue(int row, int at, const std::string& text) {
    GameRow* r = Call<GameRow*>(g_ui.window, 160, static_cast<uint32_t>(row + 1));
    if (!r || at >= static_cast<int>(r->values.size())) return;
    std::string& s = r->values[at].text;
    s.assign(text, 0, std::min(kValueRoom, s.capacity()));
    Call(g_ui.window, 104, row, at);
}
static void Refresh(bool all = false) {
    for (size_t i = 0; i < g_ui.page->rows.size(); ++i) {
        const Row& r = g_ui.page->rows[i];
        const bool usable = Usable(r);
        const int at = r.at ? r.at() : 0;
        std::string now = (usable ? "+" : "-") + std::to_string(at) + (r.value ? r.value() : "");
        if (!all && now == g_ui.shown[i]) continue;
        g_ui.shown[i] = std::move(now);
        if (r.value) PutValue(static_cast<int>(i), at + 1, r.value());
        Call(g_ui.window, 216, static_cast<int>(i), !usable);     // SetInvalidFlag: greys the row, hides its value
    }
}
static void Bars(bool show) {
    if (*g_guide) Call(*g_guide, 40, show);
    if (*g_help) Call(*g_help, 8, show ? 1 : 0, true);
}
static void Show(const Page& page, int cursor) {
    g_ui.page = &page;
    g_ui.game = { kPageId, Id(page.title), 0, {} };
    for (size_t i = 0; i < page.rows.size(); ++i) {
        const Row& r = page.rows[i];
        GameRow g{ static_cast<uint32_t>(i + 1), r.type, Id(r.label), {}, Id(r.help), GuideOf(r.type) };
        // Always three values, the middle one standing for "anything between": the game then draws its arrows right.
        if (r.value) for (uint32_t v = 0; v < 3; ++v) g.values.push_back({ v + 1, std::string(kValueRoom, ' '), 0, 0 });
        g_ui.game.rows.push_back(std::move(g));
    }
    g_ui.shown.assign(page.rows.size(), "");
    g_ui.click = g_ui.hover = g_ui.arrowRow = -1;
    Call(g_ui.window, 32, kPageId, false);
    using One = std::function<void(int)>; using Two = std::function<void(int, int)>;
    Call<void, One, One, Two>(g_ui.window, 40, [](int row) { g_ui.click = row; }, [](int row) { g_ui.hover = row; },
        [](int row, int dir) { g_ui.arrowRow = row; g_ui.arrowDir = dir ? 1 : -1; });
    Refresh(true);
    WaitFrames(g_ui.fiber, 1);
    Call(g_ui.window, 48, g_ui.fiber, true);
    Call(g_ui.window, 88, cursor);
    Bars(true);
}
static void Hide() {
    if (!g_ui.page) return;
    g_ui.page = nullptr;
    Bars(false);
    Call(g_ui.window, 56, g_ui.fiber, true);
}

// Runs one page until the player goes back. Pages opened from a row run inside this one.
static void Run(const std::function<Page()>& make) {
    Hide();
    Page page = make();
    int cursor = 0, held = 0; ULONGLONG lastStep = 0;
    Show(page, cursor);
    for (;; WaitFrames(g_ui.fiber, 1)) {
        uint32_t pressed = 0, repeat = 0, mouse = 0;
        Call(*g_input, 32, &pressed, 3); Call(*g_input, 40, &repeat, 3); Call(*g_input, 64, &mouse);
        const int before = cursor, count = static_cast<int>(page.rows.size());
        bool decide = IsDecide(&pressed);
        int dir = repeat & 4 ? -1 : repeat & 8 ? 1 : 0;
        MoveRows(&repeat, &cursor, count, nullptr, &pressed);
        if (g_ui.hover >= 0) cursor = g_ui.hover;
        if (g_ui.click >= 0) { cursor = g_ui.click; decide = true; }
        if (g_ui.arrowRow >= 0) { dir = g_ui.arrowDir; }
        g_ui.hover = g_ui.click = g_ui.arrowRow = -1;
        cursor = std::clamp(cursor, 0, count - 1);
        if (cursor != before) { g_adjustUntilMs.store(0, std::memory_order_release); Call(g_ui.window, 88, cursor); Sound(kSndCursor); continue; }
        const Row& r = page.rows[cursor];
        if (decide && (r.decide || r.step)) {
            if (!Usable(r)) { Sound(kSndDenied); continue; }
            Sound(kSndDecide);
            if (r.decide) { if (r.type != kSelect) Call(g_ui.window, 112, cursor); r.decide(); } else r.step(1, 1);
            if (!g_ui.page) { page = make(); cursor = std::min(cursor, static_cast<int>(page.rows.size()) - 1); Show(page, cursor); }
            else Refresh();
            continue;
        }
        if (dir && r.step) {
            if (!Usable(r)) { if (pressed & 12) Sound(kSndDenied); continue; }
            const ULONGLONG now = GetTickCount64();
            held = now - lastStep < 250 ? held + 1 : 0; lastStep = now;
            r.step(dir, held > 30 ? 10 : held > 10 ? 5 : 1);
            Sound(kSndCursor); Refresh();
            if (page.clears) { g_adjustRow.store(cursor, std::memory_order_relaxed); g_adjustUntilMs.store(now + 600, std::memory_order_release); }
            continue;
        }
        if (IsCancel(&pressed) || (mouse & 1)) { Sound(kSndCancel); break; }
        Refresh();                                          // values that change by themselves
    }
    g_adjustUntilMs.store(0, std::memory_order_release);
    Hide();
}

// ---- Dialogs ----
static int Ask(const std::string& text, std::initializer_list<const char*> buttons, int preset = 0) {
    void* d = DialogNew(0);
    const std::string body = Id(text);
    std::vector<std::string> names; for (const char* b : buttons) names.push_back(Id(b));
    Call(d, 32, body.c_str());
    for (size_t i = 0; i < names.size(); ++i) Call(d, 64, names[i].c_str(), static_cast<int>(i), 0, -1, true);
    Call(d, 176, preset);
    Call(d, 112, 0, 3, true);
    while (!Call<bool>(d, 200)) WaitFrames(g_ui.fiber, 1);
    const int r = Call<int>(d, 168);
    Call(d, 0, 1);
    return r;
}
static void Tell(const std::string& text) { Ask(text, { "OK" }); }
static bool Confirm(const std::string& text, const char* yes) { return Ask(text, { yes, "Cancel" }, 1) == 0; }

// ---- The game's own pickers. False when the player backs out ----
static void PickerGuide(bool show) {                          // move, confirm, back
    if (!*g_guide) return;
    Call(*g_guide, 40, show);
    if (show) Call(*g_guide, 96, "quick_select_6");
}
static bool PickFighter(int& fighter) {
    Hide();
    void* p = FighterPickerNew();
    Call(p, 8, 1, false);
    Call(p, 16, g_ui.fiber);
    Call(p, 32, fighter, true);
    PickerGuide(true);
    Call(p, 48, g_ui.fiber);
    PickerGuide(false);
    const bool ok = !Call<bool>(p, 72);
    if (ok) fighter = Call<int>(p, 88);
    Call(p, 0, 1);
    return ok;
}
// type 50 = a customization slot: 0-9 the fighter's own, 10-39 shared. Any other type is a preset costume.
static bool PickCostume(int fighter, int& type, int& slot) {
    Hide();
    void* p = CostumePickerNew();
    Call(p, 24, 0, true, true, 0x80);                       // as Options opens it: the third is the mouse (without it clicks and right-click back do nothing)
    int picked[2] = { type, slot };                         // closing clears the choice, so keep it while the picker is open
    auto keep = [&] { picked[0] = Call<int>(p, 88); picked[1] = Call<int>(p, 96); };
    Call<void, std::function<void(int)>>(p, 104, [&](int) { keep(); });     // confirmed
    while (!Call<bool>(p, 16)) WaitFrames(g_ui.fiber, 1);
    Call(p, 56, g_ui.fiber, fighter, type, slot, true, static_cast<void*>(nullptr));
    PickerGuide(true);
    while (Call<bool>(p, 40)) { keep(); WaitFrames(g_ui.fiber, 1); }
    PickerGuide(false);
    const bool ok = !Call<bool>(p, 80);
    if (ok) { type = picked[0]; slot = picked[1]; }
    Call(p, 0, 1);
    return ok;
}

// ---- The entry in the Options list ----
static const char* g_entryTitle, * g_entryHelp;
static std::function<Page()> g_firstPage;
static void* g_list = nullptr;
static void (*o_OptionsBuild)(void* task);
static void hkOptionsBuild(void* task) {
    g_list = task;
    uint8_t* table = TableGet(*g_tables, kOptionsTable);
    if (!table) return o_OptionsBuild(task);
    auto& entries = *reinterpret_cast<std::vector<GameEntry>*>(table + 32);
    std::vector<GameEntry> mine = entries;                  // the game copies the list, so it only has to see ours while it builds
    if (mine.empty()) return o_OptionsBuild(task);
    GameEntry e = mine.front();
    e.id = kEntryId; e.condition = 0; e.title = Id(g_entryTitle); e.help = Id(g_entryHelp);
    mine.insert(mine.begin() + std::min<size_t>(7, mine.size()), e);     // after Graphics Settings
    entries.swap(mine);
    o_OptionsBuild(task);
    entries.swap(mine);
}
static void (*o_OptionsRun)(void* list, void* fiber);
static void hkOptionsRun(void* list, void* fiber) {
    o_OptionsRun(list, fiber);
    while (static_cast<void**>(list)[2] == g_list && !Call<bool>(list, 24) && Call<uint32_t>(list, 16) == kEntryId) {
        g_ui.fiber = fiber;
        g_previewWanted.store(true, std::memory_order_release);     // the Title Screen behind the menu
        // The list has to be gone first, as in the game's own flow. Both load their widgets under one key, so a window
        // opened while the list lives gets the list's rows, which have no values. (Destroying it twice is harmless.)
        Call(list, 0, 0);
        WaitFrames(fiber, 1);
        g_ui.window = WindowNew();
        Call(g_ui.window, 16, fiber);
        Run(g_firstPage);
        Call(g_ui.window, 0, 1);
        g_ui.window = nullptr;
        g_previewWanted.store(false, std::memory_order_release);
        WaitFrames(fiber, 1);
        OptionsInit(list);
        Call(list, 32, kEntryId);                           // back on our entry
        o_OptionsRun(list, fiber);
    }
}

static bool Install(const char* title, const char* help, std::function<Page()> first) {
    for (const auto& s : Signatures()) if (s.hits != 1) {
        DebugLog("[MENU] No Options entry: '%s' was not found in this game version", s.key);
        return false;
    }
    auto get = [](auto& f, const char* key) { f = reinterpret_cast<std::remove_reference_t<decltype(f)>>(AddressOf(key)); };
    get(g_input, "input"); get(g_sound, "sound"); get(g_guide, "guide"); get(g_help, "help"); get(g_tables, "tables");
    get(WaitFrames, "fiber_wait"); get(IsDecide, "is_decide"); get(IsCancel, "is_cancel"); get(MoveRows, "move_rows");
    get(TableGet, "table_get"); get(WindowNew, "window_new"); get(DialogNew, "dialog_new"); get(OptionsInit, "options_init");
    get(FighterPickerNew, "fighter_picker_new"); get(CostumePickerNew, "costume_picker_new");
    g_entryTitle = title; g_entryHelp = help; g_firstPage = std::move(first);
    auto hook = [](const char* key, auto* to, auto** original) {
        void* t = reinterpret_cast<void*>(AddressOf(key));
        return MH_CreateHook(t, reinterpret_cast<void*>(to), reinterpret_cast<void**>(original)) == MH_OK && MH_EnableHook(t) == MH_OK;
    };
    const bool ok = hook("text_find", &hkTextFind, &o_TextFind) && hook("page_find", &hkPageFind, &o_PageFind) &&
        hook("options_build", &hkOptionsBuild, &o_OptionsBuild) && hook("options_run", &hkOptionsRun, &o_OptionsRun);
    DebugLog("[MENU] Options entry: %s", ok ? "ready" : "hooks FAILED");
    return ok;
}
}
