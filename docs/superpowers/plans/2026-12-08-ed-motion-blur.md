# ED Motion Blur (floral Look) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Build a ReShade add-on for Elite Dangerous: Odyssey that computes per-pixel velocity from the game's own camera matrices and does motion blur with floral's equal-weight box filter.

**Architecture:** One ReShade 6.8 add-on (C++/D3D11) that inserts two passes on the main HDR scene target, before the batch of cockpit HUD draws: first turn depth + previous/current matrices into a half-resolution velocity texture, then do an equal-weight average along the velocity direction. Pure math (hashing, matrix decoding, velocity, parameters) is extracted into a static library with no D3D dependency and driven by unit tests; the GPU and hook parts are accepted through in-game visualization and logs.

**Tech Stack:** C++20, CMake 4.4 + Ninja, MSVC 17.14 (VS 2022 BuildTools, via `vcvars64.bat`), ReShade add-on API (`reshade.hpp`, BSD-3), HLSL compiled with `D3DCompile` (`d3dcompiler_47`).

**Spec:** [2026-12-08-ed-motion-blur-design.md](../specs/2026-12-08-ed-motion-blur-design.md)

## Global Constraints

- Target platform: `x64-windows`, ReShade 6.8 add-on API version 20 (measured from the log).
- Game: `D:\SteamLibrary\steamapps\common\Elite Dangerous\Products\elite-dangerous-odyssey-64\`; **that directory already contains EDHM's `d3d11.dll` and `dxgi.dll`, and no build/deploy script may delete or overwrite these two files**.
- Depth is reverse Z + infinite far plane: `viewZ = near / ndcDepth`, `GREATER_EQUAL`. near is 0.025 in the ship, 0.0675 on foot.
- Performance budget: this effect ≤ 1.0 ms; pass count fixed at 2; velocity texture half resolution by default; intermediate targets reused across frames; no extra backbuffer copies.
- floral parameters (verbatim from upstream): shutter 0.5, `taps = clamp(ceil(len), 1, 64)`, `stride = vector / taps`, max length 128 px (beyond that, shorten the whole vector), displacement < 0.5 px skipped outright, all weights `1/taps`.
- Averaging must be done in sRGB-encoded space (encode -> average -> decode), otherwise the look drifts from floral.
- Self-ship mask: when the scene depth stencil bit `0x80` hits, velocity is forced to 0.
- Failure must fail open: any frame where decoding/identification fails outputs the original image, never garbage, and writes one log line.
- Licenses: `reshade.hpp` is BSD-3; code borrowed from EDAA is MIT, and `Copyright (c) 2026 Siegfried Origin` plus the MIT notice must be kept in the file header; copying code from qUINT / AstrayFX / CRCGI / LumeniteFX is forbidden.
- **Hot reload**: ReShade only watches `.fx` effect files and recompiles them; add-on DLLs do not support hot loading (changing C++ requires restarting the game). "Reload effects" in the settings (`KeyReload`) likewise only applies to ReShade's own `.fx`, and in the current `ReShade.ini`, `KeyReload=0,0,0,0` is bound to no key; it will not recompile HLSL that we `D3DCompile` ourselves, nor reload the add-on. Therefore:
  - HLSL hot reload must be implemented by us: compare file size and mtime every frame; on change, run `D3DCompile` again and replace the pipeline.
  - Runtime parameters go into the `edrt.cfg` text file, re-read when mtime changes (the same check as for HLSL), so tuning does not need a rebuild either.
  - On every launch the add-on writes a self-check report to `ReShade.log` (scene targets, sizes, formats, hashes, whether matrices are valid), so one launch captures the entire picture.
  - Architecturally, put as much logic as possible into HLSL and keep C++ thin, to reduce how often a restart is needed.

## Review Focus

The following are input classes implicit in the design but not directly covered by any task's tests, in order of how likely they are to cause trouble. Each one has a test in its corresponding task.

1. **Frames where matrix decoding fails** (main menu, galaxy map, scene switches): the previous-frame matrix may be all zero. Expected behavior: no blur this frame, output the original color, not a smeared mess.
2. **Pixels with depth value 1 or 0** (sky, no geometry, cleared): expected velocity is exactly 0, not NaN or an astronomical number.
3. **Sudden resolution changes** (switching windows, changing quality, SSAA changes): expected to rebuild textures instead of continuing with the old size, and not crash.
4. **Velocity outliers** (NaN, infinity, over 128 px): expected to be clamped to the cap and the whole vector shortened, not sampled off-screen.
5. **HDR bright pixels** (stars, explosions, values far above 1): expected to be clamped before sRGB encoding so the averaged result has no NaN or black blocks.

---

## File structure

```
edrt/
  CMakeLists.txt              top level: two targets (edrt_core static lib / edrt add-on) + tests
  build.ps1                   imports vcvars64, then configures and builds
  scripts/deploy.ps1          copies the .addon64 and hlsl to the game directory (add only, never delete)
  addon/
    include/reshade.hpp       vendored, pinned commit
    include/edrt/
      hash.hpp                FNV-1 64-bit hash (3Dmigoto variant)
      camera.hpp              float[16] -> camera parameters
      blur_params.hpp         floral parameter computation
      velocity.hpp            depth + matrices -> pixel velocity
      scene_target.hpp        scene target identification predicate (pure functions)
    src/
      main.cpp                add-on registration, settings UI, lifecycle
      frame_tracking.cpp      bind events -> find scene depth/color
      camera_track.cpp        cb1 Map/Unmap -> current/previous frame matrices
      passes.cpp              velocity pass + blur pass
      resources.cpp           render target pool reused across frames
    shaders/
      edrt_motion.hlsl        depth -> velocity (including the self-ship mask)
      edrt_blur.hlsl          floral box filter (sRGB domain)
  tests/
    test_main.cpp             built-in minimal assertions; the registry runs all cases
    test_hash.cpp
    test_camera.cpp
    test_blur_params.cpp
    test_velocity.cpp
    test_scene_target.cpp
  docs/
    superpowers/specs/2026-12-08-ed-motion-blur-design.md
    superpowers/plans/2026-12-08-ed-motion-blur.md
    TEST-NOTES.md
