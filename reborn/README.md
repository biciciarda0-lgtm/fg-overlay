# LarpFG Reborn v0.2.0

Windows frame-generation research prototype. **Live capture is diagnostic only; it does not generate additional game frames yet.**

## Testing on Windows
1. Download the `larpfg-reborn-windows` artifact from the Reborn Windows workflow and extract the EXE.
2. Run a game in windowed or borderless mode, then launch LarpFG Reborn.
3. Open **Canli yakalama**, refresh the window list, select the game, and start capture.
4. Observe WGC delivery rate, sampled preview rate, latest preview processing time, and source dimensions. Switch back to the lab or press Stop to stop capture.
5. Test resizing, minimizing/restoring, closing the game, and starting/stopping capture repeatedly. If the source stops producing frames, the diagnostic reports a stall. Some protected or exclusive-fullscreen windows may not be capturable.

The preview uses a single latest-frame slot and no files. It reads back sampled RGBA frames from D3D11 and limits the preview to approximately 30 Hz and 1280x720. These measurements are not game-render FPS or input-to-display latency. The preview is not a full-quality interpolated image. No capture is started until an explicit window is selected.

The **RIFE laboratuvari** tab retains the v0.1.0 offline two-frame experiment, which requires an external RIFE executable and compatible model folder. It is not part of the realtime capture path.

## Development
```powershell
cd reborn
cargo test
cargo build --release
```

Windows CI compiles and tests the preview buffer conversion (including row padding, invalid buffers, and resolution limits). Real capture and GPU behavior require an interactive Windows machine; CI does not validate game capture or GPU performance.
