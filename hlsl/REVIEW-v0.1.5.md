# Source audit: 0.1.5 alpha

Reviewed commit: `f16ae1cb318f6f5426125510ada3c6bcdf896253`, branch `larpfg-hlsl` only.
Scope: all 18 tracked HLSL project/workflow files at this commit, including native engine, HLSL, shader compilation and reference harness, GPU timer, capture frame ownership, Rust FFI/capture/pacing/UI/logging, packaging and README. Source review complete; physical GPU testing remains outstanding.

## Findings corrected in 0.1.5.1

| Severity | Finding | Correction |
|---|---|---|
| High (performance) | After acquiring a waitable swap-chain slot, `DXGI_ERROR_WAS_STILL_DRAWING` caused each retry of a pending frame to enqueue another full-resolution back-buffer copy. | Unique presentation tickets for midpoint/real slots; retain the prepared back buffer on a busy retry, invalidate when superseded, hidden/reset, or Present completes. Pure C++ state regression covers repeated retries and invalidation. |
| Medium (pacing) | Synchronous logfile metadata, rotation, and writes ran on the output thread once per second. Outside the capture lock, but still a potential output stall. | Bounded nonblocking diagnostic queue (128 records), separate disk writer, overload accounting, bounded drain only after capture stops. Unit tests cover nonblocking overload and single-line records. |

## Inspected components

- Capture/ownership/FFI: producer owns bounded six-slot GPU texture pool; immediate-context commands serialized; pending event and reference count guard reuse; no live staging texture or frame Map. The unused shared-frame header is not on the live path.
- Flow/warp: descriptor resources, coarse/fine search, global candidate cost and bounds, median confidence, scene gate, backward sampling and resource binding reviewed. No claims of reliable recognition of HUD, rotation, or complex occlusion.
- Scheduling/presentation: bounded latest-frame handoff, midpoint deadline, real-frame priority, focus loss, GPU busy handling, composition/overlay, waitable object and timing sampling reviewed. CI cannot exercise a physical monitor or real game.
- Build/testing: compile all shaders ahead of time, WARP reference comparison, Rust tests, package EXE/DLL/README. No RIFE model download. Cargo.lock is not currently checked in; dependency reproduction deserves a later build-focused change.

## Evidence for original 0.1.5

[Successful Windows Actions run 49262101031](https://github.com/biciciarda0-lgtm/fg-overlay/actions/runs/49262101031), all six HLSL entry points compiled, eight WARP cases and five Rust tests passed; generated ZIP artifact 16738342096 (2,398,271 bytes).

Synthetic midpoint mean absolute pixel error (lower is better, 0–255 scale):

| Case | Frozen v0.1.4 reference | v0.1.5 |
|---|---:|---:|
| Coherent positive translation | 83.033 | 0.003 |
| Negative translation, odd dimensions | 82.772 | 0.003 |
| Fast camera translation | 74.493 | 0.000 |
| Fractional local pattern | 82.212 | 82.259 |

The fractional test exercises the refinement but does not show a quality gain on that pattern (slight regression, within the current conservative gate). It is not evidence of generally solved subpixel motion. Static, scene-cut, flat-cut and local-change cases also passed. WARP executes software D3D11; these are pixel correctness measurements, not hardware speed or gameplay results.

## Acceptance and remaining risks

The maintenance commit must pass its own Windows Actions run: native build, all shader compiles, WARP cases, ticket regression, Rust pacing/logging tests and ZIP packaging. [Branch workflow history](https://github.com/biciciarda0-lgtm/fg-overlay/actions/workflows/hlsl-windows.yml?query=branch%3Alarpfg-hlsl) provides the corresponding build evidence. Use the successful maintenance artifact before proceeding to v0.1.6.

Unverified: physical NVIDIA/AMD/Intel adapters, hybrid adapter/capture-device changes, DComp presentation/waitable timing, actual scanout, gameplay overhead/FPS, VRAM residency on UMA devices, dynamic camera rotation/zoom, low-texture and HUD behavior, high-resolution cost and device-loss recovery. A real-game capture-only/real-only/X2 comparison (same settings and FPS cap) and GPU timings are still necessary. Do not treat successful Present count as proof of a novel visible midpoint. No hardware performance target is certified.
