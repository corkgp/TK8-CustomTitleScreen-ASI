# Tekken 8 Custom Title Screen (ASI)

A standalone, client-side C++ `.asi` mod for **Tekken 8** (loaded via Ultimate ASI Loader) that lets you customize the Title Screen with any playable character, preset costume, personal custom slot, or shared custom slot, complete with Main Menu display syncing, 7 switchable camera angles, per-slot camera and lighting profiles, shareable presets and backups, favorites, weighted randomization, auto-cycling, and in-game update checking.

This fork has no overlay. Every setting is in the game's own menus, under **Options → Custom Title Screen**, and uses the game's own character and costume pickers, dialogs, controller input and sounds.

[![Tekken 8 Custom Player Title Showcase](assets/preview.png)](https://www.youtube.com/watch?v=84HrGm_Q4KY)

*▶ Click the preview above or the hyperlink [here to watch the full showcase video on YouTube](https://www.youtube.com/watch?v=84HrGm_Q4KY).*

## Features

All options are in **Options → Custom Title Screen** and work without restarting. While those pages are open from the main menu, the Title Screen character, camera and lighting show behind them, so you see each change as you make it. On **Camera & Lighting** the rest of the menu fades out while a value changes.

### Title Screen Controls

* **Keep Title Screen Up When Idle:** Prevents the Title Screen from timing out into the opening/intro movie after 30 seconds of inactivity while keeping *Press Any Button* working normally. *(Enabled by default)*

* **Hide Title Screen UI:** Hides the Title Screen logo, *Press Any Button* prompt, copyright, and version text for a clean showcase view.

* **Block Title Screen Inputs:** Blocks game, controller, and mouse inputs on the Title Screen so pressing a button will not accidentally advance to the Main Menu (shortcuts remain active). Press `F2` on the Title Screen to turn this off again.

* **Ignore Inputs When Unfocused:** Prevents keypresses in other applications from triggering *Press Any Button* while Tekken 8 is running in the background. *(Enabled by default)*

### Character, Outfit & Camera Selection

* **Sync with Main Menu Character Display Settings:** Automatically mirrors the character and outfit configured in *Options → Screen Settings → Main Menu Character Display Settings* right on launch (including custom slots, shared slots, and DLC characters). Set **Character Source** to *Custom* to pick an independent Title Screen character and outfit while still transitioning seamlessly into the Main Menu when they match. *(Enabled by default)*

* **Full Roster & Outfit Support:** Dynamically discovers all playable fighters (including DLC) and supports **Preset Costumes (`Default 01`–`04`)**, **Character Custom Slots (`Custom Slot 01`–`10`)**, and **Shared Custom Slots (`Shared Slot 01`–`30`)**. Characters and costumes are chosen in the game's own pickers. Includes smooth fade transitions on outfit swaps, automatic empty-slot filtering, per-character slot memory, and automatic fallback to `Default 01` if a previously saved custom/shared slot is deleted.

* **7 Camera Angles:** Switch smoothly between **Title Screen**, **Menu Favorites**, **Menu Story**, **Menu Offline**, **Menu Online**, **Menu Customization**, and **Menu Replay**, with full character prop and lighting synchronization and seamless easing from custom Camera & Lighting sliders directly into the Main Menu.

* **Smart Controls Lock:** Temporarily locks character and outfit controls while initial save data or a character model swap is loading to prevent unstable transitions; camera angle switching unlocks as soon as the character model is loaded.

### Camera, Lighting & Presets

* **Per-Slot Camera & Lighting Settings:** Saved independently per character, per outfit slot, per camera angle (including automatic separate profiles for multi-variant Title Screen cameras such as Roger Jr.), and per Steam account:
  * **Camera:** Height, Side, Distance, Rotation, and Aperture (`0.0` Vanilla – `22.0`).
  * **Lighting & Scene:** Light Height, Light Distance, Light Rotation, Scene Brightness (`-5.0` – `5.0`), Ambient Light (`0.0` – `150.0`, Vanilla `30.0`), and Smoke Height (`-300.0` – `300.0`).

* **Camera & Lighting Presets:** Copy the active profile to another camera angle, all camera angles, another outfit, or all outfits for the current character.
  * **Presets (`TekkenCustomTitleScreen\Presets\<Character>\<Camera>\`):** Export the active setup with **Export Preset** as a human-readable `.txt` file (`<Character>_<Slot>_Cam<NN>.txt`, with `_V1`/`_V2` for multi-variant Cam 00) with an overwrite confirmation prompt. **Import Preset** automatically filters to presets matching the active character and camera angle (outfit slot is not locked), **Preset Files Shown** switches to all files, and auto-refreshes whenever files change.
  * **Backups (`TekkenCustomTitleScreen\Backups\<YYYY-MM-DD_HH-MM-SS>\`):** **Create Backup** saves every edited Camera & Lighting profile into a timestamped backup snapshot, and **Restore Backup** (with confirmation) restores all saved profiles back to their original character, outfit slot, and camera angle.

### Favorites, Randomize & Auto-Cycle

* **Favorites:** Mark the current character or costume as a favorite, or add any from the **Favorites** page, and optionally prioritize them in the randomizer.

* **Randomize:** Roll on launch (**Randomize on Boot**) or on demand (**Roll Random Now**) with **Blacklist / Whitelist** filters for both characters and outfits, category toggles (**Presets**, **Custom**, **Shared**), **Favorites Only** mode, **Favorites Weighting** (`1x`–`5x`), and **Randomize Camera Angle** with per-angle checkboxes. Automatically avoids re-rolling the exact outfit (or camera, when only one outfit is available) currently on screen.

* **Auto-Cycle:** Automatically cycles the Title Screen every `0.5`–`30.0` minutes in **Random**, **Next Outfit**, or **Next Character** mode, pausing cleanly while a model or lighting transition is in progress.

### Settings & Updates

* **Saved automatically** per Steam account to `TekkenCustomTitleScreen_<SteamID64>.ini` next to the `.asi` (falling back to `TekkenCustomTitleScreen.ini` if no Steam ID is detected).

* **Shortcuts:** Every shortcut can be reassigned, cleared or turned off on the **Shortcuts** page.

* **Built-In Update Checker:** Checks GitHub Releases on launch (or manually with **Check for Updates** on the **Updates** page), and installs the updated `.asi` in place with **Install Update**, with optional `.old` backups (`TekkenCustomTitleScreen_vX.Y.Z.asi.old` and `TekkenCustomTitleScreen_vX.Y.Z.ini.old`) to apply on next game launch.

## Default Controls

* **Cycle Camera Angle:** `L-Shift + F2`

* **Keep Title Screen Up When Idle:** `L-Ctrl + F2`

* **Hide Title Screen UI:** `L-Ctrl + L-Shift + F2`

* **Roll Random Now:** `L-Alt + L-Shift + F2`

* **Previous / Next Character & Previous / Next Outfit:** *Unbound by default*

*(Reassign them in **Options → Custom Title Screen → Shortcuts**.)*

## Installation

1. Download `Ultimate-ASI-Loader-NoPDB_x64.zip` from the [Ultimate ASI Loader Releases](https://github.com/ThirteenAG/Ultimate-ASI-Loader/releases) page, extract `dinput8.dll`, and place it into your Tekken 8 Win64 binaries folder (where `Polaris-Win64-Shipping.exe` is located):

   ```
   <SteamLibrary>\steamapps\common\TEKKEN 8\Polaris\Binaries\Win64
   ```

   *(If `dinput8.dll` is already used by another mod, it can be renamed to `version.dll`, `winmm.dll`, `dsound.dll`, `dxgi.dll`, `d3d12.dll`, or `xinput1_4.dll`.)*

2. Download the latest `TekkenCustomTitleScreen.asi` from the **Releases** page and place it in the same `Win64` folder (or a `scripts` / `plugins` subfolder supported by Ultimate ASI Loader).

3. Launch **Tekken 8** and open **Options → Custom Title Screen**.

## Notes

* **Client-Side Only:** All Title Screen visual changes apply locally on your client only and do not modify your Tekken 8 save files.

* **Default Startup State:** **Sync with Main Menu Character Display Settings**, **Keep Title Screen Up When Idle**, and **Ignore Inputs When Unfocused** are enabled by default. When you turn Sync off on a fresh install, Character and Costume start out as your current Main Menu display character.

* **Dynamic Roster & Save Resolution:** Playable fighters, preset outfits, thumbnails, and save-slot offsets are resolved dynamically at runtime instead of using hardcoded character lists. The game's menu code is found by signature, never by address, so the mod normally keeps working after game updates. If a signature no longer matches, the Options entry is left out and the log names it.

* **Lightweight Troubleshooting Log:** A lightweight `TekkenCustomTitleScreen.log` file is written next to the `.asi` on each launch to help diagnose issues if a game update changes anything (SteamID64 and Windows usernames are omitted from the log).

* **Update Checker Network Requests:** When **Check for Updates on Launch** is enabled (default), Tekken 8 Custom Title Screen makes a single HTTPS GET request via Windows WinHTTP to `api.github.com` on startup to check for newer releases. You can disable automatic checks anytime on the **Updates** page.

## Uninstallation

1. Delete `TekkenCustomTitleScreen.asi`, the auto-generated `TekkenCustomTitleScreen_<SteamID64>.ini` (or `TekkenCustomTitleScreen.ini`), `TekkenCustomTitleScreen.log`, and optionally the `TekkenCustomTitleScreen` folder (presets and backups) and any `.old` backup files from your `Win64` (or `scripts` / `plugins`) folder.

2. Only remove `dinput8.dll` (or your renamed ASI loader DLL) if you do not have any other ASI mods installed.

## Building from Source

You only need [**Visual Studio 2022 or newer**](https://visualstudio.microsoft.com/downloads/) with the **Desktop development with C++** workload. [MinHook](https://github.com/TsudaKageyu/minhook) is included, and no generated SDK is needed.

* `build.bat` builds `build\TekkenCustomTitleScreen.asi`.
* `tests\check.bat` builds `build\check.exe`. Run it alone to test the menu pages, or with the path of `Polaris-Win64-Shipping.exe` after a game update to check every signature.

## Other Tekken 8 ASI Mods

* [**Tekken 8 Custom Player Title (ASI)**](https://github.com/corkgp/TK8-CustomTitle-ASI) — Customize P1 and P2 player titles in real time with up to 32 saved presets.
* [**Tekken 8 HUD Disabler (ASI)**](https://github.com/corkgp/TK8-HudDisabler-ASI) — Hide Battle HUD, Loading Screen, Character Select, and Post-Match UI elements in real time.
* [**Tekken 8 Tranquility (ASI)**](https://github.com/corkgp/TK8-Tranquility-ASI) — Hide player names, ranks, title plates, Tekken Prowess, win streaks, and post-match rank UI.
* [**Tekken 8 Welcome Announcer (ASI)**](https://github.com/corkgp/TK8-WelcomeAnnouncer-ASI) — Restores and plays Tekken 8's unused Character Select welcome announcer voice lines automatically.

## Credits

* [**corkgp**](https://corkgp.carrd.co/) — Standalone C++ ASI mod, Title Screen character/save-slot/lighting integration *(built with AI assistance and tested in-game)*
* **Julle** ([Tekken Outfits](https://tekken.fit/)) — Big thank you for helping out with pre-release testing and reporting issues that would have otherwise been missed
