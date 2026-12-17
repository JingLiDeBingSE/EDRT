# Elite Dangerous Screen-Space Ray Tracing System - Design Document

Date: 2026-12-08
Status: pending approval
Project path: `Desktop\Deepseek Harness\ED\edrt` (new, standalone git repository)

## 1. What to build

In Elite Dangerous: Odyssey, use ReShade to take over the current frame before Present, read the game's own depth buffer, reconstruct view-space positions and normals, and do screen-space ray marching to output contact shadows, indirect light, and specular reflections.

In one sentence: **give the image the look of "light spilling, light bouncing back, crevices getting darker"** without actually casting rays.

## 2. Why not real ray tracing

ED is a closed-source DX11 engine: it has no RT pipeline and no entry point for injecting ray intersection from outside. Real ray tracing has only two paths: change the engine (source not available), or export the scene data and rewrite the renderer yourself (equivalent to redoing the whole engine and asset pipeline). Neither is in scope.

There are two things that can be done from outside:

| | A Screen-space injection | B External full-frame processing |
|---|---|---|
| Can it change the game image | Yes, it modifies the frame before Present | No, it can only overlay a window or record the output |
| Input data | Color + depth buffer | Only SDR color, no depth/normals/materials |
| Capability limit | On-screen ray-march, geometrically consistent | Image inference; physically a guess |
| Latency | 0 | 2-5 frames |
| With existing injection | Conflict risk with EDHM's 3Dmigoto | No conflict |
| Reaching "looks better in the game" | Yes | No |

There is also a third hybrid route (the injector exports a G-buffer, an external process recomputes with CUDA/PyTorch and writes it back), but it is the heaviest engineering effort; it is not done this time and is left for consideration if the effect is reused in another game later.

**A is chosen** (the user decided on 2026-12-08). Reason: only A satisfies both "can change the game image" and "has geometric data". The final experience of B is watching another window, which does not meet the goal.

Also: this machine is an Intel Arc A750 with no CUDA, so the GPU inference ecosystem in route B is mostly unusable anyway, which rules it out further.

## 3. Goals / non-goals / anti-goals

### Goals

- **G1 Depth availability**: confirm ReShade can read ED's depth buffer and correctly invert reverse-Z depth into view-space distance.
- **G2 Performance**: at 1080p with a 60 fps cap, all passes of this system together cost ≤ 4 ms.
- **G3 Look**: AO and GI give a visible improvement, with no obvious haloing, screen-edge light leaks, or ghosting.
- **G4 Coexistence**: works alongside EDHM (3Dmigoto); if not, there must be a clear one-click way to switch, rather than making the user delete files by hand.
- **G5 Tunable**: parameters are exposed in the ReShade panel; changes hot-reload without restarting the game.

### Non-goals

