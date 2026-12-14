# LarpFG ZeroFG 0.2.0 Experimental

Windows x64 experimental live preview and standalone validation of [ZeroFG 1.3.0](https://github.com/hy300leosquizz-ctrl/ZeroFG/tree/1e4b887c535d68d94051a9603026d04f60994e0b). The program generates synthetic pictures, interpolates them on one Vulkan device and checks the results. The isolated benchmark involves no capture, presentation or interop. The new Windows preview below captures a user-selected window, generates intermediate frames and displays those frames in a separate window. It is NOT an X2 game FG or overlay.

## Experimental live preview (Windows)
 
1. Extract every file to a writable folder, launch the game or a moving test window in windowed/borderless mode, then run **run-live-preview.bat**.
2. Select the source by its numeric index in the console. The preview shows generated intermediate frames only; do not select the console or resize/minimize the source. Close the preview or press Esc to stop. Closing or resizing the source ends the session.
3. Share the latest log section (`larpfg-zerofg-benchmark.log`) if there is an error or unexpected visual behavior. No frame pixels or window titles are written to the log. The BAT pauses at exit.
4. The default adapter is the qualifying discrete GPU. Use `larpfg-zerofg.exe --live --adapter N` after listing adapters if needed.

Architecture: Windows Graphics Capture BGRA8 -> D3D11 GPU-only copy into NT-handle/keyed-mutex texture -> same-adapter Vulkan external memory import -> GPU blit into two RGB10 inputs -> ReallyZero/Compat -> GPU blit to a second shared BGRA8 texture -> D3D11 flip-model swap chain. No staging texture or CPU pixel mapping in this path. D3D11 and Vulkan are matched by LUID; no silent fallback or cross-adapter copy. Requires Vulkan 1.3 plus external_memory_win32 and win32_keyed_mutex. GPU-to-GPU copies and format conversions are not literally zero-copy. One submission and fence per input, vsynced generated-only preview; deliberately not a production low-latency or frame-paced X2 pipeline. Windows CI compiles and tests CLI, not actual WGC/interop runtime. Driver support and real-game performance are unverified.

The live log summarizes CPU capture/copy submission and Present durations, GPU flow timestamps, fence waits and generated/presented counts every five seconds and at shutdown. These are not game FPS measurements. Window resize, incompatible external memory and synchronization failures stop instead of falling back to RAM. As this is an experimental SDR preview, HDR is out of scope.

## Run offline benchmark

1. Extract the entire ZIP to a writable folder. Install a current Vulkan-capable graphics driver. The executable uses the Windows system Vulkan loader and static MSVC runtime. No separate Vulkan SDK is needed.
2. Double-click **run-benchmark.bat** to list devices and run 720p. Automatic selection prefers the first qualifying discrete GPU, then integrated hardware. Check the selected name. The first run may take time to compile driver pipelines.
3. For a hybrid laptop, open PowerShell in the extracted folder and list devices. Look up the RTX 5060 Laptop and Radeon 780M by name. Replace the example indices below with the actual numbers from this run. Device order can change and has no relation to DXGI or WGC indices.

```powershell
.\larpfg-zerofg.exe --list-adapters
.\larpfg-zerofg.exe --adapter 0 --smoke
.\larpfg-zerofg.exe --adapter 0 --720p
.\larpfg-zerofg.exe --adapter 0 --1080p
.\larpfg-zerofg.exe --adapter 1 --720p
.\larpfg-zerofg.exe --adapter 1 --1080p
```

4. For repeatability, use AC power, the same performance mode and driver, and close other GPU-heavy apps. Repeat each resolution three times per device. Compare runs with the same workload, adapter, resolution and valid count. 1080p has 2.25 times as many pixels as 720p. The earlier HLSL benchmark uses a different scene, engine, submission batching and timestamps. Its numbers do not support a direct speed or quality ranking.
5. Results append to **larpfg-zerofg-benchmark.log** next to the Windows EXE. To share, attach the latest run sections for each adapter in chat, including the version, selection, checks, timing counts and any error. Review the device and driver information first. Nothing is uploaded automatically. On Linux the log goes to the working directory.

An explicit index never falls back. Check driver installation or choose another device if selection fails. Requirements include Vulkan 1.3, synchronization2, maintenance4, extended storage formats, a compute queue, compatible sampled/storage images, coherent staging memory and sufficient device memory. Timestamp support is checked separately. A fence timeout ends the process with exit code 3 after 90 seconds to avoid releasing resources still in use. Other reported errors return 1. The timeout covers fence waits only.

## What is measured

- **ReallyZero, Compat, phase 0.5**, one context and one submission at a time. Only this engine is included in the test interface. Vulkan synchronization validation detected two unordered clears of the same camera/cleanup scratch buffer inside one upstream call. CMake verifies the file hash and builds a marked copy of df_context.cc with one barrier before the second clear. Timings include this fix. The downloaded tree and shipped shaders are unchanged.
- The post-v1 scene moves a textured rectangle eight pixels per step against a textured background and a stationary post. Eight real inputs loop with direction reversals. A separate duplicate permits a static test. All are uploaded once before timing. Sampled inputs and a distinct storage output use A2B10G10R10 UNORM. One compute queue processes consecutive A→B, B→C pairs with increasing sequence IDs, allowing reuse across pairs.
- Only three **untimed** offline checks copy generated pixels to the CPU. The static image must stay within one mean absolute RGB level on the 0–1023 scale. Translation and partial occlusion must differ from both endpoints and beat the closer endpoint's mean absolute error against the exact half-step scene. These gross-error checks cover this scene only.
- After a sequence gap and eight warmup pairs, 64 pairs are timed. Smoke uses 320×192, two warmups and four measurements. No pixel transfers or disk writes occur inside the measured loop. Cold startup, initial uploads and validation are excluded.
- `vulkan_timestamp` covers commands recorded by Interpolate between top and bottom timestamps. Queue valid bits and timestamp period determine elapsed milliseconds. Missing, zero or ambiguous samples are discarded. Below 75% valid the summary says unavailable. `host_submit_and_fence_wait` measures wall time from queue submission through fence completion, including driver and scheduling delays. It excludes recording. The two times overlap. Median averages the middle two values for even counts. p95 uses nearest rank. Neither metric measures display refresh, input latency or gameplay performance.

## Build and checks

CMake 3.22+, C++20 and network access at configure time for the two commit-pinned, SHA-256-checked source archives. The library uses its shipped SPIR-V. In the zerofg directory run:

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
cmake --install build --config Release --prefix package
```

On Linux omit `-A x64` and configure with `-DCMAKE_BUILD_TYPE=Release`. The CPU-only `--self-test` checks statistics, timestamp wrap and synthetic inputs. Software Vulkan requires explicit `--adapter N --software --smoke` with a CPU device. CI uses Linux Mesa Lavapipe with validation layers, separate from Windows build and CLI checks. Software timings do not represent physical GPU performance.

## Licenses

The wrapper is MIT (LICENSE). ZeroFG and Vulkan headers are used under Apache-2.0. See NOTICE and the packaged licenses directory for attribution and license texts. The Windows driver and system loader are not redistributed.

