# mk10_swap - xinput9_1_0.dll hot-swap proxy (MK10 character mod switching)

Goal: run MK10 with multiple character mods available and switch them at runtime
via a hotkey, without overwriting any original game files.

## Design (implemented in `dinput8_proxy.cpp`, built with MSVC x64)
- Drop-in `xinput9_1_0.dll` proxy in `Binaries\Retail\` (loads real `System32\xinput9_1_0.dll`; renamed from `dinput8.dll` host on 2026-12-27 — game imports both, xinput needs only 3 pass-through exports).
- Config: `<root>\_mods\swap.ini`. Layout: `<root>\_mods\<pack>\Asset\<FILE>.xxx`.
- MinHook inline-hooks kernel32 `CreateFileW` **and** `CreateFileA` process-wide.
  Any read-open of `<FILE>.xxx` whose (case-insensitive) filename is in the redirect map
  is redirected to the enabled pack's `Asset\<FILE>.xxx`. Write-opens pass through.
  Vanilla files in `Asset\` are NEVER overwritten.
- `F9` opens/closes an interactive ImGui+DX11 **in-game overlay** (see "Overlay architecture"
  below). Menu: redirect ON/OFF checkbox, per-pack enable/disable checkboxes (toggling
  rebuilds the map), "Rebuild map" button, hit counts.
- Redirect auto-activates at startup (`Immediate=1` default) but only **after the integrity
  sweep**: with `WaitForRender=1` (default) it waits for the game's first D3D11 `Present`
  (proof it is past the hash gate) plus `PresentSettleMs`, then turns on. `Immediate=0` leaves
  it off until toggled in the menu; `WaitForRender=0` reverts to activating right after
  `StartupDelayMs`. Class/title window filters are parsed but no longer used for targeting.
  Log: `<root>\_mods\swap.log`.

## Overlay architecture (Present-hook, 2026-12-21 21:43 build)
The overlay is a **true in-game overlay** that draws over the game with the game's own
D3D11 device/context — no separate topmost window. Capture chain (order-independent):
1. Inline-hook `D3D11CreateDevice` (`MH_CreateHookApiEx` on `d3d11.dll`) → store device +
   immediate context.
2. `device->QueryInterface(IID_PPV_ARGS(&pGIObject))` → **walk the `GetParent` chain upward**
   (`GetFactoryFromDevice`): at each level try `GetParent(IID_IDXGIFactory)`; if that returns
   `E_NOINTERFACE` (the parent isn't the factory), step up via `GetParent(IID_IDXGIObject)`.
   Chain is device → DXGI device → adapter → factory. Fallback: the `D3D11CreateDevice`
   `pAdapter` argument's parent is the factory. Then vtable-detour `IDXGIFactory::CreateSwapChain`
   (**slot 10**) AND, if the factory is an `IDXGIFactory2`, `CreateSwapChainForHwnd` (slot
   computed from the member-pointer offset). Retried on every `D3D11CreateDevice` call until
   `CreateSwapChain` is hooked.
   **Why the walk (2026-12-21 22:07):** a single `GetParent(IID_IDXGIFactory)` on the device
   returned `0x80004002` (E_NOINTERFACE) — the D3D11 device's parent is not the factory
   directly, so the chain must be walked.
3. In the `CreateSwapChain` detour, capture the `IDXGISwapChain`, then vtable-detour its
   `Present` (**slot 8**) via `MH_CreateHook`/`MH_EnableHook` on `*(void***)swapchain`.
4. Each `Present` polls F9 (edge toggle); when visible it binds the back-buffer RTV, draws
   ImGui, restores the prior render targets, then chains to the original `Present`.

Confirmed vtable indices (SDK `10.0.22621.0\shared\dxgi.h`): `IDXGISwapChain::Present = 8`,
`GetBuffer = 9`; `IDXGIFactory::CreateSwapChain = 10` (**NOT 6** — slot 6 is `GetParent`);
`IDXGIObject::GetParent = 6`.

**Root cause of the previously blank menu**: `ImGui_ImplDX11_SetupRenderState` sets the
viewport but never binds a render target. The old code called `ClearRenderTargetView` +
`RenderDrawData` without `OMSetRenderTargets`, so ImGui drew into whatever target the game
left bound (nothing visible). FIX: in `DrawUI()` do `OMGetRenderTargets` → `OMSetRenderTargets
(1,&g_rtv,NULL)` → `RenderDrawData` → restore/Release. `io.DisplaySize` comes from the
back-buffer desc via `GetBuffer(0,...)`; `ImGui_ImplWin32_Init(GetForegroundWindow())` — no
real HWND needed; the old window/message-pump (`UIThread`, `OverlayWndProc`, `InitOverlay`)
was removed. `InstallD3D11Hook()` is called from `InitThread` (where `InstallCreateFileHooks`
runs).

**F9-did-nothing fix (2026-12-21 22:0x build)**: log showed `D3D11 device captured` then
nothing — the factory hook was never installed. Two bugs: (1) `CreateSwapChain` was detoured
at vtable slot **6** (which is `GetParent`), correct slot is **10**; (2) the factory hook was
attempted only once (guarded by `!g_device`), so a probe device / transient `GetParent` failure
was never retried. Also added `CreateSwapChainForHwnd` hook + per-step HRESULT logging
(`QueryInterface(IDXGIObject) failed`, `GetParent(factory) failed`, `factory ... hook
installed @ slot N`) so the next test pinpoints any remaining break.

**Mouse input fix (2026-12-21 22:26 build)**: menu draws and hover-highlight works, but no
cursor is visible and clicks don't register. Root cause: this is a Present-only overlay with
**no window-message hook**, so `ImGui_ImplWin32_WndProcHandler` is never called and mouse
*button* events (`io.AddMouseButtonEvent`) never reach ImGui. Mouse *position* still arrives
via the Win32 backend's `GetCursorPos`+`ScreenToClient` fallback inside
`ImGui_ImplWin32_NewFrame` (that's why hover works). FIX: (1) in `DrawUI()` poll
`GetAsyncKeyState(VK_LBUTTON/RBUTTON/MBUTTON)` each frame and feed buttons via
`io.AddMouseButtonEvent` (robust for RawInput games — reads physical state, not the message
queue); (2) set `io.MouseDrawCursor = true` in `EnsureImGui()` so ImGui draws its own cursor
(the game hides the OS cursor); (3) removed the redundant `ImGui_ImplWin32_NewFrame()` in
`hooked_Present` (DrawUI already calls both backends in the right order).

**Menu UI (2026-12-21, revised build)**: window title is **"MKX Mod Manager"** (renamed from "MKX Skin Mod Manager" 2026-12-22). The native
title bar carries the chrome: passing `&g_menuOpen` as `p_open` to `Begin` makes ImGui 1.93.2 draw a
**native X close button** at the top-right (clicking sets `g_menuOpen=false`; after `End` we set
`g_uiVisible=0` and reset `g_menuOpen=true` so the X reappears on the next F9). The author/version
credit **"by Fai Khozen  v0.67"** lives in the window title string (`MOD_TITLE` define, line 46) —
ImGui renders widgets in the content area only and never draws into the title bar, so a `TextDisabled`
"credit" widget cannot appear there (the old approach positioned it in the content flow, invisible).
The title is the one always-visible spot. An **opacity slider** (default 0.7, range 0.20–1.00) is applied with
`PushStyleVar(ImGuiStyleVar_Alpha, g_windowOpacity)` before `Begin` / `PopStyleVar` after `End`
(global so it persists across frames and F9 toggles). The pack list is a
`BeginChild("##packlist", …, ImGuiChildFlags_Borders)` region that **shrinks to fit and is capped
at 65% of the window height**, so the scrollbar appears only once the packs exceed that budget —
the fitted height adds the child's `WindowPadding*2 + ChildBorderSize*2` inset (a bordered child
keeps that padding; omitting it made the content never quite fit and forced a permanent scrollbar).
Removed `ImGuiWindowFlags_NoResize`; `SetNextWindowPos`/`SetNextWindowSize` use `ImGuiCond_Once` so
the window is freely **movable/resizable** and placement persists across F9 show/hide. ImGui here is
**1.93.2 WIP** (new `ImGuiChildFlags` `BeginChild` signature).

**Next step**: launch MK10, press F9 once (each press toggles), confirm the ImGui panel
appears over the game. If blank, read `swap.log`: expect `factory CreateSwapChain hook
installed @ slot 10` (and/or `...CreateSwapChainForHwnd...`), then `swapchain captured`,
`Present hook installed @ slot 8`, `RTV created WxH`. If `GetParent(factory) failed` or
`QueryInterface... failed` appears, the device walk is the problem; if the factory hook
installs but no `swapchain captured`, the game creates the swapchain some other way. If
exclusive fullscreen, switch the game to borderless/windowed.
- Screenshot from test 1 shows the modded Mileena with a broken face (teeth showing
  through skin) - mod CONTENT issue (MK9->MK10 port), separate from the proxy/menu work.
- Pack re-aligned: `_mods\MK9Mileena\Asset\CHAR_Mileena_M.xxx` (pack sha 88EF4317...; single-file mod, same as `dist\mk9_mileena_m\`). The per-pack `vanilla\` copy was later removed as redundant.
- Live `Asset\CHAR_Mileena_M.xxx` RESTORED to vanilla (the old installer had overwritten it
  with the mod; the redirect design requires Asset\ to stay vanilla for the integrity sweep).
- Old packs (BryanFury/HumanSmoke/Yoshimitsu) and their backups are gone; `_mods` was emptied.
- `original_backup_files` (120 vanilla files) MOVED to game root `MK10\original_backup_files`
  (was `~mods\original_backup_files`). This is the vanilla source for packs.
- `~mods\` folder DELETED: `_MK9Mileena_Mod_Backup\` was a duplicate of the MOD (sha 88EF4317..., identical to `_mods\MK9Mileena\Asset\`), and `test.log` was obsolete. The MOD lives only under `_mods\`.

## Config (`_mods\swap.ini`, live - template kept in `mk10_swap\swap.ini`)
- **Mod Manager GUI (2026-12-22)**: standalone desktop app in `mk10_swap\mod_manager\` built with
  customtkinter 6.0 (Python 3.13). Scans `_mods\` for pack directories, reads/writes `swap.ini`
  `[Pack_<name>] Enabled=` for toggle state, detects `.xxx` filename conflicts across enabled packs.
  3-zone layout: header (title + game path pill + settings gear), body (65% card list / 35% inspector
  drawer), bottom (status bar + collapsible log). Run: `python mk10_swap\mod_manager\app.py`.
  Files: `app.py` (599 lines), `scanner.py` (141), `theme.py` (58), `requirements.txt`.
  Deps: `pip install customtkinter`. Game root derived from `config.local.json` `asset_dir` parent.
Enabled=1, StartupDelayMs=500, MinVisibleMs=2000,
WindowClassContains=SplashScreenClass, WindowTitleContains=MK10, Hotkey=0x78 (F9),
WaitForRender=1, PresentSettleMs=1500, `[Pack_MK9Mileena] Enabled=1`.

## Notes
- Redirect is never overwrite: `Asset\` stays vanilla; game reads are redirected on the fly.
- `migrate_mods.ps1` re-creates the MK9Mileena `Asset\` layout from the backup and restores vanilla to `Asset\` (no per-pack `vanilla\` copy).
- `~mods\test.log` (old overwrite-based window test) was deleted along with the `~mods\` folder.
- Per-pack `vanilla\` copy REMOVED as redundant: the game-root `Asset\` is the live vanilla and `original_backup_files\` the global backup, so `_mods\<pack>\` keeps only its `Asset\` subfolder. The proxy only ever reads the pack's `Asset\` (ScanPacks/BuildRedirectMap), never `vanilla\`. `verify_backups.py` updated to match (cross-checks the pack `Asset\` only; backup path fixed to game-root `original_backup_files`).
- **Layout rename (2026-12-21)**: pack subfolder renamed `modded\` → `Asset\` so each pack mirrors the game's own `Asset\` naming (`_mods\<pack>\Asset\<FILE>.xxx`). Updated `dinput8_proxy.cpp` (ScanPacks/BuildRedirectMap path + log/UI strings), rebuilt + redeployed `dinput8.dll`, renamed the live `_mods\MK9Mileena\modded` → `Asset`, and updated `migrate_mods.ps1` + this doc.
- **Redirect-after-integrity (2026-12-21)**: the Bryan Fury mod tripped the startup integrity check because the redirect served modded bytes during the `Asset\*.xxx` hash sweep. `WorkerThread` no longer flips `g_redirectActive` on a blind `StartupDelayMs` timer; it now waits for the game's first D3D11 `Present` (`g_presentSeen`, set in `hooked_Present`) plus `PresentSettleMs` (default 1500 ms) before activating, so the sweep reads vanilla. New ini keys `WaitForRender` (default 1) / `PresentSettleMs`. F9 manual toggle unchanged.
- **Hit-count box (2026-12-22)**: "Redirect hits" now renders in its own bordered child container (`##hitlist` in `DrawUI`), sized to fit at most 4 text rows (`GetTextLineHeightWithSpacing` × 4 + child padding); more entries than that show a scrollbar inside the box. Rebuilt via `build.bat` + redeployed to `Binaries\Retail\dinput8.dll`.
- **Conflict errors in hit box (2026-12-22)**: `BuildRedirectMap` now records duplicate `.xxx` files into `g_conflicts` (guarded by `g_mapCS`) instead of only logging: message names the winning pack and instructs "disable it first, then enable '<other pack>'" (e.g. MK9Mileena blocks MK9Mileena_alt). `DrawUI` section is now "Redirect hits / errors" — conflict rows render first in red (`TextColored`), then hit counts; the 4-row cap + scrollbar counts combined rows. Conflicts refresh live on pack toggle / "Rebuild map". Rebuilt + redeployed.
- **Block conflicting enable (2026-12-22)**: checking a pack that clashes with an already-enabled pack is now BLOCKED — `CheckPackConflicts()` runs on toggle-on; if it clashes, the checkbox is reverted (`pk.enabled=false`), no rebuild is triggered, and the message is stored in a persistent `g_rejected` list (deduped) shown in the hit box. `g_rejected` clears on the next genuine toggle. Rebuilt + redeployed.
- **First-wins + session persistence (2026-12-22)**: split pack state into *intent* (`enabled`, persisted) vs *effective* (`enabled && !blocked`). New `Pack::blocked` flag + `ResolveConflicts()`: at startup (and after every toggle / "Rebuild map") packs are walked alphabetically and only the FIRST of each clashing group stays active — later ones are flagged `blocked` (drawn unchecked) with a red CONFLICT note. `BuildRedirectMap`/`CheckPackConflicts` now skip `blocked` packs. Session setup persists via `_mods\packstate.ini` (`LoadPackState`/`SavePackState`, written on every toggle; takes priority over `swap.ini` `[Pack_X] Enabled`). Checkbox binds to a temp `eff` so blocked packs render unchecked. Rebuilt via `build.bat` + redeployed to `Binaries\Retail\dinput8.dll` (952832 bytes).
- **Blocked pack stays unchecked (2026-12-22)**: `ResolveConflicts()` now also clears `enabled=false` on a blocked pack (not just `blocked=true`), so disabling the winner no longer auto-checks the loser — the user re-enables it manually. Rebuilt + redeployed (952832 bytes).
- **Host renamed to xinput9_1_0.dll (2026-12-27)**: proxy now hosts on `xinput9_1_0.dll` instead of `dinput8.dll` (game imports both; xinput has only 3 exports — `XInputGetState`/`XInputGetCapabilities`/`XInputSetState` — all pure pass-through to real `System32\xinput9_1_0.dll`, so controller input is untouched; app-dir shadowing only affects that exact name, `xinput1_3/1_4` unaffected). Changes: `dinput8_proxy.cpp` (forwarders + DllMain load target + log line), `build.bat` (`/Fe out\xinput9_1_0.dll` + 3 `/EXPORT:` entries). Rebuilt (953344 bytes), deployed to `Binaries\Retail\xinput9_1_0.dll`; old `dinput8.dll` renamed to `dinput8.dll.bak` there. Verified exports via dumpbin (3 names). No `xinput*.dll` existed in the game folder beforehand.

