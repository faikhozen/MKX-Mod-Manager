# MKX Mod Manager

Runtime character-mod manager for **Mortal Kombat X (MK10)**. Load modded character packs at
runtime without touching the game's original files.

## What it does

MKX stores character assets as `.xxx` packages in the game's `Asset\` folder. This tool swaps in
**modded** versions of those packages on the fly, per character:

- **Hot-swap packs at runtime.** Modded `.xxx` files live in `<game root>\_mods\<pack>\Asset\`.
  A drop-in `xinput9_1_0.dll` proxy redirects the game's file reads to the enabled pack(s). Vanilla
  files are never overwritten.
- **In-game overlay (F9).** Press **F9** to open an ImGui overlay over the game. Toggle packs
  on/off, rebuild the redirect map, and adjust opacity — no alt-tab, no restart.
- **Conflict detection.** Warns when two enabled packs ship the same `.xxx` filename.
- **Desktop GUI.** A standalone Python app for browsing packs, toggling them, and inspecting
  contents.

Two components share one config (`_mods\swap.ini`):

| Component | Path | What it is |
|---|---|---|
| **In-game overlay** | `xinput\` | Drop-in `xinput9_1_0.dll` proxy (C++/MSVC) with an ImGui + DX11 overlay. |
| **Desktop GUI** | `mod_manager\` | Standalone Python (customtkinter) pack manager. |

## Installation

### In-game overlay (`xinput\`)

**Option A — prebuilt (easiest):** grab `xinput9_1_0.dll` from the
[GitHub Releases](https://github.com/faikhozen/MKX-Mod-Manager/releases) page, then go to step 2.

**Option B — build from source:** requires **Visual Studio 2022 Build Tools** (MSVC x64).
Run `xinput\build.bat` → produces `out\xinput9_1_0.dll`.

1. Copy `xinput9_1_0.dll` (from the release, or from `out\`) to `<game root>\Binaries\Retail\xinput9_1_0.dll`.
2. Create `<game root>\_mods\<pack>\Asset\` and drop your modded `.xxx` files in.

### Desktop GUI (`mod_manager\`)

```bat
pip install -r mod_manager\requirements.txt
```

The GUI finds the game via `asset_dir` in a `config.local.json` placed two levels above
`mod_manager\` (i.e. `<repo root>\config.local.json`):

```json
{ "asset_dir": "V:/SteamLibrary/steamapps/common/MK10/Asset" }
```

If the game isn't found, the UI starts in a "game not found" state.

## How to use

### In-game

- Launch the game and press **F9** to open the overlay.
- Tick/untick packs to enable/disable them; the redirect map rebuilds automatically.
- Use the rebuild-map button and opacity slider as needed.
- Log: `<game root>\_mods\swap.log`.

### Desktop GUI

```bat
python mod_manager\app.py
```

- Browse detected packs, toggle them, and view filename conflicts.

---

## Third-party

- [Dear ImGui](https://github.com/ocornut/imgui) — MIT (see `xinput\thirdparty\imgui\LICENSE.txt`)
- [MinHook](https://github.com/Terrie90/MinHook) — see `xinput\thirdparty\minhook\LICENSE.txt`

Only the ImGui core + the Win32/DX11 backends and the MinHook `include`/`src` trees are vendored.

---

## Disclaimer

This project was built with AI assistance — see [AI_DISCLAIMER.md](AI_DISCLAIMER.md).