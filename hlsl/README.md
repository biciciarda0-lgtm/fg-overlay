# LarpFG HLSL 0.1.0 alpha

Independent experimental X2 engine. The existing Reborn/RIFE project is unchanged. This package has no AI model, Vulkan, ncnn, CUDA or TensorRT dependency. Requires Windows 10/11, WGC and D3D11 feature level 11 hardware.

## Test
Extract the complete archive, run larpfg-hlsl.exe, refresh windows, select a borderless game, cap the game to 30 FPS and choose 30 in the app. Start X2 and switch to the game. Ctrl+Shift+F11 stops the overlay. Compare identical scenes with FG off/on. Send larpfg-hlsl.log. Successful Present counters are not actual display FPS. GPU timestamp results are delayed, -1 means unavailable.

## Pipeline
WGC RGBA texture -> bounded shared D3D11 textures (keyed mutex, GPU copy) -> same-adapter D3D11 consumer -> 1/8 and 1/4 Census descriptors -> coarse-to-fine bidirectional Hamming block matching -> componentwise 3x3 median -> consistency-gated full-resolution approximate backward warp -> GPU copy to DirectComposition waitable flip swapchain. Original frames and generated frames stay in GPU resources; no live pixel readback, staging textures, Map, CPU pixel fallback or CPU image arrays. GPU copies and driver synchronization still exist. A constant buffer update carries dimensions only. WGC can use integrated graphics on hybrid systems; the compute device follows the capture adapter, reported in log. Bounded latest mailbox and event query drop old work; overlay hides on stale/late frames. Capture exclusion is best effort. No separate HUD model or semantic scene detection. Search range and 16px tile resolution limit motion quality; occlusion fallback and static clamping are approximate. No guarantee of 1–3ms, FPS increase or hardware compatibility until real testing.

## Build
CMake native project, Rust frontend. Windows Actions builds DLL + EXE and compiles all four actual HLSL entry points using D3DCompile without a GPU. No physical graphics test is implied. Shader code embedded in DLL at build, compiled once per engine initialization. GPU query results measure capture copy, Census/Flow, Median/Warp, backbuffer copy, and host present/retry wait separately. No third-party weights shipped.
