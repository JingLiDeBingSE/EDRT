# Handover: EDRT Motion Blur

Date: 2026-12-08 (second handover, following the first handover)
For: whoever picks this up in a new session
Repository: `C:\Users\Administrator\Documents\Deepseek Harness\ED\edrt`, branch `master`, HEAD `c17d8de`

## Status in one sentence

Task 1-6 are complete and accepted in-game; for Task 7 and 8 the code is fully written, the build passes, all 33 unit tests are green, and the debug chain is wired up (depth can be fetched, the pass draws every frame, the PGUP toggle, hot reading of `edrt.cfg`, and HLSL hot reload have all been tested and work). **The only thing that has not passed is "velocity is always 0"**: the debug view is neutral gray across the whole screen and does not change when turning the view. The last version changed the main camera selection to "pick by scene draw count" (EDAA's approach); it is deployed but **not yet verified in-game**.

In one sentence: **the next step is to restart the game and look at the `EDRT: camera pick draws=...` line**.

## How to start a new session

Read in this order:

1. [Handover](HANDOVER.md) (this document)
2. [Implementation plan](superpowers/plans/2026-12-08-ed-motion-blur.md) - step-by-step instructions for the 11 tasks (the original text for Task 7/8 is still valid, but the camera and depth implementation has been overturned by the facts below; this document takes precedence)
3. [Design document](superpowers/specs/2026-12-08-ed-motion-blur-design.md) - specification and acceptance criteria
4. Ledger `.superpowers/sdd/2026-12-08-ed-motion-blur/progress.md` - decisions and costs for each task

Run the baseline once to confirm the environment is intact:

```powershell
cd 'C:\Users\Administrator\Documents\Deepseek Harness\ED\edrt'
.\run-tests.cmd
```

Expected: `33 cases, 0 failed checks` and `100% tests passed`.

Execution mode: `executing-plans` skill, Native (work through the tasks one at a time in this session).

## Current progress

| Task | Content | Status | Commit |
|---|---|---|---|
| 1 | CMake/Ninja/MSVC skeleton + 3Dmigoto shader hash | Done | `3576918` |
| 2 | Camera matrix decoding | Done | `b88d89f` |
| 3 | floral box filter parameters | Done | `108c75e` |
| 4 | Depth -> view-space position -> pixel velocity | Done | `9b5dd9b` |
| 5 | Scene target identification predicate | Done | `a15ed95` |
| 6 | add-on integration and logging | Done (accepted in-game) | `1490867` |
| 7 | Runtime discovery of scene depth/scene color | Code done, identification verified | `def0fb0` |
| 8 | Velocity pass + debug visualization + HLSL hot reload | Code done, **velocity still 0** | `c17d8de` |
| 9 | Self-ship mask (stencil bit 0x80) | To do | - |
| 10 | floral blur pass | To do | - |
| 11 | Settings panel and GPU timing | To do (PGUP + cfg largely done ahead of time) | - |

## Current blocker (most important, read this first)

**Symptom**: the debug view is `0.5` gray across the whole screen; turning the view, using the free camera, or dragging the mouse changes nothing.

**Ruled out**:

- Depth cannot be fetched - resolved, see the "Depth SRV" section below
- The pass is not drawing - it is drawing: `velocity pass running` + `pass heartbeat` are output every frame, and PGUP switches the debug view on and off
- `uv_prev - uv` is computed at the wrong place - the folded call `velocity_matrix(previous.view_proj, current.rotation, delta)` is correct
- Drawing `(uv_prev - uv) * 128` directly via hot reload is **still uniform gray** when dragging the view -> `uv_prev` and `uv` are equal -> **the previous-frame and current-frame matrices fed to the shader are the same every frame**

**Inference**: the supposed main camera previously selected by "smallest near + matching aspect ratio" is actually some **static fullscreen view** of ED (near 0.025 and aspect 1.7778 are exactly the same as the main camera, so neither filter caught it). The EDAA documentation states explicitly that several views in one frame write the same group of cb1 registers, and **only the draw count to the scene can select the main camera**.

**Implemented, not verified** (`c17d8de`):

1. `frame_tracking` listens to `addon_event::draw` / `draw_indexed`; only when `scene_target_bound()` is true does it record one draw against "the candidate corresponding to the most recent cb1 update"
2. `camera_track` keeps up to 16 candidates per frame, and at frame end selects the main camera by draw count (on a tie, the smaller near wins)
3. `main.cpp` order changed to `camera_frame_end()` -> `passes_run()` -> `frame_tracking_frame_end()`, so the pass uses this frame's winner
4. Every 120 frames prints one line `EDRT: camera pick draws=... near=... fov=... (candidates N)`

**Look at these two lines first on the next restart**:

```
EDRT: camera pick draws=12345 near=0.0250 fov=60.00 deg (candidates 3)
EDRT: pass heartbeat #N near=0.0250 fov=60.00 deg aspect=1.7778 camera 0.000 m/frame
```

Interpretation table:

| Observation | Meaning | Next step |
|---|---|---|
| `draws` in the thousands to tens of thousands; red/green appears in the debug view while turning the view | It works | Record the completion line, move on to Task 9 |
| `draws` is normal but velocity is still 0 | The matrix still does not change | Use a hot-reload probe to magnify `uv_prev - uv`; if it is still 0, c270-c273 in cb1 really do not change with the view: capture c192-c195 instead, or change the camera buffer criterion |
| `draws = 0` or no `camera pick` line | `g_scene_bound` was not set during the scene draws, or ED binds once and then draws across frames | Change to "count as a scene draw within N frames of the most recent bind of the scene target", or use a criterion other than `scene_target_bound()` in `passes_run` |
| No candidates at all | The aspect filter rejected all views | Temporarily relax it to 5% and look at the aspect on the `camera constant buffer` line |

## Technical facts confirmed in this session (don't try them again)

### Depth SRV (took the most time; the conclusion is here)

| Attempt | Result |
|---|---|
| ReShade `create_resource_view(game_depth, shader_resource, R32_FLOAT)` | Fails |
| ReShade `create_resource_view(game_depth, shader_resource, D32_FLOAT)` | Fails |
| Native `CreateShaderResourceView(game_depth, R32_FLOAT)` | `E_INVALIDARG` (0x80070057) |
| Native `... R32_UINT` | `E_INVALIDARG` |
| Native **`... R32_FLOAT_X8X24_TYPELESS` (DXGI 22)** | **Succeeds** <- this is the one used now |
| Own `R32G8X24_TYPELESS` texture + `R32_FLOAT` view (ReShade or native) | Both `E_INVALIDARG` |
| Own `R32_FLOAT` color texture + view on the same device | `S_OK` (proves the device itself is fine) |

Conclusion: this device (Arc A750, with EDHM's 3Dmigoto occupying `d3d11.dll`) validates depth-family view formats by **typeless family**; only `R32_FLOAT_X8X24_TYPELESS` passes. The code is in `DepthViewCache::acquire` in `resources.cpp`: it tries `{R32_FLOAT, R32_UINT, X32_TYPELESS_G8X24_UINT}` first, then tries `22`, which is not in the list; the actual hit is `fmt 22`. **Read the table here before changing this code**.

Also: the failure log used to print every frame, which could produce 15 MB overnight; now it is deduplicated by resource handle and asked only once.

### ReShade 6.8 / add-on notes

- The add-on directory is the **game root directory**, not `reshade-shaders`; the log `ReShade.log` is in the same directory
- The path returned by `get_reshade_base_path` has **no trailing separator** -> use `addon_base_path()` from `paths.hpp`
- `draw` / `draw_indexed` callbacks **return bool** (returning true swallows the draw)
- The 6.8 API **has no** `get_render_targets` / `get_pipeline` / `get_viewports`; game state can only be tracked yourself by listening to `bind_pipeline` / `bind_viewports` / `bind_render_targets_and_depth_stencil`
- The add-on name and version come from the `.rc` version resource, not from the `register_addon` argument
- `resource` has no `get_native()`; its `handle` itself is the native pointer; `device->get_native()` is the native device
- HLSL hot reload: edit `edrt_motion.hlsl` in the **game directory**; within 1 second the log shows `EDRT: reloaded edrt_motion.hlsl`; a failed compile keeps the old pass and logs the compiler errors
- The DLL can be replaced while the game is running: `Move-Item edrt.addon64 edrt.addon64.oldN` then copy the new file (the running process keeps using the old image; it takes effect on the next launch)

### Runtime switches

- **PGUP** toggles the debug view; log `EDRT: debug view on/off (PGUP)`
- `edrt.cfg` (game directory): `DebugView=1` fills the screen with the debug view, `0` shows the normal image; `VelocityScale=1.0` is the velocity multiplier. Saving takes effect immediately; no restart needed
- **cfg must not be written as UTF-8 with BOM**, otherwise the key name on the first line fails to parse (`config.cpp` already skips the BOM, but preferably write without one too)

### The whole chain verified working

```
addon loaded ("EDRT motion blur" v0.0.1.0, API v20)
  -> swapchain 1920x1080 fmt 28
  -> scene target 1920x1080 depth=... color=... (self-check report once)
  -> depth view on the game depth (fmt 22)
  -> velocity pass compiled (debug view on)
  -> velocity pass running (1920x1080 scene, 960x540 velocity)
  -> pass heartbeat #N near=... fov=... aspect=... camera X m/frame
```

## Environment facts

| Item | Value |
|---|---|
| Repository | `C:\Users\Administrator\Documents\Deepseek Harness\ED\edrt`, `master`, HEAD `c17d8de` |
| Compiler | MSVC 14.44.35207 (VS 2022 BuildTools); `cl.exe` is not on PATH and must be run through `vcvars64.bat` |
| Build / test | `powershell -ExecutionPolicy Bypass -File .\build.ps1` / `.\run-tests.cmd` |
| Deployment | `powershell -ExecutionPolicy Bypass -File .\scripts\deploy.ps1` (add-only, never deletes; refuses to touch `d3d11.dll` / `dxgi.dll`) |
| Game directory | `D:\SteamLibrary\steamapps\common\Elite Dangerous\Products\elite-dangerous-odyssey-64` |
| Log | `ReShade.log` in the same directory; filter on `EDRT` |
| ReShade | 6.8.0.2155 add-on build, `dxgi.dll`, API version 20; EDHM's 3Dmigoto occupies `d3d11.dll` |
| Commit identity | `git -c user.name=edrt -c user.email=edrt@local commit ...` (the repository has no global identity configured) |
| Screenshots | the session has `sv_frame` (returns 1280x720; the screen is 1920x1080, so scale coordinates by 1.5) |

Common commands:

```powershell
# EDRT only
Select-String -Path "$g\ReShade.log" -Pattern 'EDRT' | Select-Object -Last 20 | % { $_.Line }

# Depth hits / camera selection
Select-String -Path "$g\ReShade.log" -Pattern 'depth view|depth via|camera pick|pass heartbeat' | Select-Object -Last 10 | % { $_.Line }
```

## Current code structure

```
edrt/
  CMakeLists.txt              edrt_core static library (pure math) + edrt_addon (.addon64) + edrt_tests
  build.ps1 / run-tests.cmd   build and test (-Test runs ctest)
  scripts/deploy.ps1          copies the DLL + hlsl to the game directory
  addon/
    include/reshade*.hpp      the 8 ReShade v6.8.0 headers (BSD-3 OR MIT); the build fails if one is missing
    include/edrt/
      hash.hpp                3Dmigoto FNV-1 hash
      camera.hpp              float[16] -> Camera (near / fov / aspect)
      blur_params.hpp         floral parameters (taps / stride / skip, 128px cap)
      velocity.hpp            view_z / view_position / velocity_px / velocity_matrix
      scene_target.hpp        TargetDesc + is_scene_depth (pure predicate)
      stamp.hpp               file size+mtime change detection (for hot reload)
      log.hpp                 edrt_log (variadic -> ReShade.log)
      version.h               version number (kept in sync in two places with .rc)
    edrt.rc                   version resource ("EDRT motion blur" 0.0.1.0)
    src/
      main.cpp                DllMain registration, event wiring, present order
      frame_tracking.cpp      scene target identification, self-check report, draw counting, create_resource SRV binding fixup
      camera_track.cpp        cb1 Map/Unmap -> candidate table -> pick the main camera by draw count
      passes.cpp              D3DCompile + hot reload, two fullscreen draws, state save/restore, PGUP, heartbeat
      resources.cpp           RT cache, depth SRV (including the fmt 22 entry), backbuffer RTV
      config.cpp              edrt.cfg hot read (skips BOM)
      paths.hpp               addon_base_path()
      scene_target.cpp / velocity.cpp / blur_params.cpp / camera.cpp / hash.cpp / stamp.cpp
    shaders/edrt_motion.hlsl  three entry points: vs_fullscreen / ps_velocity / ps_debug
  tests/                      33 cases (hash 4 + camera 6 + blur 6 + velocity 8 + scene 6 + stamp 3)
  docs/                       this document, the plan, the design, test notes, prior-art survey
```

## Fixed deployment and acceptance routine

```powershell
# 1) Build
powershell -ExecutionPolicy Bypass -File .\build.ps1
# 2) Deploy even while the game is running (renames the old DLL automatically)
powershell -ExecutionPolicy Bypass -File .\scripts\deploy.ps1
#    -- but the running process still uses the old image; **you must restart the game for it to take effect**
# 3) Read the log after restarting the game
Select-String -Path "$g\ReShade.log" -Pattern 'EDRT' | Select-Object -Last 20 | % { $_.Line }
```

Tuning does not need a restart: edit `edrt.cfg` or `edrt_motion.hlsl` in the game directory (back up to `.orig` before editing, restore after verifying).

## Unverified / risks

1. **Picking the camera by draw count has not been verified in-game yet** (`c17d8de`). This is the only known blocker at present; see the interpretation table above.
2. `scene_target_bound()` is true only when "the last bound target equals the selected depth". If ED binds once and then draws across many frames, `draws` stays 0 -- in that case change it to "count it if it was bound within the last N frames".
3. The depth SRV uses `R32_FLOAT_X8X24_TYPELESS`, which was found by experimentation on this machine; on other machines or drivers the whole table may need retrying.
4. `velocity_matrix` has only been shown by unit tests to match "compute `R*v + delta_pos` first, then project with the previous frame" component by component; **its direction has not been verified in-game**.
5. Scene depth rotates among three handles (the `852e...` batch); that is ED's own behavior. The largest candidate is re-selected every frame, so the frame where it switches may use the old depth.
6. The debug view is currently hard-coded to "full-screen overlay"; the real effect waits for Task 10 to replace it with blur; Task 11's panel is already half covered by `edrt.cfg` + PGUP.
7. The game's built-in motion blur is still on (`BlurEnabled=true`); it must be turned off before Task 10, otherwise the two stack.

## Next steps (concrete actions)

1. **Restart the game** and read two lines: `camera pick draws=...` and `pass heartbeat`. Follow the interpretation table above.
2. Once the camera is picked correctly, use hot reload to change `ps_velocity`'s output back to normal velocity and turn the view to see whether the debug view shows red/green; if it does, Task 8 works -> `task-done 8`.
3. Then do **Task 9** per the plan (self-ship mask, stencil bit `0x80`; `is_self_ship_mask` via TDD; `passes.cpp` creates an `X32_TYPELESS_G8X24_UINT` view to read the stencil).
4. Before Task 10 (floral blur), turn off the game's built-in motion blur first (`BlurEnabled=false` in `Custom.4.4.fxcfg`; back it up first).

## Pitfalls (don't fall into them again)

| Pitfall | Symptom | Fix |
|---|---|---|
| MSVC code page | `C4430` + `C4819` | `/utf-8` in CMake |
| `task-done` quoting | exit 127 | use a single-token test command `./run-tests.cmd` |
| ReShade installed with the wrong API / directory | no effect at all | Direct3D 11 + `dxgi.dll`, installed to `Products\elite-dangerous-odyssey-64\` |
| Bash path | no bash on PATH | `C:\Program Files\Git\bin\bash.exe` |
| Deploying while the game is running | overwriting the DLL reports a sharing violation | `Move-Item` to rename first, then copy |
| ReShade base path | builds `...odyssey-64edrt_motion.hlsl` | `addon_base_path()` adds the separator |
| Failure log not rate-limited | 15 MB overnight | deduplicate by resource handle |
| cfg with BOM | `DebugView=0` does not take effect | `config.cpp` skips the BOM; write without BOM |
| `float2(vec2, float)` | HLSL compile fails | write the components out |
| One entry point in the middle fails | old pass is kept (`shader compile failed, keeping the previous pass`) | fix by the line and column in the log |

---

## 2026-12-12 update (after game patch 337)

The handover above was written on 12-08; several of its conclusions have been overturned. This section takes precedence.

### Facts already verified in-game

| Item | Current state |
|---|---|
| Camera registers | Patch 337 moved cb1 forward by 1 as a whole: viewProj `c270->c269`, pos `c275->c274`, rotation `c229->c228`. Writing `CameraShift=-1` in `edrt.cfg` pins it; otherwise every hot swap waits about 30 seconds for the self-scan |
| Depth SRV format | The old code's `fmt 22` is `X32_TYPELESS_G8X24_UINT` (the stencil-side X); the view can be created but sampling is always 0 -- every "uniform gray screen" since 12-08 was this. The correct one is `fmt 21` = `R32_FLOAT_X8X24_TYPELESS`. Can be overridden with `DepthFormat=` |
| Stencil self-ship bit | **Not written in build 337**. The `X32_TYPELESS_G8X24_UINT` view reads back 0 across the whole screen. The plan's "stencil bit 0x80" predicate is void |
| Velocity chain | Works. The depth mask, velocity field, velocity texture round trip, and pass 2 descriptor binding all have on-device evidence |
| Self-ship masking | Changed to **view-space distance**: `view_z < CockpitMaskMeters` (default 3 m) produces no velocity. Side effect: debris/close objects within 3 m also get no velocity |
| Motion blur | Implemented (`ps_blur`, a box filter along the velocity vector). `BlurStrength=0.6` looks acceptable; `BlurTaps=0` turns it off |

### Architecture change: host + hot-swappable logic module

- `edrt.addon64` (host): only does ReShade registration, registers all 13 events, forwards events to the current logic module, watches `edrt_logic.dll` size+mtime and hot-swaps it. **Changing it requires a game restart**.
- `edrt_logic.dll` (logic): all business code. **Changing it needs no restart** -- about 0.3 seconds after overwriting the file it switches automatically, and the log prints `EDRT: logic module active (...)`.
- Event registration must be in the host: the logic module is not registered with ReShade, so its local `get_current_module_handle()` is empty.
- The old module is **not unloaded**; each hot swap leaks one copy (a few MB). That is the safety premise.

### edrt.cfg key table (all hot-read)

| Key | Default | Purpose |
|---|---|---|
| `DebugView` | 0 | Velocity visualization; replaces the whole screen |
| `VelocityScale` | 1.0 | Global velocity multiplier |
| `CameraShift` | auto | Camera register shift; `-1` on 337 |
| `DepthFormat` | 0 (built-in table) | Depth SRV format; built-in order 21->46->41->42 |
| `BlurTaps` | 8 | Tap count cap; 0 = blur off |
| `BlurStrength` | 1.0 | Smear length; 0.5 ~ 180-degree shutter |
| `CockpitMaskMeters` | 3.0 | Pixels closer than this in view space get no velocity |

### Keys

- **PGUP**: toggles the motion blur effect (for A/B), log `EDRT: blur on/off (PGUP)`
- The debug view no longer has a key; it can only be controlled by `DebugView=`

### Still not done

1. **The HUD gets blurred**: the pass runs at the Present stage, after HUD composition. A full fix requires injecting before the HUD.
2. **sRGB averaging space**: the hardware averages in linear space for sRGB views, while floral averages sRGB-encoded values upstream, so the look differs slightly.
3. **Task 11**: settings panel and GPU timing query not done; currently only cfg + logs.
4. **Performance not measured**: actual GPU cost at 1080p / 8 taps is unknown.
5. **Build dependency pitfall**: after editing a header, the incremental build may not recompile old obj files (that got the `Config` layout wrong once today). Use `build.ps1 -Clean` after touching a header.
6. **Game directory clutter**: `edrt_logic_1..N.dll`, `edrt.addon64.oldNN`, `edrt_motion.hlsl.bak*` are all debug leftovers and can be deleted.

### Tests

`.\run-tests.cmd` -> `37 cases, 0 failed checks`. Added 3 `find_camera_register` cases (found after moving / of two candidates pick the one with the matching aspect / all zero returns -1) and 1 `is_self_ship_mask` case.

---

## 2026-12-17 wrap-up state

- Commit chain: `17cc115` -> `3efc6a1` -> `661160a` -> `db96abf` -> `a08788f` -> `4cf03eb` -> `5f632ee` -> `0f1b72a` -> `4c1d50a` -> `574a60f`. Working tree is clean, `37 cases, 0 failed checks`.
- Host and logic module: **ABI v3**; they must be deployed as a pair (a v3 host rejects a v2 logic module and vice versa, reporting `logic ABI mismatch`). Host `edrt.addon64` is 37376 bytes, logic `edrt_logic.dll` is 102912 bytes.
- The game directory now holds only: `edrt.addon64`, `edrt_logic.dll`, `edrt_motion.hlsl`, `edrt.cfg`. The old `old*`, `_1.._8.dll`, `*.bak*`, `.new` have been cleaned up; the current process still has `edrt_logic_1.dll` and `edrt_logic_2.dll` loaded (they are in use and cannot be deleted; delete them manually after exiting the game).
- The game's built-in motion blur is off: `<BlurEnabled>false</BlurEnabled>` in `%LOCALAPPDATA%\Frontier Developments\Elite Dangerous\Options\Graphics\Custom.4.4.fxcfg`, backup `Custom.4.4.fxcfg.bak-before-edrt`.

### edrt.cfg key table (all hot-read)

| Key | Current value | Notes |
|---|---|---|
| `DebugView` | 0 | Velocity visualization (replaces the whole screen) |
| `VelocityScale` | 1.0 | Global velocity multiplier |
| `CameraShift` | -1 | Camera register shift (patch 337) |
| `DepthFormat` | 0 | Depth SRV format; 0 = built-in order 21->46->41->42 |
| `BlurTaps` | 8 | Tap count cap; 0 = blur off |
| `BlurStrength` | 0.8 | Smear length, **clamped to [0,1]**; the blur vector is then clamped to 128 px |
| `CockpitMaskMeters` | 10.0 | Pixels closer than this in view space get no velocity; 3 misses part of the cockpit, 10 is clean |
| `HudBlur` | 1 | 1 = try to inject before the HUD by HUD shader hash (see below) |
| `HudShaderHash` | 0xb4523c39a461fd35 | HUD pixel shader hash; multiple hashes can be separated by commas |
| `VelocityResolution` | half | `half` / `full`, velocity texture resolution |
| `LogPipelines` | 0 | 1 = one aggregated log line per second listing the pixel shader hashes seen that second (for finding the HUD hash) |

### Panel (Task 11 complete, accepted on-device)

ReShade overlay (default Home key) -> `EDRT` tab: enable / strength (0-1) / debug view / velocity resolution (1/2 | 1/1) / effect time (ms) / recompile HLSL button, with a read-only diagnostics area below. Panel changes are written back to `edrt.cfg` (unknown keys and line order are preserved), and the stamp is refreshed so `config_poll` does not overwrite them back. The timing uses 4 timestamps + 1 disjoint query, 4 ring sets, averaged over the last 30 valid samples.

### HUD injection: not effective, diagnostics in place

- On-device log: `HudBlur=1 but no eligible HUD draw in 600 frames` -- within 600 frames there was no draw where "current PS hash == HudShaderHash and the scene target is bound", so it still goes through Present-stage blur.
- Diagnostics (`4c1d50a`): `LogPipelines=1` prints once per second `ps1s p=... d=... u=... hud=... | 0x<hash> x<count> s<scene target bound count>*`, where `*` means equal to the configured hash; a target hash hit prints its own line `HudShaderHash matched a draw (scene_target_bound=... eligible=...)`; if not a single draw resolves to a registered hash, it prints `init_pipeline never fired for pixel shaders`.
- **Note**: `g_pipeline_hashes` is a static table in the logic module and is cleared by a hot swap; D3D11 pixel shaders are not recreated, so after a hot swap the diagnostics only see its own shaders. To see real data you must **restart** the game once. This is also why after the 21:25 hot swap `HudBlur` is effectively off in the current process.
- An alternative approach confirmed working: `CockpitMaskMeters=10` keeps cockpit geometry (including the blocks that were in the red frame before) from being blurred; but HUD hologram layers overlaid on background regions that have velocity still get blurred away by the Present-stage blur.

### Engineering notes

- After changing any header use `build.ps1 -Clean` (incremental builds left old obj files this way and got the `Config` layout wrong once).
- `apply-host-update.ps1` is UTF-8 with BOM (Windows PowerShell 5.1 decodes BOM-less Chinese comments as ANSI, causing syntax errors).
- After this cleanup there are no older backups in the game directory; rollback relies on git.