```

Split rationale: pure math is fully isolated from D3D, so unit tests need neither a GPU nor the game; the three GPU-related files are split by responsibility -- find targets, read matrices, run passes -- so a mistake in any one of them can be traced from the log to the specific module.

---

### Task 1: Repository skeleton and artifact hashing

**Files:**
- Create: `edrt/CMakeLists.txt`
- Create: `edrt/build.ps1`
- Create: `edrt/addon/include/edrt/hash.hpp`
- Create: `edrt/addon/src/hash.cpp`
- Create: `edrt/tests/test_main.cpp`
- Create: `edrt/tests/test_hash.cpp`
- Create: `edrt/.gitignore`

**Interfaces:**
- Produces: `uint64_t edrt::shader_hash(const void* data, size_t size)` -- FNV-1 64-bit, seed 0, matching 3Dmigoto `shader_hash = 3dmigoto`.
- Produces: `edrt::test::Run()` registry-style test entry point; the `EDRT_CHECK_EQ(a, b)` macro.

- [ ] **Step 1: Compute the expected values with Python**

```powershell
python -c "
def fnv1_64(b):
    h = 0
    for x in b:
        h = (h * 0x100000001b3) & 0xFFFFFFFFFFFFFFFF
        h ^= x
    return h
print(hex(fnv1_64(b'')))
print(hex(fnv1_64(bytes([0x41]))))
print(hex(fnv1_64(bytes([0x4d,0x5a,0x90,0x00]))))
"
```
Copy the three hexadecimal values into the assertions in Step 2.

- [ ] **Step 2: Write the failing tests**

`edrt/tests/test_hash.cpp`:
```cpp
EDRT_TEST(hash_empty_is_seed)      { EDRT_CHECK_EQ(edrt::shader_hash("", 0), <Step 1 value 1>); }
EDRT_TEST(hash_single_byte)        { const char b = 0x41; EDRT_CHECK_EQ(edrt::shader_hash(&b, 1), <Step 1 value 2>); }
EDRT_TEST(hash_four_bytes)         { const unsigned char b[] = {0x4d,0x5a,0x90,0x00}; EDRT_CHECK_EQ(edrt::shader_hash(b, 4), <Step 1 value 3>); }
```

- [ ] **Step 3: Run and confirm failure**

Run: `powershell -ExecutionPolicy Bypass -File edrt\build.ps1 -Test`
Expected: compilation fails, `edrt/hash.hpp` does not exist.

- [ ] **Step 4: Implement**

`hash.hpp` declares `uint64_t shader_hash(const void* data, size_t size);`; `hash.cpp` follows FNV-1 order (multiply by the prime `0x100000001b3` first, then XOR the byte). `tests/test_main.cpp` provides a statically registered case vector and `main()`. `CMakeLists.txt` builds the `edrt_core` static library and the `edrt_tests` executable, and `ctest` registers one test. `build.ps1` runs `vcvars64.bat`, then invokes `cmake -G Ninja` and `ctest`.

- [ ] **Step 5: Run and confirm success**

Run: `powershell -ExecutionPolicy Bypass -File edrt\build.ps1 -Test`
Expected: `100% tests passed, 0 tests failed`

- [ ] **Step 6: Commit**

```bash
git init edrt && git -C edrt add -A && git -C edrt commit -m "build: cmake skeleton and 3dmigoto shader hash"
```

---

### Task 2: Camera matrix decoding

**Files:**
- Create: `edrt/addon/include/edrt/camera.hpp`
- Create: `edrt/addon/src/camera.cpp`
- Test: `edrt/tests/test_camera.cpp`

**Interfaces:**
- Consumes: none
- Produces:
```cpp
namespace edrt {
struct Camera {
    bool   valid;
    double near_plane;   // derived from projection matrix element a
    double far_plane;    // 0 for an infinite far plane
    double fov_y_rad;
    double aspect;       // sy / sx
};
Camera decode_camera(const float m[16]);   // row-major, same as cb1
}
```

- [ ] **Step 1: Write the failing tests**

`test_camera.cpp`, four cases:
```cpp
// standard perspective: near=0.025, far=1000, fov=56.25 deg, aspect=16/9 -> valid with close parameters
EDRT_TEST(camera_standard_perspective)
// infinite far plane: a=0 (row 3, column 3) -> valid and far_plane == 0
EDRT_TEST(camera_infinite_far)
// all-zero matrix (the main menu frame) -> valid == false
EDRT_TEST(camera_rejects_zero_matrix)
// orthographic projection (sun cascade shadows) -> valid == false
EDRT_TEST(camera_rejects_orthographic)
```
Assert with relative error `1e-6`.

- [ ] **Step 2: Run and confirm failure**

Run: `powershell -ExecutionPolicy Bypass -File edrt\build.ps1 -Test`
Expected: link failure `undefined symbol edrt::decode_camera`

- [ ] **Step 3: Implement**

Port the `decode_camera` predicate from EDAA `addon/src/camera.cpp` (MIT; keep the copyright notice in the file header): recognize the 4x4 perspective shape (mostly 0, one ±1, `sx/sy > 0`), derive near/far from `a`, `vfov = 2*atan(1/sy)`, `aspect = sy/sx`; return `valid=false` for non-perspective or mismatched shapes.

- [ ] **Step 4: Run and confirm success**

Run: `powershell -ExecutionPolicy Bypass -File edrt\build.ps1 -Test`
Expected: all green

- [ ] **Step 5: Commit**

```bash
git -C edrt add -A && git -C edrt commit -m "feat: decode ED camera projection from cb1 matrix"
```

---

### Task 3: floral parameter computation

**Files:**
- Create: `edrt/addon/include/edrt/blur_params.hpp`
- Create: `edrt/addon/src/blur_params.cpp`
- Test: `edrt/tests/test_blur_params.cpp`

**Interfaces:**
- Consumes: none
- Produces:
```cpp
namespace edrt {
struct BlurParams {
    bool   skip;       // displacement < 0.5px
    float  stride[2];  // vector / taps, in pixels
    float  taps;       // 1..64, equals ceil(|vector|) (after clamping)
};
BlurParams compute_blur_params(float velocity_px[2], float shutter = 0.5f);
}
```

- [ ] **Step 1: Write the failing tests**

```cpp
EDRT_TEST(blur_skips_below_half_pixel)   // velocity {0.2,-0.2} -> skip == true
EDRT_TEST(blur_five_pixel_motion)        // velocity {10,0} -> |v|=5px, taps==5, stride=={1,0}
EDRT_TEST(blur_taps_are_one_pixel_spaced)// velocity {0,32} -> taps==16, stride=={0,2}? No: 32*0.5/16==1 -> stride {0,1}
EDRT_TEST(blur_clamps_at_128px)          // velocity {400,0} -> |v| scaled down to 64 (128/2), taps==64
EDRT_TEST(blur_never_more_than_64_taps)  // velocity {512,0} -> taps == 64
```

- [ ] **Step 2: Run and confirm failure**

Run: `powershell -ExecutionPolicy Bypass -File edrt\build.ps1 -Test`
Expected: link failure

- [ ] **Step 3: Implement**

Match floral `main.cpp:595-605` and `512-517` line by line: multiply by the shutter first, skip if `|v| < 0.5`, shorten the whole vector proportionally if `|v| > 2*64`, `taps = clamp(ceil(|v|), 1, 64)`, `stride = v / taps`.

- [ ] **Step 4: Run and confirm success** -- same as Task 2 Step 4

- [ ] **Step 5: Commit** -- `feat: floral box filter parameters`

---

### Task 4: The math from depth to velocity

**Files:**
- Create: `edrt/addon/include/edrt/velocity.hpp`
- Create: `edrt/addon/src/velocity.cpp`
- Test: `edrt/tests/test_velocity.cpp`

**Interfaces:**
- Consumes: `edrt::Camera`
- Produces:
```cpp
namespace edrt {
// reverse Z: ndc 1 = near plane
double view_z_from_ndc(double ndc, double near_plane);
// uv in [0,1]; returns the view-space position (right-handed, -Z forward)
void view_position(double uv_x, double uv_y, double ndc, const Camera& cam, double out[3]);
// current view-space point -> previous-frame pixel displacement
void velocity_px(const double view_pos[3], const float prev_view_proj[16],
                 int width, int height, double out_px[2]);
}
```

- [ ] **Step 1: Write the failing tests**

```cpp
EDRT_TEST(view_z_near_plane)        // ndc=1.0, near=0.025 -> 0.025
EDRT_TEST(view_z_half)              // ndc=0.5, near=0.025 -> 0.05
EDRT_TEST(velocity_zero_when_static) // identical matrices, screen center -> {0,0} (±1e-6)
EDRT_TEST(velocity_direction_sign)   // camera moves right -> pixel velocity points left (opposite the image flow, for reverse sampling)
EDRT_TEST(velocity_nan_guard)        // prev matrix all zero -> output {0,0} instead of NaN
```

- [ ] **Step 2: Run and confirm failure** -- as before

- [ ] **Step 3: Implement**

`view_z = near / ndc`. `view_position` unprojects from uv: `x = (2u-1)*tan(fov/2)*aspect*(-z)`, `y = (1-2v)*tan(fov/2)*(-z)`, `z = -view_z`. `velocity_px` transforms with `prev_view_proj`, then does the perspective divide, returning `(uv_prev - uv_cur) * {width,height}`; if all matrix elements are 0 or the result is not finite, output `{0,0}`.

- [ ] **Step 4: Run and confirm success** -- as before

- [ ] **Step 5: Commit** -- `feat: depth-driven screen velocity`

---

### Task 5: Scene target identification predicate

**Files:**
- Create: `edrt/addon/include/edrt/scene_target.hpp`
- Create: `edrt/addon/src/scene_target.cpp`
- Test: `edrt/tests/test_scene_target.cpp`

**Interfaces:**
- Consumes: none
- Produces:
```cpp
namespace edrt {
struct TargetDesc {
    bool   is_2d;
    int    samples;
    int    width, height;
    int    color_targets_same_size;  // number of same-size real color targets
    int    backbuffer_width, backbuffer_height;
};
bool is_scene_depth(const TargetDesc& d);
}
```

- [ ] **Step 1: Write the failing tests**

```cpp
EDRT_TEST(scene_rejects_multisampled)     // samples=4 -> false
EDRT_TEST(scene_requires_four_colors)     // color_targets_same_size=3 -> false; =4 -> true
EDRT_TEST(scene_requires_matching_aspect) // 3840x2160 vs backbuffer 1920x1080 -> true; 3840x1200 -> false
EDRT_TEST(scene_rejects_cube_or_3d)       // is_2d=false -> false
EDRT_TEST(scene_accepts_ssaa_render_size) // render size is 2x the backbuffer -> true
```

- [ ] **Step 2: Run and confirm failure** -- as before

- [ ] **Step 3: Implement**

Follow EDAA's criteria (MIT): `texture_2d`, `samples <= 1`, at least 4 real color targets bound at the same time with the same size as the depth, aspect ratio within 1% of the backbuffer. Pure functions, no D3D types.

- [ ] **Step 4: Run and confirm success** -- as before

- [ ] **Step 5: Commit** -- `feat: scene depth identification predicate`

---

### Task 6: add-on integration and logging

**Files:**
- Create: `edrt/addon/include/reshade.hpp` (vendored, pinned commit, BSD-3)
- Create: `edrt/addon/src/main.cpp`
- Create: `edrt/scripts/deploy.ps1`
- Modify: `edrt/CMakeLists.txt` (add a SHARED add-on target for `edrt`, suffix `.addon64`)

**Interfaces:**
- Consumes: `edrt::shader_hash`
- Produces: an `edrt.addon64` that ReShade can load; `void edrt_log(const char* fmt, ...)` wrapping `reshade::log::message`.

- [ ] **Step 1: Fetch the header**

```powershell
curl.exe --proxy http://127.0.0.1:7897 -L -o edrt\addon\include\reshade.hpp https://raw.githubusercontent.com/crosire/reshade/v6.8.0/include/reshade.hpp
```
(If raw is unreachable, use `https://api.github.com/repos/crosire/reshade/contents/include/reshade.hpp?ref=v6.8.0` instead and base64-decode it.)

