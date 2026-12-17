# Prior-Art Survey: Screen-Space Ray Tracing (Elite Dangerous)

Date: 2026-12-08
Purpose: before finalizing the design, go through what already exists so we do not reinvent it or step on license pitfalls.
Corresponding design document: [2026-12-08-ed-screen-space-rt-design.md](superpowers/specs/2026-12-08-ed-screen-space-rt-design.md)

## 1. Conclusions

Three sentences:

1. **ED's depth and camera have already been mapped out by EDAA**, and it is MIT licensed, so it can be read directly and reused lawfully later. This saves us the most expensive reverse-engineering work.
2. **Pure ReShade FX cannot get the camera matrices**; only an add-on reading the constant buffer can. Pure FX that wants correct positions and normals can only fill in near/FOV by hand, and those two values really do change with the scene.
3. **There is no open-source AO/GI implementation that can be taken as a dependency directly**. The closest-looking one, qUINT, is no longer under an open-source license; the only things that can be safely reused are the upstream MIT implementations (Intel XeGTAO, AMD CACAO/SSSR) and crosire's CC0 base headers.

## 2. ED side: EDAA reverse-engineering material

Repository [Siegfried-Origin/EDAA](https://github.com/Siegfried-Origin/EDAA), MIT (`Copyright (c) 2026 Siegfried Origin`). It is a TAA/DLSS/XeSS project, but to build TAA it mapped out ED's depth and camera completely; the documentation is under `docs/`.

### Depth buffer

| Item | Value | Source |
|---|---|---|
| Format | `D32_FLOAT_S8X24_UINT` (with stencil; recorded in the pass table as `D32S8`) | `docs/reverse-engineering.md` section 1.2 |
| Depth convention | Reverse Z + **infinite far plane**, `ndcDepth = near / viewZ` | Same |
| Depth test | `GREATER_EQUAL` | Same |
| near | 0.025 m in the ship; 0.0675 m on foot | Same, sections 1.2 / 4.1 |
| Verification method | `tools/rd_check_depth.py`, cross-validated to 4 significant digits | Same, section 6 |

Depth follows the **render resolution**, not the display resolution: EDAA's capture settings are display 2560x1440, `SSAAMultiplier=1.5`, internal resolution 3840x2160, finally downsampled to the backbuffer.

### Camera matrices

- Locating method: offline RenderDoc capture; slide a 4x4 window over the constant buffer and recognize the "shape of a perspective projection matrix" (mostly 0, one ±1, `sx/sy > 0`), then derive near/far, reverse Z, infinite far, FOV, aspect ratio, and handedness from the decomposed `a,b`.
- **Location: the CPU-side memory of `cb1`.** An add-on listens to `map_buffer_region` / `unmap_buffer_region` / `update_buffer_region` to read it; it is `Map(WRITE_DISCARD)`-ed multiple times per frame (once per shadow view, once for the main camera batch, once for the HUD).
- **"Which one is the main camera" is determined statistically**: by how many draws that camera issued to the scene depth target in this frame, taking the largest. A pure FX fullscreen pass has no draw count.
- **Indeed changes with the scene**: for the on-foot first-person body/weapon, near is 0.0675 and the FOV is narrower; station interiors are rendered in ship-local coordinates; the SRV has unrelated matrices at `c192-c195`; the free camera, menus, loading, and lens distortion each behave differently.
- **Untrustworthy cases**: `c189`, `c192-c199` are all zero in the actual game (what RenderDoc shows are stale shadow copies); the whole group is zero in the main menu; the galaxy map has no main perspective camera and the depth is completely empty; the Alt+F10 high-resolution screenshot is an off-axis tiled projection whose parameters are completely different from regular frames.

### HUD and UI

- The cockpit holograms/HUD are diegetic, drawn in the main HDR pass with the main camera, and **do not write depth**.
- The 2D HUD overlay is drawn last and **has its own depth** (`D32S8` 2560x1440); it sits after the SSAA downsample, at backbuffer size.

What this means for us: **the scene depth we get already has no 2D HUD in it**, so the worry that "the HUD participates in AO" basically does not hold. Menus, however, are 3D panels with geometry, so they will show up.

### Terrain checkerboard

The EDAA documentation records the same contradiction: on in `Settings.xml`, off in `Custom.4.4.fxcfg`, and it recommends "turn it off and test". This matches our judgment in design document section 5 U4; a v0 on-device test is still needed.

## 3. Open-source shader ecosystem and licenses

### Summary table

| Project | License (basis) | AO / GI / SSR | Usable as a dependency? |
|---|---|---|---|
| [qUINT](https://github.com/martymcmodding/qUINT) | **All rights reserved** (stated explicitly in the README and at the top of every .fx) | MXAO (AO + SSDO-like one-bounce), SSR | ❌ Read only |
| [AstrayFX](https://github.com/BlueSkyDefender/AstrayFX) | Per-file **CC BY-ND 4.0** | RadiantGI (indirect light + SSS), GloomAO (SSDO + basic GI) | ❌ No derivatives |
| [BarbatosAWLS/Reshade-Shaders](https://github.com/BarbatosAWLS/Reshade-Shaders) | No LICENSE in the repository, per-file MIT; **the optical-flow part is derived from CC-BY-NC/AGNYA upstream, license not clarified** | BaBa_GI, XeGTAO port, MiAO (CACAO-derived), SSR | ⚠️ Partly usable; don't touch the optical-flow part |
| [crosire/reshade-shaders](https://github.com/crosire/reshade-shaders) | Per-file: `ReShade.fxh` CC0-1.0, `UIMask.fx` MIT | **No AO/GI/SSR**, only the base | ✅ Should use |
| [Prod80-ReShade-Repository](https://github.com/prod80/Prod80-ReShade-Repository) | MIT | No AO/GI/SSR, purely color grading | ✅ But unrelated to the goal |
| [CRCGI](https://github.com/FlibbertigibbetLollygagger/CRCGI-Compensated-Radiance-Cascade-SSGI) | **Not declared** (the code directory name says "Pre release source code for inspection") | radiance cascade SSGI + CTAO | ❌ Read only |
| [LumeniteFX](https://github.com/umar-afzaal/LumeniteFX) | AGNYA License (no redistribution, no commercial use, authorization required to merge into another project) | LSGI, LSAO, PocketAO, SSSR | ❌ |

### Two easily confused points

**qUINT is not under a CC license.** Before commit `2173bdb` on 2020-04-24 the header said `CC BY-NC-ND 3.0`; that commit changed it to `All rights reserved`. The many online claims that "qUINT is CC BY-NC-ND" quote the old version and are not valid for the current code. Even under the old license, ND forbids distributing modified versions.

**AstrayFX is CC BY-ND, not a license you can borrow code from.** ND allows verbatim redistribution with attribution; moving its code into your own project creates a derivative work, which is explicitly forbidden. Only the ideas can be read (for example the Bunnell disk-to-disk radiance transfer paper it cites).

### Upstream that can be lawfully reused

| Upstream | Content | License |
|---|---|---|
| [Intel XeGTAO](https://github.com/GameTechDev/XeGTAO) | GTAO reference implementation (archived) | MIT |
| [AMD FidelityFX CACAO](https://github.com/GPUOpen-Effects/FidelityFX-CACAO) | AO with denoising | MIT-style |
| [AMD FidelityFX SSSR](https://github.com/GPUOpen-Effects/FidelityFX-SSSR) | Screen-space reflection reference implementation | MIT-style |
| `ReShade.fxh` from [crosire/reshade-shaders](https://github.com/crosire/reshade-shaders) | Depth conventions, reverse-Z flag (`RESHADE_DEPTH_INPUT_IS_REVERSED`), linearization far plane | CC0 |
| `UIMask.fx` from the same repository | Using depth for UI masking | MIT |

## 4. Impact on the design

### Facts that changed

- The original design document's section 4 statement that "ED uses a logarithmic depth buffer" is wrong; it has been corrected to reverse Z + infinite far plane. That error came from a player's speculation in a community thread (MXAO has to be rolled back to an old version to stop flickering); the actual root cause was that reverse Z was not being inverted correctly.
- The reason for dropping HUD from the acceptance items got stronger: it is not "naturally excluded by depth"; the 2D HUD was never in the depth we get.
- The checkerboard terrain configuration contradiction is independently confirmed by EDAA; we did not misread the files.

### Technical direction that changed

- **No more in-house AO algorithm.** Take Intel XeGTAO's (MIT) reference implementation and write our own ReShade glue layer. That is faster than deriving from formulas ourselves, and the license is clean.
- **Only two dependencies are allowed**: `ReShade.fxh` (CC0) and `UIMask.fx` (MIT, if the menu mask is actually done).
- **qUINT / AstrayFX / CRCGI / LumeniteFX are read-only**, used to understand sampling layouts, sky clipping, and half-resolution strategies; no code is copied.

### Newly opened decision

For the fact that pure FX cannot get the camera matrices, there is now a complete chain of alternatives:

1. **Pure FX + manual presets**: store a few sets of near/FOV per scene and switch manually when the scene changes. Cheap, no C++.
2. **Go add-on**: reuse EDAA's camera decoding (MIT) and recognize scenes automatically. It adds a C++ build and a ReShade add-on SDK dependency, and shares the coexistence risk with EDHM's 3Dmigoto.
3. **Pure FX first, add-on later if it gets annoying**: treat 1 as the first phase and 2 as a future upgrade.

I lean toward 3. The AO effect does not need an exact metric radius to be visible; first make the image better and answer "how annoying is manual switching really" with actual experience, then decide whether to take on C++ for it.
