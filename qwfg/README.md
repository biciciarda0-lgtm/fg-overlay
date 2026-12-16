# QWFG 1.1.0 Alpha 5.0 · Windows x64 test

Extract the entire archive to a writable folder. Keep the ten SPIR-V files in `shaders/` beside QWFG.exe. Start the game in windowed or borderless mode, select the game window and its GPU, then choose **FG / Game overlay / Native**, **Adaptive / Alpha 5.0** and **Dynamic 2x**. Try Paced WGC for comparison with System WGC.

F10 cycles diagnostics. Ctrl+Shift+F11 stops capture. Check the session log for `qw_engine_active=1`. Initialization failure selects the single-midpoint fallback. Dynamic 3x and 4x are experimental ceilings. Camera Warp is experimental and off by default. Dispatch does not confirm visible compensation. Present counts do not measure physical scanout. Profiles are stored in profiles50.ini. QWFG does not set a game FPS limit.

The new QW backend works at full resolution. Scale presets refer to the legacy interpolator. For a baseline select Stability / Alpha 4.1 and Dynamic 2x. Older notes below describe earlier releases and their controls.

## Historical notes


Select Stability / Alpha 4.1 (default). Use Paced WGC + Adaptive FG. Stable 30, 45 or 60 sets the QWFG source intake cap; **set the same limit inside the game**. QWFG does not change the game's renderer or driver settings. Auto retains fractional dynamic FG. 4.0 C and 3.1 remain selectable. Real diagnostic + F10 estimates a stable profile after four active one-second windows, without FG. Recommendation is based on captured cadence and display capacity, not game FPS. No game or driver settings are modified. QWFG saves its own output mode, source cap, WGC and timing preference per executable to profiles41.ini beside QWFG.exe. Games sharing an executable also share that preference.

4.1 preserves bounded fractional credit across isolated short capture intervals, accounts for valid pairs during worker pressure, resets after stalls, permits optional work only inside the real deadline, and avoids counting consumed GPU results as late. Adaptive scaling recovery uses measured incremental compute headroom. Paced capture requests a fixed interval with a small margin before each refresh. Actual FPS/latency must be verified in games.


Package C removes the mandatory half-refresh source cap (`autoCap(hz)`) in the Alpha 4.0 priority path (`priority40`) when `Auto` is selected, bounding source intake by display capacity (`hz`) while respecting explicit user caps (30, 60, 72) and preserving WGC timestamp lead validation. It defaults to `X2 real priority / 4.0 C`. Choose `X2 pipeline / Alpha 3.1` for comparison.
Real diagnostic bypasses the source limiter and ignores the cap selector. Its logged cap
is the reference for clock validation only. No Vulkan interpolation worker runs in this mode.
X2 retains its configured source limit. The presenter can withdraw an optional midpoint
when a newer capture waits, while keeping the current real ticket and its deadline.
The real_audit line summarizes every dequeued capture in priority and diagnostic modes.
Up to 32768 real_frame rows use session-relative microseconds, in completion order.
The raw ID identifies the capture. Frame ID zero indicates no accepted ticket.
Omitted rows still contribute to totals. A successful Present cannot establish scanout.


X2 defaults to Alpha 4.0 C. F10 shows interval counts for capture, admission (`gen/cad/prs/bdg/stl`), queue pressure (`pk/coal/wait`), preemption, adaptive scaling, sync drops (`cut/late/cred/rej/rty`), GPU/request holds, estimate and window skips, and gaps between successful Presents. The 50 ms count includes 100 ms gaps. Residual includes host and synchronization time. Real counts presented source frames, not game FPS.

Varsayılan X2 zamanlaması Alpha 4.0 B. Ayrıntılı F10 ekranı bütçe retlerini ve başarılı Present çağrıları arasındaki uzun aralıkları gösterir. 50 ms sayacı 100 ms üzerini de içerir. Residual, CPU ve senkronizasyon beklemelerini de kapsayabilir. Real, QWFG’nin sunduğu kaynak kareleri sayar. Oyun FPS’i farklı olabilir.

