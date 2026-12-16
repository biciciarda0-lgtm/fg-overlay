# QWFG

**1.1.0 Alpha 4.1 · Stability** &nbsp; / &nbsp; Windows x64 &nbsp; / &nbsp; [Türkçe](README.tr.md)

QWFG captures an SDR game window and uses Vulkan to generate intermediate frames. The overlay prioritizes real frames and can skip interpolation when the GPU is busy.

**[Download for Windows x64 ↗](https://github.com/biciciarda0-lgtm/fg-overlay/releases/download/qwfg-v1.1.0-alpha4.1/QWFG-1.1.0-Alpha4.1-win-x64.zip)** · [SHA-256](https://github.com/biciciarda0-lgtm/fg-overlay/releases/download/qwfg-v1.1.0-alpha4.1/QWFG-1.1.0-Alpha4.1-win-x64.zip.sha256) · [Release notes](https://github.com/biciciarda0-lgtm/fg-overlay/releases/tag/qwfg-v1.1.0-alpha4.1) · [Source code](https://github.com/biciciarda0-lgtm/fg-overlay/tree/390d9c815050f352eeb0b74cbfa20b0f4d837c46/qwfg)

## Quick start

1. Extract the entire ZIP to a writable folder. Open your game in an SDR window, then run `QWFG.exe`.
2. Select the game window. Start with **Stability / Alpha 4.1**, **Paced WGC**, **Adaptive FG**.
3. Choose a profile below. Click **Start capture** and return to the game.
4. **F10** toggles diagnostics. If unavailable, try **Ctrl + Shift + F10**. Stop capture with **Ctrl + Shift + F11**.

## Choosing a profile

Choose a frame rate your game can sustain. **Set the same limit in the game yourself.** QWFG only limits the frames it accepts.

| In-game limit | QWFG | Target with FG |
| --- | --- | --- |
| 30 FPS | Stable 30 | 60 FPS |
| 45 FPS | Stable 45 | 90 FPS |
| 60 FPS | Stable 60 | 120 FPS |
| Variable | Auto | Dynamic |

These are targets. Display refresh rate, capture timing and GPU load affect results. FG adds latency. **Real** counts source frames presented by QWFG and can differ from the game counter. Physical scanout is not measured.

For a suggestion, run **Real diagnostic** without FG and check F10 after four active seconds. Settings are saved per executable in `profiles41.ini`.

## Builds and support

- [Alpha 4.1](https://github.com/biciciarda0-lgtm/fg-overlay/releases/tag/qwfg-v1.1.0-alpha4.1) · Current experimental build · [Automated tests](https://github.com/biciciarda0-lgtm/fg-overlay/actions/runs/49854740421)
- [Alpha 2.9](https://github.com/biciciarda0-lgtm/fg-overlay/releases/tag/qwfg-v1.1.0-alpha2.9) · Earlier pipeline
- [Alpha 2.3 Prime](https://github.com/biciciarda0-lgtm/fg-overlay/releases/tag/qwfg-v1.1.0-alpha2.3) · Frame pacing reference

[Report an issue](https://github.com/biciciarda0-lgtm/fg-overlay/issues/new/choose) · [Contributing](CONTRIBUTING.md) · [Architecture](https://github.com/biciciarda0-lgtm/fg-overlay/tree/390d9c815050f352eeb0b74cbfa20b0f4d837c46/qwfg/ARCHITECTURE.md) · [Tests](https://github.com/biciciarda0-lgtm/fg-overlay/tree/390d9c815050f352eeb0b74cbfa20b0f4d837c46/qwfg/TESTS.md)

## Contributors and acknowledgements

- **[@biciciarda0-lgtm](https://github.com/biciciarda0-lgtm)** — project direction, integration and gameplay testing
- **ChatGPT (OpenAI)** — AI assistance with architecture, implementation, review and testing
- **Gemini (Google)** — AI assistance with patch development and timing analysis

QWFG builds on LarpFG and ZeroFG. [MIT](https://github.com/biciciarda0-lgtm/fg-overlay/tree/390d9c815050f352eeb0b74cbfa20b0f4d837c46/qwfg/LICENSE) · [Apache-2.0](https://github.com/biciciarda0-lgtm/fg-overlay/tree/390d9c815050f352eeb0b74cbfa20b0f4d837c46/qwfg/licenses/ZeroFG-Apache-2.0.txt) · [NOTICE](https://github.com/biciciarda0-lgtm/fg-overlay/tree/390d9c815050f352eeb0b74cbfa20b0f4d837c46/qwfg/NOTICE).
