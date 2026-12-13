# LarpFG Reborn v0.9.0 — fail-open live X2
Extract the full ZIP. The EXE, native DLLs and bundled RIFE model must stay together. No runtime downloads are initiated. A working Vulkan driver and Windows C++ runtime are required.

## Use
1. Start an SDR game in borderless/windowed mode. For the first test, cap the actual game at 30 FPS.
2. Open LarpFG, refresh the window list, select the game, and press **FG X2 BASLAT**. The source cap defaults to 30 FPS and the processing limit to 720p; native output is stretched to the window. 1080p and higher source caps are experimental.
3. Switch to the game. A non-activating, click-through Win32 overlay uses a D3D11 swap chain to display actual original / RIFE-generated / original sequences over the selected window. It hides on Alt+Tab, minimization, or capture stalls, and the input is intended to remain with the game.
4. Press **Ctrl+Shift+F11** to stop; if necessary Alt+Tab and click Stop. If the hotkey cannot be registered, the presenter refuses to start. Exclusive fullscreen, HDR, protected windows, unusual drivers, and multi-monitor configurations are not validated.
5. The UI reports actual successful DXGI Present calls by real/generated counts; it is not a physical display FPS measurement. If inference misses the deadline, the overlay is hidden rather than replaying slow originals. After overload, it backs off for two seconds and requires three healthy pairs before showing again. It does not claim a guaranteed 2x multiplier.

## Architecture
Windows Graphics Capture samples directly into a bounded paired-frame mailbox without routing through egui. The pinned RIFE/ncnn Vulkan worker processes frame pairs independently and keeps model weights loaded. The native D3D11 presenter schedules actual midpoint and original frames using half of the measured capture interval and vsync. Stale pairs cannot be displayed in reverse order; hard scene cuts skip interpolation. CPU readback/upload still occurs; zero-copy interop, optimal pacing and full resolution performance remain future work.

The diagnostic capture and original file-based lab are retained. GPU inference, overlay click-through, window behavior and actual timing must be tested on physical Windows hardware. CI validates compilation and pure pixel/ordering logic, not game performance. No injection, process hooks or driver modifications.

See the bundled third-party licenses for pinned nihui/rife-ncnn-vulkan and ncnn. The original code remains separate from the upstream implementations.

Hotfix 0.4.1: correct the bundled parameter file length and verify runtime model sizes during packaging. Physical GPU and overlay behavior remain unverified.

## 0.5.0
Bounded readback under inference load, reused RGB conversion buffers, faster row copying and revised pacing deadlines. The local larpfg.log records sampled performance, GPU selection and failures; it rotates at 10 MB. No network logging. CPU readback and GPU uploads remain; no zero-copy or performance guarantee.

## 0.6.0
Fail-open overlay: no 10 FPS fallback replay. Slow inference or blocked DXGI triggers a two-second cooldown; three good pairs are required to resume. Nonblocking DXGI Present, reuse of consecutive BGR input, fresher pending pairs and explicit 540p performance / 720p balanced / experimental 1080p modes. RIFE v4.6 and upstream FP16 storage are unchanged. 540p trades image resolution for speed. CPU readback/upload remains, no TensorRT or zero-copy implementation in this release. Log measures capture callback rate and successful overlay presents, not game render FPS. Actual GPU timings and overlay behavior need hardware testing.

## 0.7.0 — experimental accelerated capture and arithmetic
Live capture attempts D3D11 compute scaling and a reusable three-slot nonblocking staging ring; CPU capture remains the fallback when the native path fails. This removes full-resolution readback when processing at a lower resolution but is NOT end-to-end zero-copy. NVIDIA devices reporting FP16 arithmetic support request it in ncnn; other devices retain the prior arithmetic mode. To disable the experimental FP16 path, set environment variable LARPFG_DISABLE_FP16 before launching. Logs separate native RIFE and color conversion time and count pending capture copies. TensorRT/ONNX model conversion and GPU-memory Vulkan/D3D interop are not shipped. Actual speed, precision and driver compatibility require physical GPU testing.

## 0.8.0 — experimental Flow Scale (Vulkan)
Optional Flow Scale separates motion estimation from final image reconstruction with the SAME bundled RIFE v4.6 model. At the selected lower resolution, the Vulkan extractor obtains the accumulated motion (blob 327, not the final residual flow3) and pre-sigmoid mask (331). An independent FP32-coordinate Vulkan shader warps and blends the original captured frames at up to 1920x1080. The ordinary RIFE path is retained and is the default. Enable Flow Scale with 540p or 720p motion resolution for a comparison. Unsupported GPUs fail open with a clear message; switch the checkbox off for the previous path. The graph structure is verified in CI against the pinned model and flow dimensions have unit tests. GPU execution, visual quality, and latency are not validated by CI. CPU transfers remain; this is not zero-copy. TensorRT/CUDA is not included. Architecture inspired by the public Interpolate-it flow-only design (https://github.com/Erik84/Interpolate-it); no third-party implementation or new weights are bundled.

## 0.9.0 — presentation architecture, first stage
WGC remains the sole capture API. The presenter attempts DirectComposition with a waitable flip sequential swap chain, maximum queued latency one, and visual scaling for the target window. Legacy HWND presentation remains the fallback on initialization failure (or set LARPFG_LEGACY_PRESENT=1 before launch). Both paths retain click-through styles and attempt WDA_EXCLUDEFROMCAPTURE on the overlay only; success is logged. Transient queue backpressure receives bounded retries instead of immediate bypass. Experimental Flow Scale preserves locally unchanged high-contrast pixels; this is not semantic HUD recognition. No extra model or runtime. TensorRT, end-to-end zero-copy, full occlusion estimation and adaptive Flow Scale are not included. Physical GPU testing is required for visibility, click-through, quality and latency. FPS counters count successful Present calls, not physical display frames.