- [ ] **Step 2: Implement a minimal add-on**

`main.cpp`: in `DllMain`, call `reshade::register_addon()` with module name `edrt` and `description` set to `"EDRT motion blur"`; log `reshade::log::message(info, "EDRT: addon loaded, api v%u", RESHADE_API_VERSION)`; on unload call `unregister_addon()`, and hold registration handles such as `reshade::register_event<reshade::addon_event::init_device>`.

- [ ] **Step 3: Build and deploy**

```powershell
powershell -ExecutionPolicy Bypass -File edrt\build.ps1
powershell -ExecutionPolicy Bypass -File edrt\scripts\deploy.ps1
```
`deploy.ps1` does only three things: copies `build\edrt.addon64` and `addon\shaders\*.hlsl` to the game directory; if a target already exists, backs it up as `.bak` first; **explicitly refuses** any operation that deletes `d3d11.dll` / `dxgi.dll`.

- [ ] **Step 4: In-game acceptance**

Start the game, then after exiting:
```powershell
Select-String -Path 'D:\...\elite-dangerous-odyssey-64\ReShade.log' -Pattern 'EDRT'
```
Expected: two lines appear -- `Registered add-on "EDRT motion blur" ... using ReShade API version 20` and `EDRT: addon loaded, api v20`.

