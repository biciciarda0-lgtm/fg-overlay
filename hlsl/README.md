# LarpFG HLSL 0.1.2 alpha

Independent experimental Windows X2 frame interpolation. Reborn/RIFE and main are unchanged. No AI model downloads, Vulkan, ncnn, CUDA or TensorRT dependencies. Windows 10/11, WGC and DX11 feature level 11 hardware required. Extract the whole ZIP and run larpfg-hlsl.exe next to the DLL.

## Test the same scene with the same game settings

Use a borderless game cap of 60 FPS (or 72 FPS on a 144-Hz display if the game can sustain it), select the matching source cap, and compare:

1. Baseline: without LarpFG running, record game FPS and stutter.
2. Capture only: WGC + owned GPU frame copy, no shader dispatch or overlay. Start, focus the game for about 20 seconds, then use the app's Stop button.
3. Real only: WGC + overlay, no optical flow/warp or midpoint generation. Ctrl+Shift+F11 stops this mode.
4. X2 FG: full interpolation. Ctrl+Shift+F11 stops this mode.

Send larpfg-hlsl.log plus game FPS/visible smoothness in those modes. Present counters only count successful DXGI calls, not confirmed scanout refresh or game-render FPS. Timing is sampled; -1 denotes unavailable. No guarantee of increased FPS until physical GPU testing.

## 0.1.2 performance changes

- Absolute capture-rate limiter, not time since last accepted frame. A 40-Hz source capped at 30 must not automatically fall to 20 Hz.
- Event-driven wake + high-resolution Windows timer when available; no busy-spin or global timer-resolution changes.
- Source arrival clock estimates the actual interval and schedules the real frame on an absolute half-interval deadline. Midpoint and real-frame presentation are separate nonblocking operations. A midpoint that misses its deadline is skipped rather than sliding subsequent output deadlines.
- Bounded latest-frame mailbox and at most one pending real frame/associated midpoint. Real presentation no longer checks the optical-flow completion query. A busy compute pipeline reseeds from the newest real frame; no stale backlog.
- Do not hide/reset the overlay on each missed midpoint. Hide on focus loss or sustained presentation outage. DirectComposition flip swapchain uses three buffers with maximum frame latency 1; Present and composition/window calls are outside the explicit D3D11 multithread lock. Driver-internal synchronization may still occur.
- Separate capture-only and real-only diagnostics; real-only does not allocate interpolation shaders/textures or dispatch compute. Log accepted rate, limiter skips, capture drops, mailbox replacements, skipped mid/real frames, busy submit/mid GPU query/Present retry counts, per-second peak host time, input arrival-to-Present age and maximum gap. Disk logging outside stats lock.
- 72 FPS source-cap choice for 144-Hz testing. Shader algorithm/quality unchanged from 0.1.1.

## GPU pipeline

WGC texture -> bounded owned D3D11 textures (one GPU capture copy) -> same adapter and immediate context -> cached 1/8 and 1/4 Census descriptors -> coarse-to-fine bidirectional matching -> median -> consistency-gated full-resolution backward warp -> GPU copy to waitable DirectComposition swapchain. No live frame staging, Map, CPU pixel readback or CPU image arrays. GPU copies and metadata updates remain. This is not independent hardware async compute; capture and compute/present share an ordered immediate context with multithread protection. Capture exclusion is best effort; source timestamps are host callback arrival times rather than source render/scanout timestamps. Native driver or compositor delays may remain. Windows chooses the capture adapter; the overlay logs it. No physical GPU validation in CI.

## Build

CMake DLL, Rust frontend. CI compiles all actual HLSL entry points into embedded bytecode, runs host-clock scheduler tests, and builds the release EXE and DLL. No third-party model weights shipped.
