# ED Motion Blur (floral Look) Design Document

Date: 2026-12-08
Status: pending approval
Project path: `Desktop\Deepseek Harness\ED\edrt`
Earlier documents: [PRIOR-ART.md](../../PRIOR-ART.md), [Screen-space ray tracing design](2026-12-08-ed-screen-space-rt-design.md)

## 1. What to build

Build a motion blur for Elite Dangerous: Odyssey whose look matches [floral](https://github.com/JingLiDeBingSE/floral) (MIT, 2D music player):

- **Equal-weight box average** along each pixel's true displacement direction
- Blur length = this frame's screen displacement * **0.5** (180-degree shutter)
- Tap spacing about **1 pixel**, `taps = clamp(ceil(length), 1, 64)`
- Length cap **128 px**; beyond that the whole vector is shortened
- Displacement < 0.5 px is skipped entirely
- **Pixels with zero velocity are not blurred at all**; static objects stay sharp
- It ends the same frame the motion stops: no trailing persistence, no temporal accumulation

## 2. Why the add-on route (the user chose C on 2026-12-08)

Pure ReShade `.fx` cannot get per-pixel velocity. Three routes:

| | A Global directional blur | B Velocity estimated from history frames | C add-on true motion vectors |
|---|---|---|---|
| Data source | Hotkey/parameters | Frame-difference estimate | Camera matrices + object displacement |
| Straight-line flight | Looks right | Close enough | Looks right |
| Turning/rolling/strafing | All wrong | Very noisy; easily smears ghosting | Correct |
| Zero blur on static objects | Cannot do | Cannot do | Satisfied by construction |
| Cost | Lowest | Medium | High (C++) |

The decisive reason for C is that the floral look assumes "static things are never blurred". It achieves that by "blurring only the motion content layer"; the 3D equivalent is "blur only pixels with non-zero velocity", which requires per-pixel velocity.

And ED's motion vectors do not need to be reverse-engineered by us: EDAA has already shown they are encoded in the **stencil bits** of the scene depth (`docs/motion-vectors.md`, MIT). That is ready-made.

## 3. Goals / non-goals / anti-goals

### Goals

- **G1 Correct direction**: when turning, rolling, or accelerating, the smear direction matches the real motion and must not be reversed.
- **G2 Clean when static**: zero blur on static objects; the 2D HUD does not take part (it has its own depth, is drawn after the downsample, and is not in scene color to begin with).
- **G3 Cost**: this effect alone ≤ 1.0 ms, and it must leave headroom for later effects (see the budget table below).
- **G6 Extensible**: the architecture must not eat the whole frame budget. AO and GI will be added later; this effect's resources and pass structure must be reusable rather than a self-contained island.

### Performance budget (the user explicitly asked for headroom on 2026-12-08)

v0 measured baseline: 121 fps -> frame time **8.26 ms**, GPU already at 92% (about 7.6 ms).

| Item | Budget | Status |
|---|---|---|
| Motion blur (this project) | ≤ 1.0 ms | To implement |
| Later AO | ≤ 2.0 ms | Planned |
| Later GI | ≤ 3.0 ms | Planned |
| Reserved headroom | ≥ 2.0 ms | Must be kept |

Hard constraints for the implementation:

1. **The pass count is fixed at 2** (velocity texture + blur); tuning parameters must not add passes.
2. **The velocity texture and intermediate targets start at half resolution**; full resolution may only be an option, never the default.
3. **Intermediate targets are reused across frames**; creating/destroying textures every frame is not allowed.
4. **No extra backbuffer copies**; the game's built-in post-processing chain is not touched.
5. Every effect (including later ones) must be individually toggleable and individually timed, to keep the books easy to check.
- **G4 Parameters comparable**: panel parameters map one-to-one to floral constants, so changing parameters can reproduce the same look.
- **G5 Failures visible**: when data cannot be obtained, output a clean image and state it clearly in the log; never output garbage.

### Non-goals

- AO / GI / screen-space ray tracing (a separate document).
- VR.
- Replacing any image system other than the game's built-in motion blur.

### Anti-goals (counts as failure even if implemented)

- The smear direction is reversed.
- The image slightly jitters or buzzes when static.
- Edges show a "multiple copies" staircase (caused by tap spacing being too large).
- The blur smears the HUD along, or dirties the static background.
- Frame rate drops below 45 fps.

## 4. Key facts (measured / researched)

| Item | Value | Source |
|---|---|---|
| Rendering API | DX11 only, no DX12/Vulkan backend | The game itself |
| Depth format | `D32_FLOAT_S8X24_UINT` | EDAA `reverse-engineering.md` section 1.2 |
| Depth convention | Reverse Z + infinite far plane, `ndcDepth = near / viewZ`, `GREATER_EQUAL` | Same |
| near | 0.025 m in the ship, 0.0675 m on foot | Same |
| Motion vectors | Per-object displacement is encoded in the scene depth's stencil bits; `0x80` = no motion | EDAA `motion-vectors.md` section 2 |
| Camera matrices | CPU-side memory of `cb1`, read on Map/Unmap; the main camera is decided by draw count | EDAA `addon.md` section 1 |
| Resolution | Depth follows render resolution, not display resolution (different under SSAA) | EDAA `reverse-engineering.md` section 3 |
| ReShade | 6.8 add-on build installed: `dxgi.dll` + `ReShade.ini` | Measured on this machine 2026-12-08 |
| Depth detection | `ReShade.ini` auto-writes `RESHADE_DEPTH_INPUT_IS_REVERSED=1`, `LOGARITHMIC=0` | Same |
| Existing injection | EDHM 3Dmigoto 1.3.16 occupies `d3d11.dll`, untouched | Same |
| Game's built-in motion blur | **Currently on** (`BlurEnabled=true` in `Custom.4.4.fxcfg`); it will stack with this effect | Measured on this machine |
| Render resolution | SSAA multiplier 1.0 -> render resolution = display resolution = 1920x1080 | Measured on this machine |
| Has ReShade actually run | **No evidence**. `ReShade.log` is still the template text the installer left; there is no session record | Measured on this machine |
| Where cockpit holograms are drawn | Inside the main HDR pass, with the main camera, **not writing depth** | EDAA `reverse-engineering.md` sections 3, 4.5 |
| Reprojection error of own-ship geometry | At 3 m it equals a velocity error of 8 m/frame, the most conspicuous part of the image | EDAA `reverse-engineering.md` section 5 |
| Self-ship mask | Scene depth stencil bit `0x80` = own ship/no motion | EDAA `motion-vectors.md` section 2 |

## 4.1 Conflict mechanism with EDHM (measured on this machine 2026-12-08)

The conflict is not a one-liner; it has three layers, in decreasing order of evidence strength.

**Layer one: predicate hashes are replaced (one confirmed).**
EDHM's `d3dx.ini` includes 6 configs; **40** `[ShaderOverride]` entries actually take effect, all of them replacing game shaders exactly by `hash = <16 hex digits>`. Collecting every `hash=` across all include levels and intersecting with the 12 predicate hashes EDAA uses:

```
OVERLAP: 723db111682fbc7b   <- EDAA's "map interface" marker PS, actively replaced by EDHM
no:      b4523c39a461fd35   <- cockpit HUD PS (injection point predicate)
no:      d7e5ff175bc127a8   <- map PS
no:      f5938f31368af521   <- map PS
```

Conclusion: **as soon as our predicate hash enters EDHM's replacement table, the bytecode hash the system reads changes and the predicate necessarily stops matching.** The HUD predicate used at the injection point is currently not in the table, so it is safe; the map predicate has been replaced, but the map interface should not be blurred anyway, so the impact is manageable.

**Layer two: a file existing in ShaderFixes does not mean it takes effect.**
`ShaderFixes\b4523c39a461fd35-ps.txt` (48 KB) exists, but there is no corresponding override entry; it is a dump left over from EDHM's shader hunting during development. Of 73 files only 40 actually take effect. So "seeing the file and assuming it is replaced" is a wrong criterion -- you must check `hash=` in the ini.

**Layer three: two injectors competing for the same device (unverified).**
3Dmigoto injects via a `d3d11.dll` proxy, ReShade injects via `dxgi.dll` + a device vtable detour, and both install hooks on the same D3D11 device. Historically, installing 3Dmigoto 1.3.x together with ReShade 3.x crashed ([bo3b/3Dmigoto#98](https://github.com/bo3b/3Dmigoto/issues/98)). There is no evidence on this machine yet: `ReShade.log` has no session record.

One more category to test: 3Dmigoto overrides can hijack textures (for example `checktextureoverride = ps-t5`), replacing resources by binding slot. Our pass binds its own textures, so in theory there is no conflict, but this kind of mechanism by nature meddles in other people's draws, so it belongs to the must-test category.

**So the v0 order is**: first do not touch EDHM; start the game directly and see whether ReShade loads and whether it crashes; if it crashes, take the move-aside fallback in section 10. Predicate hash selection must also avoid EDHM's replacement table (new constraint from v1: any newly added predicate hash must first be checked against EDHM's `hash=` list).

## 5. Architecture

```
edrt/
  addon/
    src/
      main.cpp          add-on registration, UI, toggles, parameters
      frame_tracking    find the scene depth and scene color targets
      camera            decode current/previous frame camera matrices from cb1
      motion            per-pixel velocity texture
      blur              box filter pass
    shaders/
      edrt_motion.hlsl  depth + previous/current matrices -> pixel displacement
      edrt_blur.hlsl    the same box filter as floral
  docs/
  build.ps1 / CMakeLists.txt
```

**Injection point: the main HDR scene target, before the batch of cockpit hologram/HUD draws.**

Why not the backbuffer: cockpit holograms are drawn in the main HDR pass and do not write depth. If we waited until the backbuffer, they would get the background's velocity and the instruments would smear when turning the helm. The cockpit is ED's main view; blurring it is anti-goal number four. The price is having to detect the resolve point (exposure downsample marker, HUD pixel shader hash, two fallbacks: no bloom / on-foot, waiting two frames for the main camera); this part reuses EDAA's `frame_tracking.cpp` judgment logic directly.

Data flow (per frame):

1. In the `bind_render_targets_and_depth_stencil` event, identify the scene depth and HDR scene color (criteria follow EDAA: depth is `texture_2d`, not multisampled, several same-size real color targets are bound at the same time, aspect ratio matches the backbuffer, take the largest of multiple candidates).
2. Read `cb1` in `unmap_buffer_region`, decode the current frame's viewProj, and keep the previous frame's.
3. Get the scene depth's **stencil plane** (`X32_TYPELESS_G8X24_UINT` view) and extract the self-ship mask `0x80`.
4. **pass 1**: reconstruct the view-space position from the current depth, project it back to the previous frame's UV with the previous frame's matrix, `velocity = (prevUV - curUV) * render resolution` (in pixels); velocity is forced to 0 for pixels matching the mask.
5. **pass 2**: equal-weight box average along velocity using the floral parameters. Pixels with zero velocity are output as is.
6. Write the result back to the HDR scene target; the HUD and holograms are then drawn on top as usual.

## 6. Reuse boundary (licenses)

EDAA is MIT (`Copyright (c) 2026 Siegfried Origin`); modification and distribution are allowed as long as the copyright notice is kept. Reused:

- `decode_camera` in `camera.cpp` (matrix shape check + deriving near/far/FOV)
- the Map/Unmap listeners in `camera_tracker.cpp`
- the scene target identification criteria in `frame_tracking.cpp`
- the stencil bit rules in `motion-vectors.md`

**Not reused**: its DLSS / XeSS / TAA code (different licenses too: the DLSS SDK may only be distributed with the application, and XeSS is an Intel license).

## 7. floral parameter mapping

| floral | Ours | Notes |
|---|---|---|
| `SHUTTER = 0.5` | `BlurShutter = 0.5` | Blur length = displacement * shutter |
| `BLUR_MAX_TAPS = 64` | Same | Tap count cap |
| `taps = clamp(ceil(len), 1, 64)` | Same | About one tap per pixel |
| `stride = vector / taps` | Same | Spacing > 2px shows copies |
| Max length 128 px (`2 * MAX_TAPS`) | Same | Beyond that, shorten the whole vector; do not cut the tail |
| Displacement < 0.5px skipped | Same | Saves performance and avoids subpixel jitter |
| All weights `1/taps` | Same | Equal weight, no exponential falloff |
| Blur only the motion content layer | Pixels with zero velocity are output as is | Equivalent implementation |
| Bilinear sampling | Same | Soft edge at the ends about 1px |
| No luminance add, no color shift | Same | Only averaging |
| Average in sRGB space (Direct2D output semantics) | In the shader, encode to sRGB first, then average, then decode back to linear | We work on an HDR linear target; averaging directly comes out too bright and drifts further from the floral look |

## 6.5 Reuse boundary addendum: the self-ship mask is mandatory

Geometry close to the camera, such as cockpit instruments, canopy frame, and SRV interior: reprojecting by camera velocity alone gives them the "background's velocity". EDAA measured this error at 3 m to equal 8 m/frame and notes that it is the most conspicuous part of the image.

So the self-ship mask is not optional; it is a precondition for G2: it was moved up from the originally planned v4 to v2 and is implemented with scene depth stencil bit `0x80`.

## 8. Stages and acceptance

**v0 Coexistence and depth (blocking item; run this first)**
Precondition: turn off the game's built-in motion blur. Then start the game and check two things:
1. Whether ReShade actually loads (right now `ReShade.log` is still the installer template with no session record, so it is effectively unverified).
2. Whether 3Dmigoto and ReShade coexisting crashes the game.
Criteria: a session record appears in `ReShade.log`; DisplayDepth shows grayscale that changes with distance; the game does not crash. All three need a definite conclusion; "probably works" is not allowed.
Write the results into `docs/TEST-NOTES.md`.

**v1 add-on skeleton**
The add-on can be loaded by ReShade, recognizes scene depth and scene color, and can overlay a block of debug output on the image.
Criteria: our load record appears in the ReShade log; a recognizable debug color block appears in the game; the recognized target sizes and formats are visible in the log.

**v2 resolve point + self-ship mask + camera velocity**
Implement injection point detection (reusing EDAA's HUD detection and fallback logic), the stencil-bit self-ship mask, and previous/current frame matrix projection; output velocity visualization.
Criteria: when turning, the velocity direction matches the image flow; at a complete stop the whole screen is black; **the cockpit dashboard region is always black** (the mask works); the direction is still correct after switching ship -> on foot.

**v3 The blur itself**
Hook up all the parameters from section 7 and average in the sRGB domain.
Criteria: A/B screenshots -- smear length is about half the frame's displacement; no multiple copies; zero blur on static objects and the cockpit; cost ≤ 2 ms.

**v4 cancelled.** The originally planned "per-target-ship smear" is dropped based on EDAA's measured evidence: the stencil bits only give the self-ship mask, not per-object velocity; doing it for real would require re-issuing draws, reverse-engineering the vertex format, and matching transforms across frames, while EDAA measured other ships and NPCs on screen moving less than 1 pixel per frame, producing no visible smear. The project ends at v3.

Keep A/B screenshots and frame-time data for every stage, written into `docs/TEST-NOTES.md`.

## 9. Left to the builder

- Whether to trim the add-on skeleton from EDAA or start from the ReShade official example.
- The velocity texture format (`R16G16_FLOAT` or `R32G32_FLOAT`).
- The exact half-resolution scale (1/2 is already the default; try 1/2 or 1/1.5).
- How to measure each effect's GPU time (timestamp queries or Present-interval statistics), and how to show it on the panel.
- Parameter defaults and how the per-stage toggles are organized; and coexistence with the installed `UndoRedo.addon64` -- it handles overlay undo, so do not fight it for hotkeys or change the same ReShade settings.
- What to do when `cb1` offsets change on a version upgrade (ED may move them with every major version).

## 10. Risks and fallbacks

| Risk | Fallback |
|---|---|
| 3Dmigoto and ReShade add-on crash when coexisting | A script backs up and moves away EDHM's `d3d11.dll`/`d3dx.ini`/`ShaderFixes`, and restores them after testing; the cost is that HUD coloring stops working temporarily |
| resolve point detection stops working after a version update | All criteria are centralized in one place, `frame_tracking`; on failure, fail open to no blur and log it; after an ED major update, rerun the v2 visualization check |
| `cb1` decoding fails on scene changes/version updates | If decoding fails, skip that frame, fail open to a clean image, and log it; never output garbage |
| add-on pass cost on Arc A750 | Half resolution + cap taps + provide a "camera only" tier |
| Stacking with the game's built-in motion blur is too heavy | The document recommends turning off in-game motion blur; the panel offers an overall strength attenuation |
| With only camera velocity, relative object motion is not blurred | v4 adds the stencil bits |
| Terms-of-service risk | Injection + reading constant buffers + reading stencil bits goes deeper than pure color grading; personal use only, not published |

## 11. Waiting for user confirmation

1. **Can EDHM's injection files be moved aside temporarily during testing?** Blocks v1: `dxgi.dll` and `d3d11.dll` currently coexist, but nobody has verified they can run together, and `ReShade.log` does not even contain one session record. If touching the EDHM directory is not acceptable, the coexistence test becomes a hard gate: if it crashes, the whole add-on route ends.
2. **Who turns off the game's built-in motion blur.** It is on right now. I can edit `BlurEnabled=false` in `Custom.4.4.fxcfg` directly (backing up the original file first), or you can turn it off in the game settings. The former is fast and reversible; the latter does not touch game files.
3. **The cockpit must stay sharp** (already written into the anti-goals; the self-ship mask was moved up to v2). If you think a slightly blurry cockpit is acceptable, that would save the whole stencil-bit reading block; say so and I will change it.