- [ ] **Step 5: Commit** -- `feat: reshade add-on skeleton`

---

### Task 7: Runtime discovery of scene depth and scene color

**Files:**
- Create: `edrt/addon/src/frame_tracking.cpp` + `frame_tracking.hpp`
- Modify: `edrt/addon/src/main.cpp` (register the bind events)

**Interfaces:**
- Consumes: `edrt::is_scene_depth`, `edrt::TargetDesc`
- Produces:
```cpp
namespace edrt {
struct SceneTargets { uint64_t depth; uint64_t color; int width, height; bool ready; };
void on_bind_targets(reshade::api::command_list*, reshade::api::resource_view rtv, reshade::api::resource_view dsv);
const SceneTargets& scene_targets();
}
```

- [ ] **Step 1: Implement**

`on_bind_targets` looks up the resource description, fills `TargetDesc`, and feeds it to `is_scene_depth`; on a hit it records `depth` and the 4th color target of the same size (EDAA records RT3 = HDR scene color). At most once per frame; when the state changes, log one line: `EDRT: scene target %dx%d depth=%016llx color=%016llx`.

**Also write a self-check report when add-on initialization completes** (written once, to `ReShade.log`): add-on version, ReShade API version, current backbuffer size and format, all detected depth candidates (size/format/sample count/whether judged as the scene), whether the latest frame's camera matrix is valid, whether `edrt.cfg` exists and its summary. The point is to get all diagnostic information back from one launch, avoiding "try once, guess once".