Extract the entire ZIP and run QWFG.exe. Select your game window and try X2 real priority / 4.0 B with Adaptive scaling. F10 shows diagnostics. Ctrl+Shift+F11 stops the session.

ZIP’in tamamını çıkarıp QWFG.exe dosyasını aç. Oyun penceresini seç ve X2 real priority / 4.0 B ile Adaptive ölçeklemeyi dene. F10 istatistikleri açar. Ctrl+Shift+F11 oturumu durdurur.

Alpha 2.8 adjusts the frame budget using recent presentation and worker timings. Reduced modes can reuse a scaled input. Compare WGC, accepted and presented frames separately. Game FPS and physical scanout remain unknown.

2.8 kare bütçesini son sunum ve işlem sürelerine göre ayarlar. Düşük çözünürlük modlarında ölçeklenmiş bir kare yeniden kullanılabilir. F10’daki Real sayacı QWFG’nin sunduğu kaynak kareleri sayar. Oyunun kendi FPS değeri farklı olabilir.

## Earlier behavior in Alpha 2.7

* Optional FG retries use recent measured cheap jobs, two timely real
  presents and adequate deadline/Present headroom; the earliest guarded
  retry is 40 ms after an isolated overrun. Repeated failures back off up
  to 800 ms (ordinary fallback may wait 1 s). An unknown path is tried
  more conservatively; the expensive sample is never erased just by probing.
* Live Vulkan acquisition (three shared images plus private engine scratch
  dependency) and release (three shared images) use two batched barrier calls
  rather than seven. Original layout, access scopes, external queue family,
  keyed mutex, Flush and fence completion safety remain intact.
* **Balanced 75%** and **Adaptive FG** reuse the two independent working
  extents from Alpha 2.6. Adaptive starts Balanced and changes to Half after
  two GPU-pressure misses or six tight jobs in a rolling 16-completion
  history. It uses actual request budget, fence waits and deadline outcomes,
  not only kernel duration. CPU-only misses do not trigger a switch; ninety
  consecutive timely, low-pressure jobs are required to return to Balanced.
  Real images stay full resolution; adaptive mode uses extra GPU memory.

Logs include `recovery27`, `a27_bounded_probes`, the scale-switch reason, and
`fence_minus_measured_gpu_ms` (overlapping diagnostic residual, **not** a
direct measure of queue latency). Frame generation and physical scanout
performance remain unverified on real hardware. Compare matched scenes.

Choose **System WGC**, **Auto**, **X2 / Game overlay / Native** and select one timing mode.

| Selector | Behavior |
|---|---|
| X2 timing / Legacy | Default A1.1 control |
| X2 stable / Alpha 1.1 | Unchanged cadence-confirmed real phase |
| X2 adaptive / Alpha 2 | Unchanged A2 control |
| X2 cadence / Alpha 2.1 | A2 with a recent-arrival deadline guard |
| X2 balanced / Alpha 2.2 | Mixed-cadence recognition and balanced midpoint scheduling |
| X2 stutter / Alpha 2.3 | A2.2 timing + original worker-spike recovery |
| X2 recovery / Alpha 2.7 | Bounded adaptive retry policy |
| X2 pipeline / Alpha 3.1 | Bounded capture and adaptive budget |
| X2 real priority / 4.0 C | Real priority + dynamic display-bounded FG (default) |
| X2 dynamic / Alpha 2.8 | Dynamic budget |

Alpha 2.4 adds an optional way to find where a slow worker request spent
its time. Keep **X2 stutter / Alpha 2.3** selected to reproduce that policy.
Startup selects Alpha 2.8 dynamic in this candidate. Plain **System WGC** keeps tracing off.

For a matched diagnostic comparison, switch only the WGC menu between
**System WGC + trace and marker** and **System WGC + trace, marker and worker phases**.
The latter appends per-job timings to `qwfg-phase.csv`. Look for
`worker_phases_requested=1` in the local log. Stop between sessions.
Both trace modes add work and mark the output. Switching trace modes does
not change timing, capture interval, synchronization, resolution or shader.
No hardware speedup has been measured. See [TESTS.md](TESTS.md) for the comparison procedure.

