# EDRT — motion blur for Elite Dangerous

A ReShade add-on that adds camera motion blur to Elite Dangerous: Odyssey. It reads the game's depth buffer and camera constant buffers, reconstructs a per-pixel screen-space velocity, and blurs the frame along it.

Tested on Elite Dangerous: Odyssey with game patch 337, ReShade 6.8 (add-on build, API v20), D3D11, Windows.

## How it works

Each frame the add-on:

1. Takes the scene depth at half resolution and, for every pixel, reconstructs its view-space position, reprojects it with the previous frame's view-projection matrix, and writes the resulting pixel displacement into a velocity texture.
   Pixels at infinite depth (the starfield) get a rotation-only reprojection, so panning the camera streaks the stars.
   Pixels closer than `CockpitMaskMeters` (the cockpit) are masked out so the dashboard stays sharp.
2. Copies the backbuffer and runs a floral-style box filter along the velocity field, writing the result back.

The velocity is normalised to a 60 fps baseline using the measured frame interval, so the trail length does not depend on the current frame rate.

Two timing choices matter and are documented in the code: the depth view must use `DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS` (the stencil-side view reads all zeroes), and the camera register offset moved by one after game patch 337 (`CameraShift=-1`).

## Repository layout

| Path | Contents |
|---|---|
| `addon/src/main.cpp` | ReShade host (`edrt.addon64`): registers the add-on, owns every ReShade event registration, loads and hot-swaps the logic module |
| `addon/src/logic_main.cpp` | Logic module (`edrt_logic.dll`): all business logic behind the host's ABI, hot-reloadable while the game runs |
| `addon/src/passes.cpp` | Pipelines, descriptor layout, velocity pass, blur pass, ImGui panel, GPU timestamps |
| `addon/shaders/edrt_motion.hlsl` | `vs_fullscreen`, `ps_velocity`, `ps_debug`, `ps_blur` |
| `addon/src/camera*.cpp`, `frame_tracking.cpp`, `resources.cpp`, `scene_target.cpp`, `velocity.cpp`, `blur_params.cpp`, `config.cpp`, `hash.cpp` | Camera decode and register scan, target tracking, depth/velocity textures, config parsing, 3Dmigoto shader hash |
| `tests/` | Unit tests (camera decode, velocity math, blur params, scene target, hash) |
| `docs/` | Design documents, implementation plan, handover notes, measurements |
| `scripts/` | Deployment helpers |

## Build

Requires Visual Studio 2022 (MSVC toolset) and CMake + Ninja.

```powershell
powershell -ExecutionPolicy Bypass -File .\build.ps1 -Clean
.\run-tests.cmd
```

`build.ps1 -Clean` reconfigures from scratch; use it after touching any header, because incremental builds have been seen to keep stale object files. The add-on and the logic module are two targets: `edrt.addon64` and `edrt_logic.dll`.

## Install

Copy into the game's `Products\elite-dangerous-odyssey-64` folder, next to the ReShade `dxgi.dll`:

- `edrt.addon64` (host)
- `edrt_logic.dll` (logic module)
- `edrt_motion.hlsl`
- `edrt.cfg` (optional; values below are the defaults)

`scripts/deploy.ps1` does the copy. While the game runs, `edrt.addon64` is locked; the host can be staged as `edrt.addon64.new` and swapped with `scripts/apply-host-update.ps1` while the game is closed (the script never kills the game).

The host and the logic module share an ABI version. They must be updated together; a mismatched pair is rejected with `logic ABI mismatch` and the game keeps running without the effect.

## Hot reload

- Editing `edrt_motion.hlsl` or replacing `edrt_logic.dll` takes effect without restarting the game; the host polls the shader's file stamp and the module's size/mtime.
- `addon/src/main.cpp` is the host: changing it requires a game restart.
- Each hot-swapped logic module is intentionally left loaded (a few MB per swap).

## Configuration (`edrt.cfg`)

All keys are re-read when the file changes; no restart is needed.

| Key | Default | Meaning |
|---|---|---|
| `BlurTaps` | 8 | Upper bound on taps along the velocity vector. `0` disables the blur pass. |
| `BlurStrength` | 1.0 | Trail length multiplier. Clamped to `[0, 1]`; 0.5 corresponds to a 180° shutter. |
| `VelocityScale` | 1.0 | Global velocity multiplier. |
| `VelocityResolution` | `half` | Velocity texture resolution: `half` or `full`. |
| `CockpitMaskMeters` | 3.0 | Pixels whose view-space distance is below this are given zero velocity. Use ~10 to cover the whole cockpit; higher values also mask nearby objects. |
| `DebugView` | 0 | Replaces the picture with the velocity visualisation (not affected by the PGUP key). |
| `CameraShift` | auto | Camera register offset in cb1 (`-1` on patch 337). Omitted = self-scan. |
| `DepthFormat` | 0 | Depth SRV format override; 0 = built-in order (21 → 46 → 41 → 42). |
| `HudBlur` | 1 | Inject the blur before the HUD draws (see Limitations). |
| `HudShaderHash` | `0xb4523c39a461fd35` | Pixel shader hash(es) of the HUD, semicolon-separated. |
| `LogPipelines` | 0 | Log a per-second summary of pixel shader hashes seen, to find the HUD shader. |

## Controls

- **PGUP** — toggles the blur on/off (A/B).
- **ReShade overlay (Home)** → **EDRT** tab — panel with enable, strength, debug view, velocity resolution, GPU time of the effect in milliseconds, a recompile button, and a read-only diagnostic area.
  Panel edits take effect immediately and are written back to `edrt.cfg`.

## Limitations and known issues

- **HUD holograms can be blurred.** The blur runs at Present, after the HUD is composited, so HUD pixels inherit the velocity of the background behind them. A path that injects the blur before the HUD `draw` call (selected by pixel shader hash) exists (`HudBlur`), but it has not been confirmed to trigger on the current game build: the log reports `no eligible HUD draw in 600 frames`, and the effect falls back to the Present path. `LogPipelines=1` plus a restart is the diagnostic step.
- The cockpit mask is by view-space distance, so objects closer than `CockpitMaskMeters` get no velocity either.
- The stencil self-ship mask from earlier versions does not work on patch 337: the game does not write a usable stencil value for the ship.
- The blur averages in linear space when the backbuffer is sRGB (hardware decode/encode), which is brighter than averaging sRGB-encoded values.
- Velocity is sampled from a half-resolution texture by default; object edges can show blockiness.
- `PRIOR-ART.md` records the research that led to the current design.

## Third-party

- ReShade add-on headers (`addon/include/reshade*.hpp`) — from the ReShade project (BSD-3-Clause / MIT per file).
- `addon/include/imgui.h` — Dear ImGui 1.92.5 (MIT), only the header; every call goes through the function table exported by ReShade.

MIT License — see `LICENSE`. The vendored ReShade and Dear ImGui headers keep their own licenses.