- [ ] **Step 2: In-game acceptance**

Enter and leave a station, switch to on-foot, and open the map once each, then:
```powershell
Select-String -Path '...\ReShade.log' -Pattern 'EDRT: scene target'
```
Expected: at least one line, the size is 1920x1080 (or the render size after SSAA), and no new wrong-size target appears in map/menu scenes.

- [ ] **Step 3: Commit** -- `feat: find scene depth and HDR color target`

---

### Task 8: Velocity pass and debug visualization

**Files:**
- Create: `edrt/addon/src/passes.cpp` + `passes.hpp`, `edrt/addon/src/resources.cpp`
- Create: `edrt/addon/shaders/edrt_motion.hlsl`
- Modify: `edrt/addon/src/main.cpp` (insert the passes before Present, after the scene target hits)

**Interfaces:**
- Consumes: `edrt::velocity_px`, `edrt::view_position`, `SceneTargets`
- Produces: a half-resolution `R16G16_FLOAT` velocity texture; in debug mode, `velocity/128` is drawn back to the backbuffer as `0.5+0.5*v`.
- Produces: `bool edrt::shader_stamp_changed(uint64_t size, uint64_t mtime, uint64_t prev_size, uint64_t prev_mtime)` -- the hot reload change predicate, a pure function.

- [ ] **Step 1: Write the failing tests for the hot reload predicate**