Stop between runs. F10 remains available. Half FG is a separate manual
choice. Capture only, Real only and refresh fallback ignore X2 timing.
The Alpha 2 change concerns the worker budget. It keeps capture, shader,
keyed mutex, fence and engine behavior intact.

In short, unmatched shader-on Minecraft sessions with trace, A1.1 Stable
had 33.9% FG/real and 53.3% budget skips, versus 70.9% and 22.2% for
Legacy. These rates motivated a Legacy control. The missing detailed
System Stable trace prevents attributing losses to a specific stage.
Neither the Half nor the trace-off comparison isolated a causal effect.

### Collect one session

Start capture from a writable directory. On stop, look beside the EXE
under **logs/** for `QWFG-<Unix microseconds>-<counter>.zip`.
The app reserves a unique folder first. A session without output trace
contains only `qwfg.log`. Choose **System WGC + trace and marker** with
output for `qwfg-phase.csv`, `qwfg-trace.csv` and `qwfg-content.csv`
in the same ZIP. The new fields and gates are in ARCHITECTURE.md.
Old GUI logs and CSVs remain untouched. The offline benchmark retains
its own separate log.

Wait for shutdown to finish. Raw session files stay together if ZIP
creation fails or the total payload exceeds 32 MiB. Inspect the folder
and the UI error for disk or permission failures. If the disk cannot
accept the original writes, some data may be missing. An interrupted
process can leave an unfinished folder. There is no automatic upload.
Keep sessions private. Times, adapter and driver details remain local.
Alpha 2.4 removes the application PID from names and the attempt CSV.
Read columns by name and join within a session on `chain_token` and `b_id`.

Use matched game-process measurements before drawing conclusions.
Successful Presents and sparse image samples cannot establish unique
physical scanout. See TESTS.md for the decision criteria and replays.

### Build locally on Windows

From the repository root with VS 2022 x64 C++ tools, Windows SDK, CMake
and Python available, run the following in PowerShell. CMake fetches the
pinned dependencies. Keep the existing LICENSE, NOTICE and licenses.

```powershell
cmake -S qwfg -B build-a2 -G "Visual Studio 17 2022" -A x64
cmake --build build-a2 --config Release
ctest --test-dir build-a2 -C Release --output-on-failure
.\build-a2\Release\QWFG.exe
```

The sections below document the earlier versions.

## 1.0.3.7 · Cadence-aware FG recovery

- System WGC remains the default. Compare System WGC first; use the paced
  capture setting only as an experiment. Faster source capture is not
  necessarily smoother X2 output.
- When six recent submitted requests have each used at most two-thirds of
  their available budget (including the safety margin), a single overrun
  allows a guarded probe after 100 ms rather than 250 ms. The cached cheap
  cost must fit the new candidate. A repeated miss backs off to 250, 500,
  then 1,000 ms; runs without a recent cheap history retain the existing
  250/500/1,000 ms behavior.
- A previously affordable cost can become too expensive when the capture
  cadence accelerates. In that case the scheduler can re-evaluate the
  old estimate after 250 ms rather than waiting up to one second.
  Both cases count in `worker_recovery_probes`.
- Native output credits, timestamp checks, real-frame deadlines, single
  in-flight GPU job, the hard midpoint cutoff and shader paths are
  unchanged. A probe can add GPU work; the goal is fewer unnecessary
  skips after transient pressure, not a guarantee of more displayed FPS.
- Compare 1.0.3.6 and 1.0.3.7 with **System WGC**, the same fixed game
  settings and Native FG, trace and HUD off first. Check the independent
  game FPS, generated coverage, budget skips per accepted frame and
  present gaps. Then repeat with trace and save the CSVs. Revert if game
  FPS, pacing or image quality worsens.

## 1.0.3.6 · Adaptive recovery and content diagnostics

- **F10** opens the detailed HUD directly and toggles it off. The previous
  Ctrl+Shift+F10 shortcut still cycles off/compact/detailed when available.
  Both hotkeys are registered only for the capture session; if plain F10
  conflicts with a game or another app, use the legacy shortcut if available.
  Ctrl+Shift+F11 remains the required stop shortcut.
- A submitted worker job is now budgeted by request-to-completion wall time,
  including pickup delay. A first measured budget overrun permits another
  eligible probe after 250 ms, repeated overruns after 500 ms and then 1 s.
  Keep the original deadline, native credit, one worker and real-first policy.
  A recent expensive output draw can skip an optional FG slot to protect the
  already scheduled real target. This is a bounded experiment, not a fix for
  a driver stall or proof of higher game FPS. It can lower FG coverage under
  persistent output pressure and add a recovery probe after a transient stall.
- New five-second fields: `worker_request_ms`, `worker_budget_ms`,
  `worker_recovery_probes`, `skip_present_pressure`. The request and budget
  means describe actually submitted jobs only, not skipped candidates.
  Compare fence, GPU, Present and independent game FPS at the same cap.
- Optional trace mode also saves **qwfg-content.csv** and the summary
  `content_probe_saved` in qwfg.log. At most two samples/s, after successful
  FG Present, sample five 16×16 regions in A, B and the private unmarked
  generated image. A single staging texture and event query are polled
  without flushing or waiting; unfinished samples may be omitted. CSV
  contains exact trace token, B ID, 1,280 sampled pixels, mean RGB8
  differences AB/AG/BG and a classification. No pixel values are retained
  in the file. `low_motion_sample` means A and B are nearly equal in
  the sample; `near_endpoint_sample` means FG nearly matches A or B;
  `distinct_sample` means the sample differs from both endpoints.
  This does not establish correct motion, uniqueness across the full
  picture, display scanout or FPS. Samples are bounded and may be biased
  toward available time. Trace mode adds GPU copies and diagnostic work;
  keep it off for cost comparisons. Save both CSVs before the next trace.

### Suggested A/B

Run the same focused Minecraft route, power profile, game cap and resolution
with shader off and on, comparing 1.0.3.5 and 1.0.3.6 with Paced WGC held
constant. Use Native and Half FG separately; start with trace and HUD off.
Then run a short trace session for content evidence. Combine the two CSVs
by token. Keep the game-process FPS measurement separate from QWFG rates.
Report no improvement if real FPS falls, misses increase or output becomes
less stable. If 1.0.3.6 is worse, revert to 1.0.3.5 for gameplay.

The older sections below describe the behavior introduced in earlier releases.

## 1.0.3.5 · Capture cadence and visibility

**Start with System WGC** (default). The presenter can now pick up a private capture copy before the producer finishes releasing the Windows frame. This removes one avoidable wait. Closing the frame can still delay the next capture. Native and Half FG, the source cap, deadlines and output credits are unchanged.

### Test a source that appears stuck near 48/s

1. Unzip to a writable folder. Run **QWFG.exe**, choose the window and GPU, then **Capture only**, **Auto** and **System WGC**. At a configured 144 Hz, Auto limits acceptance to 72/s. Start, return focus to the game and repeat a steady pan for 30 seconds. Stop with Ctrl+Shift+F11.
2. Repeat with **Paced WGC**. On supported systems it requests a positive minimum update interval derived from the cap (13 ms at 72) when the original is longer or below 1 ms. It never asks for unrestricted capture. This can increase capture traffic and GPU contention. Return to System WGC if responsiveness worsens.
3. Compare focused five-second windows in **qwfg.log**. Check `wgc_interval` support, status, original and post-start values (10,000 ticks = 1 ms). A readback is a setting, not delivered cadence. Compare the fourth and fifth `raw_bins` buckets, around 13.89 and 20.83 ms. At 144 Hz those correspond to two and three refreshes. Compare `arrival_bins`, `capture_fps`, `evaluated`, `accepted_fps` and drain counts. A manual 60 cap can still quantize to three refreshes. No operating system cap is assumed.
4. Alternate the same two settings in **Real only**, then **X2 overlay**. Keep scene, game limiter, graphics settings, power, adapter, focus and output mode fixed. Use three runs per setting. Keep trace and HUD off for cost comparisons. Check independent game-process timing, budget skips, worker, fence, Present and credit waits. A faster capture stream can leave less time for each midpoint.

**Ctrl+Shift+F10** cycles the HUD. WGC/s includes drained frames. Accepted/s counts published private copies. Capture submits/s and FG/s count successful QWFG Present calls by kind. F3 measures the game independently. Game FPS and physical scanout remain unavailable in QWFG. An FG submission can contain the same picture as an endpoint.

### Check the screen separately

1. Select **System WGC + trace and marker** or **Paced WGC + trace and marker** with X2 overlay. Keep the HUD off. Record a short steady pan using an external high-speed camera aimed at the bottom center and nearby moving detail. At 144 Hz prefer 480 fps or faster, with short exposure (e.g. 1/1000 s) and fixed focus. A screen recorder can miss the excluded overlay.
2. Step through the video. The 56×12 gray patch has a lighter **left** block for capture or **right** block for FG. Three middle bars encode the low three bits of the newer source ID, least significant on the left. Look for capture A, FG B, capture B. Compare moving edges outside the patch to both endpoints. A visible FG marker establishes that image reached the filmed region. It cannot establish distinct interpolation, full-panel scanout or latency. Camera aliasing, rolling shutter and repeated exposures can hide or split a refresh. Check a **Real only** control with the marker.
3. Stop normally. Find **qwfg-trace.csv** in the session ZIP for an output session with trace. The first 8,192 attempts are retained, with omissions counted at stop. Rows contain session-local chain token, QPC frequency and call bounds, B ID, kind, token, signed HRESULTs and available DXGI IDs. Retries share a token. Blank fields mean unavailable or unsampled. A sampled OS ID can match an **earlier** row via `matched_token`. Missing matches do not establish drops. Trace adds work and changes a tiny part of the image. Capture only has no output trace.
4. Optional external [PresentMon](https://github.com/GameTechDev/PresentMon/blob/main/README-ConsoleApplication.md) comparison with an already available console tool and existing permissions, for example `PresentMon.exe --process_name QWFG.exe --process_name javaw.exe --qpc_time --timed 20 --terminate_after_timed --output_file compare.csv`. Substitute the actual game executable. Separate PIDs and SwapChainAddress values. QWFG has one composition swap chain. The HUD is a separate layered GDI window. Compare matched time windows. The CSV chain token is local, not an address. CPUStartQPC can precede Present. For exact joins use ETW Present-start QPC inside a single call's begin/end on the same process and chain, rejecting ambiguous matches. OS events are still indirect evidence. No ETW tool is required or launched by QWFG.

## 1.0.3.4 · Compare Native and Half FG

**Native** remains the default. **Half FG** interpolates at half width and half height, then enlarges only the generated image on the GPU. Real images and output stay at the original dimensions. At 1920×1080 the working size is 960×540. The engine processes one quarter as many synthesis pixels, but its optical flow already runs at a lower resolution. The overall speedup can be much smaller or zero. **Thin text, HUD edges and fine texture can alternate between sharp and soft.** Return to Native if this is distracting.

1. Extract the ZIP to a writable folder, open QWFG.exe and choose the game window and adapter. Start with **X2 / Game overlay / Native**. Use Ctrl+Shift+F11 to stop.
2. Under **Output mode** select **X2 / Game overlay / Half FG** and repeat with the same source maximum, display and scene. Both choices also exist for corner preview. Compare like with like. Check the system capture border, keep game focus and stop before changing settings.
3. In **qwfg.log**, confirm `fg_path` and `work`. Compare 5-second intervals of `budget_skip`, `gpu_ms`, `worker_submitted_ms`, generated and real Presents, and credit waits. Time the game process separately. The app cannot see which game shader pack is active.
4. For a controlled test, repeat both paths with game shaders enabled and disabled separately. Keep the same world, camera route, HUD, resolution, power state and game limiter. Compare at least three alternating runs. Check small lettering, foliage, camera turns and camera stops.

Half FG requires a working size of at least 64×64, linear Vulkan blits and support for the full-size shared input as a transfer source. Unsupported configurations fail explicitly. Choose Native in that case. Capture only and Real only skip interpolation. See [TESTS.md](TESTS.md) for the isolated benchmark.

External X2 interpolation for one selected SDR window. The goal is an ordered stream of real frames with a generated midpoint between adjacent frames. **Game testing is still required.** Successful overlay Presents can include identical images. Neither their count nor a compute benchmark measures game FPS or scanout.

## Patch 1.0.3.3

A conservative adaptive pacing guard handles a late successful real
submission followed too quickly by an optional midpoint. Require half
a display period of host-side spacing from the previous real completion
(about 3.47 ms at 144 Hz). Shift only the optional midpoint within its
original window; if it cannot fit, skip interpolation and keep the real
due immediately, subject to source time and native credit. Never extend
the midpoint cutoff or the original real target to accommodate the shift.

The log adds skip_pacing, pacing_delayed_jobs and short_present_gap_to_mid
and short_present_gap_to_real. These count host scheduling events, not
physical scanout. The guard can reduce generated-frame coverage during
compressed arrivals; actual smoothness and FPS must be evaluated in games.
Shaders, capture, GPU copy protocol and DXGI latency remain unchanged.

## Patch 1.0.3.2

This limited patch retains the existing interpolation algorithm, frame
pacing and presentation settings. Recheck the deadline after shared
texture acquisition and immediate-context contention, skipping obsolete
copies. If a cancelled input transaction already flushed B and returned
its key to zero, reuse those exact pixels as the next A when IDs match.
No CPU image readback is added to the live path.

The interval and session log count capture, shared input, private result
and back-buffer copies separately. The logical_copy_mib_s field counts
one BGRA frame payload per copy, not measured VRAM bandwidth, and excludes
internal shader traffic. Session totals distinguish input copies avoided
after acquisition, cancelled inputs retained/reused, and back-buffer
copies skipped at freshness checks. Real game FPS impact remains unknown.

## Patch 1.0.3.1

This is a small correctness patch based on 1.0.3. No interpolation
algorithm, GPU texture protocol, capture cap or swap-chain latency
setting has changed.

- A definitively rejected result for the active ticket now promotes its
  real frame immediately (never before the source timestamp or without
  a native credit). A rejected stale ID cannot affect a newer ticket.
- A retry delay belonging to an expired real ticket no longer carries
  into the next one, including replacement before an explicit expiry
  check. Capture and presentation now reject frames at the same exact
  maximum-age boundary.
- Stale arrivals no longer erase the current admission reason.
- Logs distinguish jobs which abort before submission, jobs which do not
  publish a result, active midpoints rejected before cutoff, and measured
  worker duration for actually submitted jobs. The detailed HUD displays
  the submitted-duration mean, early rejection and pre-submit abort counts.

The previous 1.0.3 behavior and physical test limitations still apply.

## What changed in 1.0.3

The 1.0.2 game reports showed sustained GPU contention (roughly 13–18 ms
mean interpolation in several full-overlay sessions), repeated late work,
and roughly 16–18 ms real-frame credit waits. The interpolation algorithm
and GPU-only image path are unchanged.

- **Dynamic X2:** Auto (default) caps accepted frames at about half the monitor
  refresh (up to 144 FPS), but schedules each eligible pair from the measured
  source and arrival intervals, not a fixed 30/60/72 FPS cadence. Manual
  caps remain available. Very slow, discontinuous or mismatched pairs fall back.
- **Real priority:** The presenter acquires a native credit before launching
  optional GPU work. Submitted jobs retain their timing even if their midpoint
  expires. A measured over-budget job suppresses similar work for up to one
  second before a new probe. Missing credits and late jobs promote the real.
- **Presentation trial:** Both output modes use three buffers and maximum DXGI
  frame latency two, instead of one. This can reduce credit stalls but may
  increase queueing latency. It is not a proven physical performance improvement.
- **Diagnostics:** Ctrl+Shift+F10 cycles off, compact and detailed HUD (off by
  default). It shows 250 ms interval capture/present rates and phase means,
  not game-engine FPS. Logs record the same definitions over 5 s windows
  and a cumulative session summary at stop. GPU utilization is not measured.

## First run

1. Use Windows 11 x64 with a current graphics driver, a locally connected display and a windowed or borderless game. Windows 10 2004+ may work but has not been qualified. Avoid HDR, exclusive fullscreen, protected content and multi-monitor spans. Check that the game permits external capture and overlays.
2. Extract all files into a writable folder. Run **QWFG.exe**. No installer, administrator privileges, model, Vulkan SDK or network access is required. The C++ runtime is linked statically. Windows supplies the system DLLs and the graphics driver supplies Vulkan.
3. Choose the visible game window and adapter. Press **Refresh** after changing devices or reopening the game. The initial adapter is the one reporting most dedicated video memory. For a hybrid laptop, select the GPU running the game first. Matching the D3D11 and Vulkan devices does not control routing inside the desktop compositor.
4. Use **Capture only**, **Real only**, **X2 / Corner preview**, then **X2 / Game overlay**. Start with Auto. For a controlled A/B comparison, set the game limiter and QWFG source cap to the same rate (e.g. 60 on 144 Hz). The selector limits accepted source frames. It does not change the game or monitor settings.
5. Click **Start capture** and return focus to the game. The green session indicator and Stop control remain in QWFG. Windows manages the capture border. Preview draws a small, non-interactive X2 view in the top right. Overlay covers the selected window. Both are click-through. The first real seeds history. Interpolation requires the next real and adds delay. A busy GPU or output can reduce generated coverage.
6. Press **Ctrl+Shift+F11** at any time or return to QWFG and click **Stop**. The app refuses to start if the stop shortcut is unavailable. Focus loss hides the overlay and discards inputs while the capture session remains open. Stop ends capture. Resize, minimize, a different display, device errors or source closure end the session. Restore the game and restart capture. On a reported GPU fence timeout close QWFG and restart.

| Mode | Active work |
| --- | --- |
| Capture only | WGC and bounded D3D11 ownership copies |
| Real only | Capture plus paced DXGI real-frame output |
| X2 preview or overlay | Real output plus ReallyZero / Compat, phase 0.5, if refresh permits |

QWFG reads the configured Windows display frequency, allowing 1 Hz for fractional modes. Auto chooses approximately half of this frequency; X2 uses actual eligible source cadence below that maximum. Manual 30/60/72 caps permit up to 60/120/144 output presents/s. If the frequency is unknown or too low for the chosen X2 target, the app reports real-only output. Lower the source cap if appropriate. An actual X2 session requires Vulkan 1.3, synchronization2, maintenance4, extended storage formats, BGRA sampling/blits and Win32 keyed external memory on the selected physical GPU. A failed import stops the session. There is no CPU image fallback.

## Read the results

The panel shows cumulative capture and successful Present counts with session mean durations. A dash means no sample. The local **qwfg.log** records five-second interval rates, timing means and skip counts, plus cumulative session totals on orderly stop. HUD uses the same definitions over 250 ms windows; short windows can fluctuate. Idle and paused time count in log windows. Missing interval means are -1. Do not sum cumulative totals. Timing triples are count / mean / peak in milliseconds. A missing duration is -1. Signed clock ranges are count / minimum / mean / maximum, with a dash for empty ranges. Alpha 2 saves session telemetry locally without window titles or raw pixel images.

- WGC counts dequeued frames. Accepted counts follow timestamp, focus, source cap and pool checks. Mailbox replacements and abandoned real tickets are separate.
- Jobs, completed GPU calls and successful generated Presents are different counts. A generated slot may show an endpoint on static content, cuts or motion failures. Late, skipped and expired work never increments successful Presents.
- Capture copy includes WGC release. Back-buffer copy covers host preparation. Vulkan timestamps cover interpolation including its output blit. Submit/fence wall time includes queue contention. Worker time also includes interop. These measures overlap. Present call time excludes waiting for a credit. Real and midpoint ages use WGC QPC times, with the midpoint time halfway between inputs.
- The game may slow down or exhibit ghosting, especially during camera movement, occlusion, HUD changes or cuts. No game motion vectors or depth are available. The validation target is less than 10% game FPS loss. Physical performance, visual quality and compatibility remain unverified.

## Diagnose a burst or freeze

Start with the same cap and resolution in Capture only, Real only, then X2. Keep focus on the game. Inspect the interval and final session lines in **qwfg.log** for each mode. A successful capture-only run has zero Presents and jobs. Real-only has zero generated Presents and jobs. In X2, the clock warning means real-only fallback until a trusted pair is available.

- `WGC = drained_extra + focus_discard + evaluated`. Only the newest frame in each batch is evaluated in focus. `invalid_stamp` separates zero/nonpositive, duplicate, backward, future and old in that order. A repeated old timestamp counts once per evaluation as a duplicate. `raw_age` is host minus WGC time for positive evaluated stamps. Negative values mean the stamp leads. Compare `raw_delta` with local `arrival_delta` for successive focused evaluations. No offset is applied.
- `limited` records cap drops. `pool_busy`, `copy_expired` and `copy_focus_lost` separate ownership failures. `accepted` counts distinct timestamps published to the mailbox. Different timestamps can still have identical pixels. `lead_over_1ms` and `clock_real_only` describe subsets of accepted frames.
- `capture_copy_host` now covers attempted ownership copies, including failed attempts. Check `surface`, `context_enter`, `pool_query`, `copy_end` and `frame_close` for spikes. `drain` and `capture_flush` are separate. These are host durations. Context entry includes time waiting on the D3D11 runtime lock. The counters do not identify the cause of a driver stall.
- `focus_reset` counts focus losses. `idle_hide` counts prolonged output gaps without clearing the mailbox. `source_gap` marks a large timestamp step. The `skip_*` counts partition admission skips by the first failing guard, including source/arrival cadence, sequence, clock, output pressure, worker availability and budget. A skipped job is distinct from a submitted job missing its deadline.
- `lead_over_1ms` is now descriptive only. `clock_real_only` counts accepted frames marked untrusted after repeated anomalies. `skip_clock` also covers pairs with excessive change in clock lead.
- `no_credit_mid` and `no_credit_real` split failed first credit checks. `credit_wait_mid` and `credit_wait_real` give completed waits by starting phase, in count / mean / peak ms. A wait can span multiple tickets. `credit_cancel` counts waits abandoned on focus reset or orderly stop. `credit_probe_hit` counts successful zero-time probes after another event wins. `mid_lost_credit` counts midpoint expirations seen by the scheduler while still missing a grant. These are host observations. `max_frame_latency` is the value read from DXGI, or zero without a swap chain.
- `pending_seen` counts arrivals evaluated with a pending ticket. A stale candidate leaves it intact (`pending_kept`). Actual replacements (`replaced_real`) split into `replace_mid_pending`, `replace_after_mid` and `replace_real_only`. The overlapping subsets `replace_missing_credit` and `replace_expired` indicate missing permission or an already expired ticket. Mailbox replacements happen upstream.

See [TESTS.md](TESTS.md) for the offline benchmark, manual A/B procedure and log sharing. [ARCHITECTURE.md](ARCHITECTURE.md) describes synchronization, limitations and the upstream fix. The wrapper and adapted LarpFG code are MIT licensed. ZeroFG and Vulkan headers use Apache-2.0. See LICENSE, NOTICE and licenses/.