## F9 crash with MKXHook loaded — root cause + coexistence fix (2026-12-27 09:32 build)
**Symptom**: with MKXHook installed, pressing F9 crashes the game ~2 frames after the overlay shows. Without MKXHook, F9 works perfectly.

**Evidence** (swap.log + binary inspection):
- `dinput8.dll` (236 KB, 2021) = **ultimate-asi-loader** (loads `MKXHook.asi`, forwards DirectInput exports). `MKXHook.asi` (538 KB, ermaccer's MKXHook) hooks **`D3D11CreateDeviceAndSwapChain`** and runs its **own ImGui+DX11 menu** (F1, console, 60fps patch). MKXHook files were copied to Retail at 09:20:29 — the 09:15 session (no MKXHook) worked (RTV 1600x900, 2160 frames); the 09:20 session (MKXHook present) crashed (RTV **100x100**, log ends after draw#2).
- **Timeline proof**: working session captured the swapchain **11 s** after device creation (the game's real 1600x900 one); crash session captured one only **0.9 s** after device = **MKXHook's ~100x100 probe swapchain**. We hooked Present on the probe and built an RTV from its foreign buffer.
- **ImGui context steal**: our `ImGui::CreateContext()` makes OUR context the process-wide current one (GImGui). MKXHook's ImGui calls then run against our context with its backend data → crash. The draw log's `disp=1600x900` (vs our 100x100 RTV) showed MKXHook's context IO being read — concurrent context contention.

**Fixes in `dinput8_proxy.cpp`** (rebuilt 957440 bytes, deployed):
1. `HookSwapChainPresent`: sanity-check `GetDesc().BufferDesc` — reject swapchains < 320x180 (MKXHook's probe), log the size, keep waiting for the game's real swapchain via slot 10.
2. `EnsureRTV`: never build an RTV from a buffer < 320x180 (logged once); overlay stays hidden until a sane back-buffer appears.
3. `EnsureImGui`: save any pre-existing (foreign) ImGui context before `CreateContext()`; `hooked_Present` restores it after every frame (`SetCurrentContext(g_foreignCtx)`) so MKXHook keeps seeing its own context. `ShutdownOverlay` makes our context current before backend shutdown.
4. `SafeDrawUI`/`HandleDrawUIException`: SEH `__try/__except` wrapper (DrawUI marked `__declspec(noinline)`) — an AV inside ImGui/D3D11 disables the overlay + logs the exception code instead of killing the game.
5. `hooked_Present`: `GetDeviceRemovedReason()` check before drawing — hide overlay if the device is gone.
6. Removed the dead `CreateSwapChainForHwnd` detour (its MSVC member-pointer "slot" math was garbage — always skipped; this game uses `CreateSwapChain` slot 10).

**Test**: launch MK10 with MKXHook + proxy, press F9. Expected log: `swapchain 100x100 too small - skipped (foreign probe?)` (MKXHook's probe), then `swapchain captured 1600x900` + `Present hook installed @ slot 8` (~11 s in), `foreign ImGui context detected (MKXHook?)`, `RTV created 1600x900`, `overlay shown`, `draw#1..` — no crash. If an exception still occurs: `DrawUI exception 0x...` in the log identifies the faulting path without killing the game. MKXHook's own F1 menu should also keep working (context restored each frame).