Append to `edrt/tests/test_hash.cpp`:
```cpp
EDRT_TEST(stamp_unchanged)      // size and mtime both unchanged -> false
EDRT_TEST(stamp_size_changed)   // only size changed -> true
EDRT_TEST(stamp_mtime_changed)  // only mtime changed -> true
```

- [ ] **Step 2: Run and confirm failure** -> **implement** -> **run and confirm success**

- [ ] **Step 3: Implement the resource pool**

`resources.cpp`: build a cache keyed by `(width, height, format)`, reused across frames; on size change, destroy and recreate, and log it.

- [ ] **Step 4: Implement the velocity shader**

`edrt_motion.hlsl`: samples scene depth (`Texture2D<float>`), `ndc = depth * 2 - 1`, under reverse Z `view_z = near / ndc`, unprojects with the current uv, projects with the previous frame's matrix, and outputs `(uv_prev - uv_cur) * (W,H)`. Output `float2(0,0)` when depth ≥ 0.99999 or the matrix is invalid.

- [ ] **Step 5: Hook up HLSL hot reload**

Before every Present, take `size` and `mtime` of `addon/shaders/*.hlsl` and feed them to `shader_stamp_changed`; on change, recompile with `D3DCompile`; on failure keep the old pipeline and write the compiler errors to `ReShade.log` (rate-limited: the same error is reported only once). On success log one line `EDRT: reloaded edrt_motion.hlsl`.

- [ ] **Step 6: Debug visualization + in-game acceptance**

First put a debug switch in the panel that is forced on (`EDRT_DebugView = 1`). Enter the game and turn the helm:
Expected: the image shows red/green gradients changing with the direction of motion; at a complete stop the whole screen is neutral gray (velocity 0). Switching to the map interface shows no abnormally large color blocks.

- [ ] **Step 7: Hot reload acceptance (without restarting the game)**

While the game is running, change the velocity scale factor in `edrt_motion.hlsl` from 1.0 to 0.5 and save.
Expected: the image changes within a second and `ReShade.log` shows `EDRT: reloaded edrt_motion.hlsl`; then introduce a syntax error into the shader: the image keeps the old effect, the log has only one compile error, and nothing crashes.

- [ ] **Step 8: Commit** -- `feat: velocity pass with debug view and shader hot reload`

---

### Task 9: Self-ship mask

**Files:**
- Modify: `edrt/addon/shaders/edrt_motion.hlsl` (read the stencil)
- Modify: `edrt/addon/src/passes.cpp` (create the `X32_TYPELESS_G8X24_UINT` view)
- Test: `edrt/tests/test_velocity.cpp` (append one pure-function case)

