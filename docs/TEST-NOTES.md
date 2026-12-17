# Test Notes

Corresponding design: [Motion blur (floral look)](superpowers/specs/2026-12-08-ed-motion-blur-design.md)

## v0 coexistence and depth - passed (2026-12-08)

### Environment

| Item | Value |
|---|---|
| Game | Steam version of Odyssey, `D:\SteamLibrary\steamapps\common\Elite Dangerous\Products\elite-dangerous-odyssey-64\EliteDangerous64.exe` |
| ReShade | 6.8.0.2155, placed as `dxgi.dll` in the same directory as the game exe |
| Existing injection | EDHM's 3Dmigoto 1.3.16 (`d3d11.dll`) left as is, not moved |
| Third-party add-on | `UndoRedo.addon64` ("Undo/Redo by NotRayST" v1.1.0.0) is also loaded; its source is still to be confirmed |
| GPU | Intel Arc A750, driver 191.75 (verbatim from the ReShade log) |

### Conclusion

**1. ReShade really loads into the game.** `ReShade.log` has a full session:

```
Initializing crosire's ReShade version '6.8.0.2155' (64-bit) loaded from ...\dxgi.dll into ...\EliteDangerous64.exe
Installing delayed hooks for 'C:\Windows\system32\d3d11.dll'
Running on Intel(R) Arc(TM) A750 Graphics Driver 191.75.
SwapChain: 1920×1080 R8G8B8A8_UNORM BufferCount=2 Windowed=TRUE
```

**2. It coexists with 3Dmigoto and does not crash.** The two are layered along the chain: EDHM's `d3d11.dll` is a proxy that forwards to the system `d3d11.dll`; ReShade's hooks are installed at the system layer (the log line "Installing delayed hooks for 'C:\Windows\system32\d3d11.dll'"). This directly answers the third-layer risk in section 4.1: no conflict on this machine.

**3. The depth buffer can be fetched.** The `DisplayDepth` preset takes effect and the image takes the standard split-screen form: the left half is colorized depth, the right half is linearized grayscale, and the grayscale changes correctly with distance (the cockpit floor nearby is the darkest, the station walls far away are lighter). Screenshots are archived in session 2026-12-08.

### Performance baseline measured along the way

The monitoring bar in the screenshot: **FPS 121, GPU 92%, VRAM 6.6/7.9 GB, CPU 50%/166%, GPU clock 4.61 GHz**.

Two constraints on the design:

- The GPU is already at 92%, so the motion blur pass must be extremely cheap (half resolution, capped taps, no extra fullscreen pass).
- Only about 1.3 GB of VRAM is free; the velocity texture and intermediate targets cannot casually be allocated at full resolution with multiple buffers.

### Incidental findings

`RESHADE_DEPTH_INPUT_IS_REVERSED=1` and `RESHADE_DEPTH_INPUT_IS_LOGARITHMIC=0` in `ReShade.ini` were written automatically by ReShade, consistent with EDAA's reverse-engineering conclusion (reverse Z + infinite far plane). This is confirmation from a second independent source.

### Not verified

- Bringing up the overlay with the End key: `KeyOverlay=35` has been set, but this screenshot came from the preset taking effect automatically; the key was not actually pressed and verified.
- Whether the depth grayscale is strictly linear at long range: `RESHADE_DEPTH_LINEARIZATION_FAR_PLANE=1000` is a guess; ED's far plane is infinite. This does not affect the add-on route (we compute position with the real matrix from `cb1`), but it does affect judgment when using ReShade's built-in depth for temporary debugging later.
