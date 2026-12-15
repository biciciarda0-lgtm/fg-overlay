# QWFG 1.0.2 · Windows x64 validation candidate

External X2 interpolation for one selected SDR window. The goal is an ordered stream of real frames with a generated midpoint between adjacent frames. **Game testing is still required.** Successful overlay Presents can include identical images. Neither their count nor a compute benchmark measures game FPS or scanout.

## What changed in 1.0.2

Small, consistent WGC timestamp leads can now qualify for X2. Raw timestamps are unchanged. A real frame always waits for its source time. Both preview and overlay keep one pending application ticket and a maximum DXGI frame latency of one. The owner checks for a simultaneous presentation grant after a producer wake. Replacing a real-only ticket no longer adds a failed interpolation.

To check this change, run preview and full overlay separately at the same source cap, refresh and resolution. Compare equal in-focus intervals. A smooth preview alone does not establish that interpolation ran. Check the differences in `jobs`, `completed` and `generated_present`, then compare `skip_clock`, credit waits and gaps. Physical testing is still required.

## First run

1. Use Windows 11 x64 with a current graphics driver, a locally connected display and a windowed or borderless game. Windows 10 2004+ may work but has not been qualified. Avoid HDR, exclusive fullscreen, protected content and multi-monitor spans. Check that the game permits external capture and overlays.
2. Extract all files into a writable folder. Run **QWFG.exe**. No installer, administrator privileges, model, Vulkan SDK or network access is required. The C++ runtime is linked statically. Windows supplies the system DLLs and the graphics driver supplies Vulkan.
3. Choose the visible game window and adapter. Press **Refresh** after changing devices or reopening the game. The initial adapter is the one reporting most dedicated video memory. For a hybrid laptop, select the GPU running the game first. Matching the D3D11 and Vulkan devices does not control routing inside the desktop compositor.
4. Use **Capture only**, **Real only**, **X2 / Corner preview**, then **X2 / Game overlay**. Set the game's own FPS limiter and the QWFG source cap to the same rate. Try 60 on a 120 or 144 Hz desktop. The selector limits accepted source frames. It does not change the game or monitor settings.
5. Click **Start capture** and return focus to the game. The green session indicator and Stop control remain in QWFG. Windows manages the capture border. Preview draws a small, non-interactive X2 view in the top right. Overlay covers the selected window. Both are click-through. The first real seeds history. Interpolation requires the next real and adds delay. A busy GPU or output can reduce generated coverage.
6. Press **Ctrl+Shift+F11** at any time or return to QWFG and click **Stop**. The app refuses to start if the stop shortcut is unavailable. Focus loss hides the overlay and discards inputs while the capture session remains open. Stop ends capture. Resize, minimize, a different display, device errors or source closure end the session. Restore the game and restart capture. On a reported GPU fence timeout close QWFG and restart.

| Mode | Active work |
| --- | --- |
| Capture only | WGC and bounded D3D11 ownership copies |
| Real only | Capture plus paced DXGI real-frame output |
| X2 preview or overlay | Real output plus ReallyZero / Compat, phase 0.5, if refresh permits |

QWFG reads the configured Windows display frequency, allowing 1 Hz for fractional modes. A 30 cap targets 60, a 60 cap targets 120 and a 72 cap targets 144. If the frequency is unknown or too low for the chosen X2 target, the app reports real-only output. Lower the source cap if appropriate. An actual X2 session requires Vulkan 1.3, synchronization2, maintenance4, extended storage formats, BGRA sampling/blits and Win32 keyed external memory on the selected physical GPU. A failed import stops the session. There is no CPU image fallback.

## Read the results

The panel shows cumulative capture and successful Present counts with session mean durations. A dash means no sample. The local **qwfg.log** records aggregate totals approximately every ten seconds and on orderly stop. Use differences of consecutive counts over elapsed time. Do not sum cumulative totals. Idle and paused time count. Timing triples are count / mean / peak in milliseconds. A missing duration is -1. Signed clock ranges are count / minimum / mean / maximum, with a dash for empty ranges. Logs restart at about 2 MB. No window titles, pixels or telemetry are recorded.