- Real ray tracing, path tracing, BVH construction.
- VR. (ED's VR uses two-channel single-viewport rendering; ReShade is basically unusable in VR.)
- Changing materials, textures, or HUD coloring -- that is EDHM's turf and does not overlap.
- Building a general-purpose post-processing framework or distributing it to others.

### Anti-goals (counts as failure even if technically implemented)

- The image gets dirty or gray, or is globally too bright or too dark, and the user ends up turning it off.
- Frame rate drops below 45 fps and flying and combat feel worse.
- Every launch needs ini edits, file deletion, or manual reordering before it works.
- It only looks good in screenshots; in motion the light leaks and flickers.

## 4. Hard constraints (all from on-machine measurements, 2026-12-08)

| Item | Value |
|---|---|
| CPU | Intel Core i5-11600KF, 6C12T |
| GPU | Intel Arc A750 (driver 32.0.101.9175), 1080p |
| Frame rate cap | In-game VSync on, ED reports 60 Hz -> 16.6 ms budget per frame |
| Game version | Steam version, Odyssey only (`Products\elite-dangerous-odyssey-64`), no Legacy, exe dated 2026-10-24 |
| Existing injection | EDHM's 3Dmigoto **1.3.16** (`d3d11.dll`) + `d3dcompiler_47.dll` + `d3dx.ini` + `ShaderFixes\` + `EDHM-ini\` |
| Graphics settings | FOV 56.25, `StencilDump=false`, `TerrainCheckerboardRenderingEnabled=true` |
| HDR | ED does not support native HDR |
| Anti-cheat | No client-side anti-cheat; injection sits in a gray area of Frontier's terms, and the user is aware and accepts |

Three constraints that affect how it is implemented:

1. **3Dmigoto already occupies `d3d11.dll`**. ReShade must go through `dxgi.dll`. And 3Dmigoto 1.3.x with ReShade used to crash when installed together ([bo3b/3Dmigoto#98](https://github.com/bo3b/3Dmigoto/issues/98)); whether the current versions can coexist is unverified.
2. **ED uses reverse Z + an infinite far plane**, not logarithmic depth. The depth relation is `ndcDepth = near / viewZ`, the depth test is `GREATER_EQUAL`, and near is 0.025 m in the ship and 0.0675 m on foot (source: EDAA `docs/reverse-engineering.md` section 1.2, MIT license). ReShade's built-in linearization assumes ordinary perspective depth; using it directly computes positions wrong. An early version of this document wrongly recorded logarithmic depth; that has been corrected.
3. **Checkerboard rendering is on for terrain**. Terrain depth may be half resolution with holes; screen-space ray marching near terrain surfaces will show noise and light leaks, which need weight reduction or depth filtering. The EDAA documentation also records this configuration conflict and recommends "turn it off and test".
4. **Pure FX cannot get the camera matrices**. Camera data lives in the CPU-side memory of constant buffer `cb1`, which is `Map(WRITE_DISCARD)`-ed, and can only be read by an add-on in the Unmap event; and "which one is the main camera" is determined per frame by draw counts. A pure `.fx` fullscreen pass has neither kind of information. The only approximation available is to take the depth texture ReShade provides and reconstruct view-space positions with a hand-filled near/FOV.

## 5. Key unknowns (decide success or failure; must be hit first)

| ID | Unknown | Why it is fatal |
|---|---|---|
| U1 | Can ReShade get ED's depth buffer, and which resource does it get | If not, there is no plan A and everything is back to zero |
| U2 | Can pure ReShade FX get ED's depth directly (does ReShade's Generic Depth detection hit ED), and how to supply near/FOV when the projection matrix is unavailable | Only with depth is there a plan A; near/FOV determines whether view-space positions and the AO radius are computed correctly. Proven to change with the scene (section 4, constraints 2 and 4) |
| U3 | Can 3Dmigoto 1.3.16 and ReShade 6.x coexist | If the game crashes, there is nothing to deliver |
| U4 | How much does checkerboard terrain affect depth, **and is it actually on right now** | Decides whether terrain needs special handling or should simply be excluded |

**The known U4 contradiction**: `Settings.xml` has `TerrainCheckerboardRenderingEnabled=true`, while the same-named entry in `Custom.4.4.fxcfg` is `false`; both files were written to disk in the same second with opposite values. Which one the renderer actually reads is undecided and must be determined first in v0; if it is actually off, the whole terrain-specific part is dropped from the plan.

Each one must first be verified in the cheapest possible way; skipping ahead to writing the effect is not allowed. See section 8 v0 for how to verify.

## 6. Architecture (settled)

**No C++; everything is ReShade FX.** ReShade already handles injection, depth resources, the parameter panel, hot reload, and preset ordering; rebuilding them has no payoff. Only if access to the game's constant buffer is genuinely needed later (to get the projection matrix, or for accurate SSR) will an add-on be considered.

```
edrt/
  shaders/
    EdCommon.fxh      Shared: reverse-Z inversion, view-space reconstruction, normal reconstruction, parameters
    EdDepth.fxh       Depth -> view-space position / normal
    EdDebug.fx        Debug: linear depth grayscale, normal visualization, sample-count visualization
    EdAO.fx           Ambient occlusion (GTAO style)
    EdGI.fx           Screen-space indirect light (half-resolution ray-march + depth-aware upsampling)
    EdSSR.fx          Specular reflections (done last; may not be done)
  presets/
    edrt-low.ini      AO only
    edrt-high.ini     AO + GI
  tools/
    capture_ab.ps1    Calls EDAP's winshot.exe to capture A/B frames and compose comparison images
  docs/
    superpowers/specs/
    TEST-NOTES.md     v0 conclusions: whether each of U1-U4 holds
```

**Parameters** (exposed in the panel): `NearPlane`, `Fov`, `Aspect` (reverse-Z inversion and view-space reconstruction; store a few presets per scene), `AoRadius`, `AoIntensity`, `GiIntensity`, `SampleCount`, `RenderScale`.

**Dependency and license discipline** (settled after research; see `docs/PRIOR-ART.md`): depend only on `ReShade.fxh` (CC0) and `UIMask.fx` (MIT); algorithm references are the upstream MIT implementations Intel XeGTAO / AMD CACAO / AMD SSSR. qUINT (All rights reserved), AstrayFX (CC BY-ND), CRCGI (no license), and LumeniteFX (AGNYA) are read-only, never copied. EDAA is MIT; if we switch to an add-on later, its camera decoding part can be reused lawfully.

**Quality tiers**: Low = AO only, full resolution; High = AO + GI, GI at half resolution. Off by default; turn it on manually in the panel.

## 7. A few calls I made myself (the user can overrule)

1. **Write only `.fx` first, no C++.** If after v2 it turns out that switching presets manually per scene is too annoying, upgrade to an add-on per section 11 item 1 (reusing EDAA's MIT camera decoding), rather than carrying that cost now.
2. **v1 ships AO first, not GI.** AO is simple to implement and visibly pays off immediately, and it naturally validates normal reconstruction -- wrong normals make AO look wrong at a glance. GI comes after AO is stable.
3. **The project is a standalone `edrt/` repository**, not stuffed into EDAP. It has nothing to do with autopilot; the only shared piece is winshot for frame capture.
4. **The effect is off by default.** Everyday flying should not have its image changed by force.
5. **Three A/B baselines**: (1) as is (game AO on), (2) plus our AO, (3) game AO off + our AO. The first is the user's everyday state; the latter two prove the increment. Do not use the single "turn game AO off and look" baseline; that loses the reference.
6. **HUD acceptance criteria relaxed**: see the notes under v2 in section 8.

## 8. Stages and acceptance criteria

**v0 Scouting (target: half a day)**
Install official ReShade 6.x (`dxgi.dll`, with add-on support), pair it with the ready-made DisplayDepth and qUINT MXAO, and look in the game.
Produce `docs/TEST-NOTES.md`: whether U1 depth can be read, whether U2 grayscale changes correctly with distance, whether U3 crashes, whether U4 terrain depth is usable.
Criteria: all four get a definite yes/no; "probably works" is not allowed.

Four more things v0 must answer:

- **Does ReShade's Generic Depth hit ED**: install official ReShade and enable DisplayDepth. Is it black all over (no hit), or can you see scene grayscale (hit)? Is the hit resource the same size as the backbuffer (with SSAA in ED the two differ)?
- **Does reverse-Z inversion hold**: invert with `viewZ = near / ndcDepth` (near 0.025 in the ship, 0.0675 on foot), capture one depth-grayscale screenshot of a reference object at the same distance from the cockpit, on foot, in the SRV, in a station, and with the external camera, and compare whether the reconstructed distances agree; if they do not, record the measured near/FOV for each scene.
- **Which file decides terrain checkerboard**: change the terrain setting once in-game, exit, and compare which of `Settings.xml` and `Custom.4.4.fxcfg` was rewritten, to determine the effective file.
- **Actual state of the game's built-in AO and internal render scaling**: record the current values and visual impact of `AOQuality`, `UpscalingQuality`, `ResolutionSetting`.

**v1 Depth and normals**
Write `EdDepth.fxh` in-house.
Criteria: reconstructed positions do not curve when facing the ground/bulkhead; the normal visualization matches the actual orientation; noise is allowed in terrain regions but the whole patch must not jitter.

**v2 AO**
Criteria: cockpit corners, rail bases, and cargo hold walls show plausible darkening; no bright fringes (halo); cost ≤ 2 ms.
HUD and menus are not acceptance items. The 2D HUD has its own depth buffer, is drawn after the SSAA downsample, and is not in the scene depth we get (the pass table in EDAA `docs/reverse-engineering.md` section 3); cockpit holograms are hologram geometry and do not write depth. So the worry that "the HUD participates in AO" does not hold in the first place. Menus are 3D panels with geometry and will show up; that is accepted. If the menu must be absolutely excluded later, `UIMask.fx` (MIT) can be tried, but it is not a first-release goal.

**v3 GI**
Criteria: HUD indicator lights and directly lit star-facing surfaces tint adjacent dark areas; screen-edge light leaks can be tuned down to unnoticeable with parameters; no obvious flicker in dynamic scenes. Cumulative cost ≤ 4 ms.

**v4 Reflections (only if there is budget left)**
Criteria: screen-space reflections appear on the hull and cockpit glass, and do not misalign when turning.

Every stage must keep A/B screenshots and frame-time data, written into `docs/TEST-NOTES.md`.

## 9. Left to the builder to decide

- The specific AO algorithm (GTAO / HBAO / an in-house variant).
- The exact values for sample count, step count, radius, and downsample ratio.
- Parameter defaults and the exact thresholds for the quality tiers.
- File naming details and whether to add an English README.
- Which fixed camera positions to use as calibration references.

## 10. Risks and fallbacks

| Risk | Fallback |
|---|---|
| U3 crash: ReShade and 3Dmigoto cannot coexist | Provide a script that moves `d3d11.dll`/`d3dx.ini`/`ShaderFixes` into a `disabled/` subdirectory and moves them back afterwards; document the cost that HUD coloring stops working |
| Pure FX cannot get depth, or reverse-Z inversion fails in some scene | No depth: plan A ends; switch to B or give up. Inversion fails: store near/FOV presets per scene; if it still fails, upgrade to an add-on per section 11 item 1 |
| Arc driver compatibility problems with ReShade | Verify before writing the effect; if it does not work, switch ReShade versions or add-on builds |
| Performance does not reach 4 ms | Step down in order: GI half resolution -> fewer samples -> keep only AO |
| Terms-of-service risk | Injection + reading depth is closer to the gray-area edge than pure color grading; the user is aware; we do nothing that reads game memory |

## 11. Waiting for user confirmation

After the research, the original three questions narrowed to one real question; the other two are downgraded to small confirmations.

1. **Pure FX + manual presets, or go add-on now?** Research confirmed the camera matrices exist only in the CPU-side memory of `cb1` and change with the scene; pure FX cannot get them.
   - Pure FX: store a few sets of near/FOV per scene and switch manually on scene change. No C++, least work.
   - add-on: reuse EDAA's camera decoding (MIT) and recognize scenes automatically. It adds a C++ build and a ReShade add-on SDK dependency, and takes on the EDHM coexistence risk too.
   - I recommend pure FX first: build AO, answer "how annoying is manual switching really" with actual experience, then decide.
2. **Menus participating in AO: acceptable?** The 2D HUD is not in the depth we get (it has its own depth buffer, drawn after the downsample), but menus are 3D panels with geometry and will show up. If that is acceptable, sign off per the v2 criteria in section 8.
3. **Can EDHM's injection files be moved aside temporarily during testing?** See the fallback in section 10. If not acceptable, U3 is a hard go/no-go.

The first release implements AO (section 7 item 2); if you want it changed to GI or reflections, just say so.
