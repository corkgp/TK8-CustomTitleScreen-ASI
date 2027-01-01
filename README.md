# Tekken 8 Custom Title Screen (ASI)

A standalone, client-side C++ `.asi` mod for **Tekken 8** (loaded via Ultimate ASI Loader) that lets you customize the Title Screen with any playable character, preset costume, personal custom slot, or shared custom slot, complete with Main Menu display syncing, 7 switchable camera angles, per-slot camera and lighting profiles, shareable presets and backups, favorites, weighted randomization, auto-cycling, a real-time Dear ImGui overlay menu, and in-game update checking.

[![Tekken 8 Custom Player Title Showcase](assets/preview.png)](https://www.youtube.com/watch?v=84HrGm_Q4KY)

*▶ Click the preview above or the hyperlink [here to watch the full showcase video on YouTube](https://www.youtube.com/watch?v=84HrGm_Q4KY).*

## Features

All options can be configured live in-game without restarting.

### Title Screen Controls

* **Keep Title Screen Up When Idle:** Prevents the Title Screen from timing out into the opening/intro movie after 30 seconds of inactivity while keeping *Press Any Button* working normally. *(Enabled by default)*

* **Hide Title Screen UI:** Hides the Title Screen logo, *Press Any Button* prompt, copyright, and version text for a clean showcase view.

* **Block Title Screen Inputs:** Blocks game, controller, and mouse inputs on the Title Screen so pressing a button will not accidentally advance to the Main Menu (mod hotkeys remain active).

* **Ignore Inputs When Unfocused:** Prevents keypresses in other applications from triggering *Press Any Button* while Tekken 8 is running in the background. *(Enabled by default)*

### Character, Outfit & Camera Selection

* **Sync with Main Menu Character Display Settings:** Automatically mirrors the character and outfit configured in *Options → Screen Settings → Main Menu Character Display Settings* right on launch (including custom slots, shared slots, and DLC characters). Uncheck to pick an independent Title Screen character and outfit while still transitioning seamlessly into the Main Menu when they match. *(Enabled by default)*

* **Full Roster & Outfit Support:** Dynamically discovers all playable fighters (including DLC) and supports **Preset Costumes (`Default 01`–`04`)**, **Character Custom Slots (`Custom Slot 01`–`10`)**, and **Shared Custom Slots (`Shared Slot 01`–`30`)**. Includes live hover thumbnail previews, smooth fade transitions on outfit swaps, automatic empty-slot filtering, per-character slot memory, search and sorting (*All Alphabetical* or *Base Alpha + DLC Order*, Asc/Desc), and automatic fallback to `Default 01` if a previously saved custom/shared slot is deleted.

* **7 Camera Angles:** Switch smoothly between **Title Screen**, **Menu Favorites**, **Menu Story**, **Menu Offline**, **Menu Online**, **Menu Customization**, and **Menu Replay**, with full character prop and lighting synchronization and seamless easing from custom Camera & Lighting sliders directly into the Main Menu.

* **Smart Controls Lock:** Temporarily locks character and outfit controls while initial save data or a character model swap is loading to prevent unstable transitions; camera angle switching unlocks as soon as the character model is loaded.

### Camera, Lighting & Presets

* **Per-Slot Camera & Lighting Settings:** Saved independently per character, per outfit slot, per camera angle (including automatic separate profiles for multi-variant Title Screen cameras such as Roger Jr.), and per Steam account:
  * **Camera:** Height, Rotation, Distance, Horizontal, and Aperture (`0.0` Vanilla – `22.0`).
  * **Lighting & Scene:** Light Rotation, Light Height, Light Distance, Scene Brightness (`-5.0` – `5.0`), SkyLight Intensity (`0.0` – `150.0`, Vanilla `30.0`), and Smoke Offset (`-300.0` – `300.0`).
  * *Tip:* Right-click any slider to reset it to default, or `Ctrl + Click` to type an exact value.

* **Camera & Lighting Presets:** Copy the active profile to another camera angle, all camera angles, another outfit, or all outfits for the current character.
  * **Presets (`TekkenCustomTitleScreen\Presets\<Character>\<Camera>\`):** Export the active setup with **Export Current** as a human-readable `.txt` file (`<Character>_<Slot>_Cam<NN>.txt`, with `_V1`/`_V2` for multi-variant Cam 00) with an overwrite confirmation prompt. The Import dropdown automatically filters to presets matching the active character and camera angle (outfit slot is not locked), includes a **Show all presets** toggle, and auto-refreshes whenever files change.
  * **Backups (`TekkenCustomTitleScreen\Backups\<YYYY-MM-DD_HH-MM-SS>\`):** Click **Export All** to save every edited Camera & Lighting profile into a timestamped backup snapshot, and select any snapshot with **Restore Backup** (with confirmation prompt) to restore all saved profiles back to their original character, outfit slot, and camera angle.

### Favorites, Randomize & Auto-Cycle

* **Favorites:** Right-click any character or outfit to star it as a Favorite, pinning it to the top of dropdowns and optionally prioritizing it in the randomizer.

* **Randomize:** Roll on launch (**Randomize on Boot**) or on demand (**Roll Random Now**) with **Blacklist / Whitelist** filters for both characters and outfits, category toggles (**Presets**, **Custom**, **Shared**), **Favorites Only** mode, **Favorites Weighting** (`1x`–`5x`), and **Randomize Camera Angle** with per-angle checkboxes. Automatically avoids re-rolling the exact outfit (or camera, when only one outfit is available) currently on screen.

* **Auto-Cycle:** Automatically cycles the Title Screen every `0.5`–`30.0` minutes in **Random**, **Next Outfit**, or **Next Character** mode, pausing cleanly while a model or lighting transition is in progress.

### In-Game Overlay, Notifications & Updates

* **Real-Time ImGui Menu:** Configure all options live via a Dear ImGui overlay that opens in the top-right area by default (so it stays clear of the character's face), remembers its last dragged position, and can optionally open automatically on launch (**Show Overlay Menu on Launch**, enabled by default). Settings are saved automatically per Steam account to `TekkenCustomTitleScreen_<SteamID64>.ini` next to the `.asi` (falling back to `TekkenCustomTitleScreen.ini` if no Steam ID is detected).

* **Customizable Notifications & Shortcuts:** Includes rebindable hotkeys (with individual enable/disable checkboxes and clear buttons for every secondary hotkey), an optional startup confirmation badge that auto-stacks cleanly with other Tekken 8 ASI mods, and a status toast overlay with adjustable duration and corner or custom draggable positioning.

* **Built-In Update Checker:** Checks GitHub Releases on launch (or manually via **Check for Updates** in the **Updates** section), displays a changelog prompt when a newer version is available (reopenable anytime via **View Update**), and installs the updated `.asi` in place with optional `.old` backups (`TekkenCustomTitleScreen_vX.Y.Z.asi.old` and `TekkenCustomTitleScreen_vX.Y.Z.ini.old`) to apply on next game launch.

## Default Controls

* **Open/Close Settings Menu:** `F2` *(always enabled)*

* **Cycle Camera Angle:** `L-Shift + F2`

* **Keep Title Screen Up When Idle:** `L-Ctrl + F2`

* **Hide Title Screen UI:** `L-Ctrl + L-Shift + F2`

* **Roll Random Now:** `L-Alt + L-Shift + F2`

* **Previous / Next Character & Previous / Next Outfit:** *Unbound by default*

*(Shortcuts and the **Show Overlay Menu on Launch** option can be configured during the first-time setup prompt or changed anytime inside the **Menu & Shortcuts** section of the overlay menu.)*

## Installation

1. Download `Ultimate-ASI-Loader-NoPDB_x64.zip` from the [Ultimate ASI Loader Releases](https://github.com/ThirteenAG/Ultimate-ASI-Loader/releases) page, extract `dinput8.dll`, and place it into your Tekken 8 Win64 binaries folder (where `Polaris-Win64-Shipping.exe` is located):

   ```
   <SteamLibrary>\steamapps\common\TEKKEN 8\Polaris\Binaries\Win64
   ```

   *(If `dinput8.dll` is already used by another mod, it can be renamed to `version.dll`, `winmm.dll`, `dsound.dll`, `dxgi.dll`, `d3d12.dll`, or `xinput1_4.dll`.)*

2. Download the latest `TekkenCustomTitleScreen.asi` from the **Releases** page and place it in the same `Win64` folder (or a `scripts` / `plugins` subfolder supported by Ultimate ASI Loader).

3. Launch **Tekken 8**. On first launch, follow the first-time setup prompt (shortcuts and **Show Overlay Menu on Launch**) — if enabled, the overlay menu opens automatically after **Save & Continue** and on future launches, or press your configured menu shortcut (default `F2`) anytime.

## Notes

* **Client-Side Only:** All Title Screen visual changes apply locally on your client only and do not modify your Tekken 8 save files.

* **Default Startup State:** **Sync with Main Menu Character Display Settings**, **Keep Title Screen Up When Idle**, **Ignore Inputs When Unfocused**, and **Show Overlay Menu on Launch** are enabled by default. When you uncheck Sync on a fresh install, the manual Character and Outfit dropdowns automatically pre-fill to match your current Main Menu display character for instant tweaking without an unnecessary reload.

* **Dynamic Roster & Save Resolution:** Playable fighters, preset outfits, thumbnails, and save-slot offsets are resolved dynamically at runtime instead of using hardcoded character lists. *(Major game updates may still require a mod update if internal game structures change.)*

* **Lightweight Troubleshooting Log:** A lightweight `TekkenCustomTitleScreen.log` file is written next to the `.asi` on each launch to help diagnose issues if a game update changes anything (SteamID64 and Windows usernames are omitted from the log).

* **Update Checker Network Requests:** When **Check for Updates on Launch** is enabled (default), Tekken 8 Custom Title Screen makes a single HTTPS GET request via Windows WinHTTP to `api.github.com` on startup to check for newer releases. You can disable automatic checks anytime under **Updates** in the overlay menu.

## Uninstallation

1. Delete `TekkenCustomTitleScreen.asi`, the auto-generated `TekkenCustomTitleScreen_<SteamID64>.ini` (or `TekkenCustomTitleScreen.ini`), `TekkenCustomTitleScreen.log`, and optionally the `TekkenCustomTitleScreen` folder (presets and backups) and any `.old` backup files from your `Win64` (or `scripts` / `plugins`) folder.

2. Only remove `dinput8.dll` (or your renamed ASI loader DLL) if you do not have any other ASI mods installed.

## Building from Source

### Prerequisites

* [**Visual Studio 2022 or newer**](https://visualstudio.microsoft.com/downloads/) with the **Desktop development with C++** workload (`v143` toolset, Windows 10/11 SDK, **C++20** or newer — includes standard Windows SDK import libraries such as `d3d12.lib`, `dxgi.lib`, `shell32.lib`, `winhttp.lib`, `windowscodecs.lib`, and `ole32.lib`, which are linked automatically via `#pragma comment(lib, ...)`)

* [**Dumper-7**](https://github.com/Encryqed/Dumper-7) (to generate your own `CppSDK` headers for Tekken 8)

### Required Third-Party Dependencies

Place the following libraries in your project's include/library paths:

1. [**MinHook**](https://github.com/TsudaKageyu/minhook) — API hooking (`MinHook.h` + `libMinHook.x64.lib` or source files)

2. [**Dear ImGui**](https://github.com/ocornut/imgui) — Overlay UI (`imgui.h`, `imgui*.cpp`, `backends/imgui_impl_win32.*`, `backends/imgui_impl_dx12.*`)

3. **Tekken 8 `CppSDK`** — Generate via Dumper-7 and place at `CppSDK/SDK/` (`Basic.hpp`, `CoreUObject_classes.hpp`, `Engine_classes.hpp`, `Polaris_classes.hpp`, plus `Basic.cpp`, `CoreUObject_functions.cpp`, `Engine_functions.cpp`, and `UMG_functions.cpp`)

### Build Steps

1. Create a new **Dynamic-Link Library (DLL)** project in **Visual Studio 2022 or newer** and add `dllmain.cpp` along with the required dependency source files (ImGui `.cpp` files and the 4 `CppSDK/SDK/` `.cpp` files listed above).

2. Add the include and library paths for `MinHook`, `Dear ImGui` (including its `backends/` folder so `imgui_impl_win32.h` and `imgui_impl_dx12.h` resolve directly), and `CppSDK` in **Project Properties -> C/C++ -> General -> Additional Include Directories** and **Linker -> General -> Additional Library Directories** (and link `libMinHook.x64.lib` under **Linker -> Input -> Additional Dependencies**).

3. Under **C/C++ -> Language**, set **C++ Language Standard** to **ISO C++20 Standard (`/std:c++20`)** (or newer), and add `/bigobj` under **C/C++ -> Command Line -> Additional Options**.

4. Set the build configuration to **Release** and platform to **x64**.

5. Under **Configuration Properties -> General**, verify **Configuration Type** is **Dynamic Library (.dll)** and set **Target Extension** to `.asi`.

6. Press `Ctrl + Shift + B` to build `TekkenCustomTitleScreen.asi`.

## Other Tekken 8 ASI Mods

* [**Tekken 8 Custom Player Title (ASI)**](https://github.com/corkgp/TK8-CustomTitle-ASI) — Customize P1 and P2 player titles in real time with up to 32 saved presets.
* [**Tekken 8 HUD Disabler (ASI)**](https://github.com/corkgp/TK8-HudDisabler-ASI) — Hide Battle HUD, Loading Screen, Character Select, and Post-Match UI elements in real time.
* [**Tekken 8 Tranquility (ASI)**](https://github.com/corkgp/TK8-Tranquility-ASI) — Hide player names, ranks, title plates, Tekken Prowess, win streaks, and post-match rank UI.
* [**Tekken 8 Welcome Announcer (ASI)**](https://github.com/corkgp/TK8-WelcomeAnnouncer-ASI) — Restores and plays Tekken 8's unused Character Select welcome announcer voice lines automatically.

## Credits

* [**corkgp**](https://corkgp.carrd.co/) — Standalone C++ ASI mod, Title Screen character/save-slot/lighting integration, and ImGui menu *(built with AI assistance and tested in-game)*
* **Julle** ([Tekken Outfits](https://tekken.fit/)) — Big thank you for helping out with pre-release testing and reporting issues that would have otherwise been missed
