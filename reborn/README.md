# LarpFG Reborn v0.3.0

Experimental Windows frame generation research application. **This version produces RIFE intermediate preview frames; it does not yet insert frames into the game's display stream or boost game FPS.**

## First run
Extract the full Windows ZIP, keeping the EXE, native bridge DLL, ncnn DLL and models directory together. No downloads occur when the application starts. The GPU driver must provide a working Vulkan implementation; the Windows C++ runtime may be required if not already installed.

1. Open a game in windowed or borderless mode.
2. Run LarpFG Reborn and select **Canli yakalama**.
3. Refresh the window list, select the game and start capture.
4. Press **RIFE baslat**. The model initializes once per session. The Vulkan adapter name and index appear in the status. Automatic mode uses ncnn's default GPU; if that selects the wrong device, stop RIFE and try an explicit GPU index.
5. Compare the captured source and latest intermediate preview. Observe the interpolation time and produced/dropped counters, especially during fast motion.
6. Stop RIFE and capture before closing the game.

The native GPU worker uses a bounded latest-pair mailbox, and the bundled RIFE v4.6 model stays loaded between pairs. Inputs are sampled from the WGC diagnostic preview (up to 1280x720, approximately 30 FPS). Capture uses D3D11 CPU readback; inference uploads pixels to Vulkan and downloads the generated frame. **This is not zero-copy D3D11/Vulkan interop or frame pacing yet.** The displayed time includes pixel conversion and inference round-trip, not input-to-display latency. The preview frames are diagnostic, not full-quality game output. This software does not inject code into games.

The offline RIFE laboratory from the initial prototype remains available and still requires a separately supplied compatible EXE/model. This is optional, and not required for the integrated live diagnostic.

## Build
GitHub Actions builds the Rust application and a C++ DLL using the pinned MIT-licensed upstream RIFE ncnn Vulkan implementation (nihui/rife-ncnn-vulkan, commit a7532fc3f9f8f008cd6eecd6f2ffe2a9698e0cf7), ncnn 20220729 Windows shared SDK, and pinned Vulkan-Headers. The bridge is loaded in-process. Upstream code and model are not claimed as original LarpFG work. Third-party notices are included in the package. CI compiles and unit-tests pixel conversion and buffer handling; it cannot validate hardware inference or visual quality.

Next: full-size GPU capture surfaces, D3D11/Vulkan transfer synchronization, GPU output presentation and frame pacing.