- WGC counts dequeued frames. Accepted counts follow timestamp, focus, source cap and pool checks. Mailbox replacements and abandoned real tickets are separate.
- Jobs, completed GPU calls and successful generated Presents are different counts. A generated slot may show an endpoint on static content, cuts or motion failures. Late, skipped and expired work never increments successful Presents.
- Capture copy and back-buffer copy are host submission durations. Vulkan timestamps cover interpolation including its output blit. Submit/fence wall time includes queue contention. Worker time also includes interop. These measures overlap. Present call time excludes waiting for a credit. Real and midpoint ages use WGC QPC times, with the midpoint time halfway between inputs.
- The game may slow down or exhibit ghosting, especially during camera movement, occlusion, HUD changes or cuts. No game motion vectors or depth are available. The validation target is less than 10% game FPS loss. Physical performance, visual quality and compatibility remain unverified.

## Diagnose a burst or freeze

Start with the same cap and resolution in Capture only, Real only, then X2. Keep focus on the game. Inspect the final session line in **qwfg.log** for each mode. A successful capture-only run has zero Presents and jobs. Real-only has zero generated Presents and jobs. In X2, the clock warning means real-only fallback until a trusted pair is available.

- `WGC = drained_extra + focus_discard + evaluated`. Only the newest frame in each batch is evaluated in focus. `invalid_stamp` separates zero/nonpositive, duplicate, backward, future and old in that order. A repeated old timestamp counts once per evaluation as a duplicate. `raw_age` is host minus WGC time for positive evaluated stamps. Negative values mean the stamp leads. Compare `raw_delta` with local `arrival_delta` for successive focused evaluations. No offset is applied.
- `limited` records cap drops. `pool_busy`, `copy_expired` and `copy_focus_lost` separate ownership failures. `accepted` counts distinct timestamps published to the mailbox. Different timestamps can still have identical pixels. `lead_over_1ms` and `clock_real_only` describe subsets of accepted frames.
- `capture_copy_host` now covers attempted ownership copies, including failed attempts. Check `surface`, `context_enter`, `pool_query`, `copy_end` and `frame_close` for spikes. `drain` and `capture_flush` are separate. These are host durations. Context entry includes time waiting on the D3D11 runtime lock. The counters do not identify the cause of a driver stall.
- `focus_reset` counts focus losses. `idle_hide` counts prolonged output gaps without clearing the mailbox. `source_gap` marks a large timestamp step. The `skip_*` counts partition admission skips by the first failing guard, including source/arrival cadence, sequence, clock, output pressure, worker availability and budget. A skipped job is distinct from a submitted job missing its deadline.
- `lead_over_1ms` is now descriptive only. `clock_real_only` counts accepted frames marked untrusted after repeated anomalies. `skip_clock` also covers pairs with excessive change in clock lead.
- `no_credit_mid` and `no_credit_real` split failed first credit checks. `credit_wait_mid` and `credit_wait_real` give completed waits by starting phase, in count / mean / peak ms. A wait can span multiple tickets. `credit_cancel` counts waits abandoned on focus reset or orderly stop. `credit_probe_hit` counts successful zero-time probes after another event wins. `mid_lost_credit` counts midpoint expirations seen by the scheduler while still missing a grant. These are host observations. `max_frame_latency` is the value read from DXGI, or zero without a swap chain.
- `pending_seen` counts arrivals evaluated with a pending ticket. A stale candidate leaves it intact (`pending_kept`). Actual replacements (`replaced_real`) split into `replace_mid_pending`, `replace_after_mid` and `replace_real_only`. The overlapping subsets `replace_missing_credit` and `replace_expired` indicate missing permission or an already expired ticket. Mailbox replacements happen upstream.

See [TESTS.md](TESTS.md) for the offline benchmark, manual A/B procedure and log sharing. [ARCHITECTURE.md](ARCHITECTURE.md) describes synchronization, limitations and the upstream fix. The wrapper and adapted LarpFG code are MIT licensed. ZeroFG and Vulkan headers use Apache-2.0. See LICENSE, NOTICE and licenses/.