**Interfaces:**
- Produces: `bool edrt::is_self_ship_mask(uint8_t stencil) { return (stencil & 0x80) != 0; }`

- [ ] **Step 1: Write the failing test**

```cpp
EDRT_TEST(self_ship_mask_bit)  // 0x80 -> true; 0x00 -> false; 0xFF -> true
```

- [ ] **Step 2: Run and confirm failure** -> **Step 3: Implement** -> **Step 4: Pass**

- [ ] **Step 5: In-game acceptance**

Turn the helm from the cockpit view; in the debug view: **the cockpit dashboard and canopy frame regions must stay neutral gray (no velocity)**, and only the scene outside the window changes color.

- [ ] **Step 6: Commit** -- `feat: self-ship stencil mask`

---

### Task 10: floral blur pass

**Files:**
- Create: `edrt/addon/shaders/edrt_blur.hlsl`
- Modify: `edrt/addon/src/passes.cpp`
- Modify: `edrt/addon/src/main.cpp` (move the insertion point to the resolve point before the HUD)

**Interfaces:**
- Consumes: the velocity texture, `edrt::compute_blur_params`
- Produces: the final image written back to the HDR scene color target.

- [ ] **Step 1: Implement the shader**

```hlsl
// Inputs: scene color, velocity texture; constants: stride(float2), taps(float), enabled(float)
// 1) velocity -> parameters are computed on the CPU side by compute_blur_params; the shader only samples
// 2) sRGB encode -> loop taps times sampling (uv + stride*i) -> average -> decode back to linear
// 3) when taps <= 0, return the original color directly
```
Sampling uses `SamplerState` linear filtering; edge sampling relies on clamp address mode.

- [ ] **Step 2: Insertion point**

Insert at the recognized "frame position where the cockpit HUD pixel shader is about to be bound"; if detection fails, skip the whole frame (fail-open) and log at most one line per second.

- [ ] **Step 3: In-game acceptance (A/B)**

Capture one on/off screenshot each for the same maneuver:
- Smear length about half of that frame's displacement
- No "multiple copies" staircase
- Static objects and cockpit instruments stay sharp
- After exiting, `ReShade.log` has no fail-open spam

- [ ] **Step 4: Commit** -- `feat: floral-style motion blur pass`

---

### Task 11: Settings panel and timing

**Files:**
- Modify: `edrt/addon/src/main.cpp` (`reshade::register_overlay` + `imgui`)
- Modify: `edrt/addon/src/passes.cpp` (timestamp queries)

**Interfaces:**
- Produces: panel items `Enabled`, `Strength`, `Debug view`, `Velocity resolution (1/2|1/1)`, `This effect's time (ms)`.

- [ ] **Step 1: Implement the panel**, with defaults matching the design: strength 1.0, debug view off, velocity resolution 1/2; also add a "Recompile HLSL" button to trigger hot reload manually (for retrying when hot reload fails).
- [ ] **Step 2: Implement timing**: one pair of timestamp queries for each of the two passes, displayed as an average.
- [ ] **Step 3: In-game acceptance**: the panel can change parameters and they take effect immediately; the timing reading stays stable at ≤ 1.0 ms.
- [ ] **Step 4: Commit** -- `feat: settings panel and gpu timing`

---

## Self-check

**Spec coverage**: design section 5 architecture -> Task 6/7/8/10; section 7 parameter mapping -> Task 3/10; section 8 v1-v3 -> Task 6/7/8/9/10; G3 budget -> Task 11's timing readout; G5 fail-open -> Task 4/7/10; the five Review Focus items land in Task 4 (NaN), Task 5 (size/aspect ratio), Task 3 (128px clamp), Task 10 (sRGB clamp), Task 2 (zero matrix) respectively.

**Not covered**: the design's "injection point detection reuses EDAA's HUD detection" only describes the behavior and has no unit test -- it is integration behavior, covered by the in-game acceptance in Task 10 Step 3.

**Type consistency**: the field names of `Camera`, `BlurParams`, `SceneTargets`, and `TargetDesc` match between producer and consumer.

**Scale**: this plan is about 300 lines and 11 tasks; the design document is about 220 lines. Task granularity corresponds to "a change that can be accepted independently in one go".
