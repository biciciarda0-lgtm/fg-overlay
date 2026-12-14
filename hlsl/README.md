# LarpFG HLSL 0.2.6 Alpha — Live Present / Capture Bottleneck Fix

Independent experimental Windows X2 frame interpolation. Reborn/RIFE and main are unchanged. No AI model downloads, Vulkan, ncnn, CUDA or TensorRT dependencies. Windows 10/11, WGC and DX11 feature level 11 hardware required. Extract the whole ZIP and run larpfg-hlsl.exe next to the DLL.

Install the [Microsoft Visual C++ v14 Redistributable for x64](https://aka.ms/vs/17/release/vc_redist.x64.exe) for the native DLL and benchmark. Keep the matching EXE and DLL together.

## Live output in 0.2.6

A transient lack of DXGI credit used to reject otherwise feasible midpoint work before dispatch. The old busy counter also combined two causes. Neither that counter nor an isolated compute benchmark can identify the source of a live stall.

- **Admission.** Compute can start while the previous Present is draining. All profiles retain GPU cost, host deadline and completion checks. One pair can be outstanding. Each dispatch requires a successful real Present since startup, reset or the previous dispatch. After two output losses without a complete midpoint/real success, allow 100 ms for real frames alone before trying again. Losses include a real displaced while waiting for output after a midpoint. A blocked output cannot accumulate work.
- **Presentation.** Only the output thread consumes swap-chain credit. It waits on capture/stop, credit and a deadline timer together, with an 8 ms maximum housekeeping interval. A consumed grant survives ticket replacement, focus reset and late compute on the same chain. Rebuilding the engine replaces the handle. A busy DXGI Present retains the grant and prepared copy for the same ticket and retries after 1, 2, 4 then at most 8 ms. A newer ticket replaces the copy. Only unfinished midpoint GPU work uses a 0.5 ms query retry, bounded by its original deadline. A real bypasses that query. Both draws recheck expiration before Present.
- **Latency.** Keep maximum frame latency 1 and Present(1, DO_NOT_WAIT). A deeper queue could add a frame of delay. No hardware comparison justifies it yet. Capture never waits for credit. Device-only capture pool creation and frame reference allocation are outside the explicit context lock. Capture and compute still flush for event progress. DXGI and host waits run outside that lock. Driver internals, the shared queue and current native calls can still stall. GPU work already submitted cannot be cancelled.
- **Scope.** No HLSL, profile quality, benchmark workload or live pixel path change. The offline benchmark excludes this scheduling change. The 144 Hz replay fixes the prior real's timing and varies credit arrival across 60 independent opportunities with 1 ms simulated compute. Its 15 legacy versus 60 admitted and timely midpoints test the policy under those assumptions only. Additional tests cover late 60 Hz credits, repeated busy responses, starvation and recovery. Win32 auto-reset events simulate the credit handle. Physical DXGI behavior and gameplay remain unverified.

### Reading schema 3

The local 10-second windows and session summary retain the earlier counters. Compare these new measurements across modes.

- `real_credit_miss` and `mid_credit_miss` count unsuccessful immediate checks. `credit_wakes` counts grants consumed during blocking output-thread waits. `real_still_drawing` and `mid_still_drawing` count actual DXGI busy returns. The two causes sum to the corresponding busy attempts. Retry counts are sensitive to the waiting policy. `real_native_expired` counts age limits reached inside a draw.
- `*_n/avg/max_ms` gives observed sample count, mean and peak. `*_n=0` means inactive or unavailable. Lock wait and hold cover explicit capture, submit, Present preparation and metrics critical sections, accumulated per native attempt. Setup covers timestamp preparation and capture pool allocation. Copy, GetBuffer, event checks, flushes, credit checks and the Present call have separate CPU wall times. These intervals overlap. Avoid adding them.
- `credit_wait`, `drawing_backoff` and `gpu_query_wait` are measured sleep slices on the host. Capture, stop or a timer can interrupt each slice. Multiply count by mean for approximate total sleep time. Only `capture_gpu_fresh` and `present_gpu_fresh` in this group use newly observed asynchronous GPU copy timestamps. Stale last readings are excluded. No per-attempt disk logging, pixel readback or new GPU queries.
- Capture only exercises the producer. Real only adds the output path without compute. X2 adds compute timing. A large capture lock wait coinciding with long submit holds warrants a controlled comparison. A large Present call can occur even with DO_NOT_WAIT. A timestamp spike alone cannot isolate driver or game contention.

## What changed in 0.2.5 (historical)
Logging-only update; the DX11 engine, HLSL shaders and scheduler algorithm are unchanged. UI rates and Auto budget still update every second. The log uses schema 2, Unix timestamps with milliseconds, and session start/engine/stop records.
- One report per roughly 10 seconds: interval counter deltas (do not sum session totals), time-weighted average rates and min/max of sampled one-second rates, worst host capture/draw times and Present gaps. Status/tier changes are logged no more than once every three seconds; intervening changes are counted. Engine creation logs adapter and resolution.
- Distinct GPU batches observed by the existing one-second sampler are aggregated separately by tier and engine instance, with per-stage average/maximum and the number observed/invalid. These are sampled GPU intervals, not every pair; skipped passes are omitted. The last readings may be stale. Rolling age and gap percentiles use the most recent 240 successful Present observations, not the entire window/session.
- Press **Stop** and wait for the stopped status before copying larpfg-hlsl.log. The final partial window and full-session summary include the remaining counts and peaks, including short sessions. Forced termination or a blocked capture shutdown can prevent the final report. Timing includes startup and inactive periods, and the last partial interval contributes to averages but not rate extrema when shorter than 0.5 s.
- No frame pixels or new GPU queries are logged; file I/O remains on a bounded background queue. Log writes can be dropped on queue saturation, with a dropped count. The log is local and rotates at 10 MB. These figures are not game FPS, scanout, unique generated frames or input-to-photon latency.

## What changed in 0.2.4

[Historical audit and laptop observations](HISTORY-v0.2.4.md) compare 0.1.2, 0.1.8.1, 0.2.0 and 0.2.3. The 0.2.4 EXE requires the matching DLL because two calls now carry host time limits.

- **Newest real first.** Take the fresh mailbox frame before retrying an old real or midpoint. Check again before drawing. When a pending slot is displaced, the new real is due immediately. Absolute deadlines, one pending pair, the capture pool, the independent real path and nonblocking Present remain. A successful midpoint retains its real deadline.
- **Deadline checks.** A short callback interval now limits the immediate slot even when the WGC delta is longer. Auto compares its one-second history with the smoothed interval. Rust passes the remaining admission margin into DX11. After acquiring the context, the engine can refuse a late dispatch, skip a late midpoint copy or abandon the midpoint before Present. The real frame can use the reserved slot. A native call already in progress cannot be cancelled.
- **Auto.** Only completed midpoints and compute-related misses from the active tier enter the compute miss ratio. Three consecutive overload rejections, unfinished prior compute or misses last seen waiting for compute can lower the tier early. A late host arrival, a busy output slot or a displaced pending real interrupts that streak and inhibits promotion. A reseed creates no extra eligible miss. The active estimate ages out after two unsampled windows. Inactive estimates survive up to five unsampled windows so the three-window recovery test can consult them. Missing timings never promote. Focus/outage reset discards pending measurement history while retaining the compute completion fence.
- **GPU setup.** Each dispatch replaces all shader resource slots. Clear unordered access views after every pass, then release shader resources and shader once at the end. No shader edits, new passes or CPU pixel access. Copy timers poll once per new copy. Ticket retries reuse the prepared buffer and sampled duration. Seeds, idle pair metrics and previously completed retries avoid redundant context locks. Keep capture and compute flushes for event progress.
- **Coverage.** In addition to 45 single-pair comparisons, the offline WARP harness checks four 16-pair sequences (each fixed tier and a rotating tier), cached versus recomputed descriptors, prior motion and scene flags, packed HUD, cuts, changed pixels and cold reseeds. Deterministic Rust replays exercise the production scheduler. No physical performance result is implied.

## Measure your GPU offline

Extract the entire ZIP into a writable folder. Double-click **larpfg-benchmark.exe** for 1920×1080. The console may close on completion. Each run appends a UTC-stamped report to **larpfg-benchmark.log** beside the executable. No game, display capture, network connection or model download is needed. For 2560×1440 open PowerShell in the extracted folder and run:

```powershell
.\larpfg-benchmark.exe --1440p
```

### Hybrid laptops

Run these commands from the extracted folder. Replace `0` with an index reported on **this machine**. Never assume a particular index corresponds to an RTX 5060 Laptop or Radeon 780M.

```powershell
.\larpfg-benchmark.exe --list-adapters
.\larpfg-benchmark.exe --adapter 0
.\larpfg-benchmark.exe --adapter 0 --1440p
.\larpfg-benchmark.exe --adapter 0 --compare-setup
```

Enumeration lists DXGI hardware ordinals, names, vendor/device IDs and locally unique identifiers (LUIDs). Indices can have gaps and can change. Explicit selection verifies the created device's LUID. Invalid indices and creation errors fail without switching devices. The default still uses D3D11 hardware selection. Check the reported device in each log. Benchmark selection never changes WGC or enables cross-adapter frame generation.

`--compare-setup` runs the 0.2.3 per-pass binding cleanup followed by 0.2.4 pair-end cleanup on identical shaders and inputs, with separate warmups. This compares native setup only. Thermal drift and fixed order can bias the comparison. GPU timestamps do not measure CPU call savings directly. For a whole-version comparison run each release from its own folder, match the actual adapter and resolution, and compare the same `pan-patch-hud-v1` workload and tier. Do not compare different adapters as a version change.

The benchmark requests a hardware D3D11 device with feature level 11.0, prints the actual DXGI adapter and fails if hardware creation fails. WGC may choose a different device. The separate `--warp-smoke` command explicitly uses the software rasterizer at 128×96 with four warmup and four measured pairs per tier. These software timings cannot predict hardware performance.

**How to compare runs.** Keep resolution, reported adapter, driver and power mode the same, close heavy background work, then run the same command three times. Compare the Total median and p95 for each tier together with the valid-pair count. Preserve the log if comparing versions. This is one synthetic workload. It excludes WGC, capture and presentation copies, Present, game contention, display scanout and input latency. Lower compute time alone cannot establish a change in game FPS.

- Eight pre-uploaded RGBA frames loop through camera motion, a moving patch and a fixed reticle. Every tier starts at the same phase with cleared history. Each hardware run uses eight warmup pairs then 64 measured pairs per tier. Auto selects a tier in the live scheduler and has no separate shader pipeline.
- The benchmark and DLL share shader bytecode, resource setup, cached Census, ping-pong history, dispatch order and timestamp boundaries. Four independent asynchronous query sets cover four consecutive pairs. A bounded batch drain happens outside the measured region. No pixels are read back. The live application continues to use nonblocking polls and a single in-flight compute pair.
- Each valid batch of timestamps covers Census, Global, Match, Median + Scene, Detail, HUD and Warp. Total is calculated per pair from all seven intervals before computing statistics. Marker overhead is included. Median averages the two central values for even counts and p95 uses nearest rank. Disabled stages say `skipped`. Disjoint, incomplete or zero-total samples are excluded. Fewer than 75% valid pairs yields `unavailable`, with no CPU timing substitute.

## Scheduling and diagnostics

- All profiles use a separate per-tier average (50% newest sample) and decaying peak (75% retention), taking the larger for admission. Unique pair IDs are counted once. Old-tier and invalid results cannot promote a tier. Estimates expire after two unsampled one-second windows while active or five while inactive. A rebuild resets pair IDs and history.
- Auto can step down after three consecutive compute-related misses before the next log update. Retries do not count as separate misses. The same window cannot cause a second downgrade. Promotion still requires three low-pressure windows with fresh timing and avoids a recently overloaded target. Manual tiers stay fixed.
- A shorter observed source interval can immediately shorten the slot. A longer interval changes the estimate gradually. Host deadlines keep the guard and 0.75 ms minimum remaining-time check. Estimated overload allows at most one trial per eight denied opportunities with at least 2 ms remaining. A pending compute event still blocks dispatch. Output pressure uses the recovery rule above. Real frames with no midpoint are due immediately.
- `real_slots` and `mid_slots` count scheduled real frames and eligible midpoint opportunities. Seeds, pending-real reseeds and superseded inputs never enter midpoint admission. `mid_dispatches` includes `probe_dispatches`. `gpu_busy` counts unfinished prior compute, `output_slot_busy` counts opportunities suppressed by the real-success or output recovery guard in schema 3, and `budget_skips` counts estimated overload. `deadline_skips` includes `mid_expired_after_dispatch`. `mid_gpu_wait` and `present_busy` count retry responses, not dropped frames. Only successful Present calls count as output, including possible duplicates. A missing estimate is -1.
- `total_present_fps` is successful real plus midpoint Presents per second, including duplicates. `real_busy_attempts` and `mid_busy_attempts` split output retries by slot. `pending_reseeds` counts replacements with an older slot still pending, outside the new midpoint opportunity count. `native_submit_late` is a subset of `deadline_skips`. Host draw times cover native attempts including availability checks and copy setup. GPU copy times are asynchronous samples and may repeat.
- Constants are uploaded three times per pair (two Census levels and one shared block). The HLSL is unchanged from 0.2.2. The offline WARP harness compares the shared dispatch output byte-for-byte to the independent per-pass bindings on all 45 cases and retains the v0.2.1, temporal, scene-cut and HUD regressions. No physical GPU claims.

## 0.2.2 Alpha (historical)

- The independent forward/backward RGB search and Detail reject candidates when the center residual alone exceeds five times the best mean plus rounding slack. Repeated winning Detail vectors cannot win a strict tie. Warp can reject the two-tap context test after one tap. Search radii, validation thresholds and tier features are unchanged. Branch divergence and driver optimization can change the cost. Hardware FPS impact remains unmeasured.
- The WARP suite compares 15 synthetic scenes across three tiers with the frozen v0.2.1 shader from 4472d25. It checks motion, confidence, scene decisions and output (at most one channel step). Rotation, zoom and fast sprite occlusion test parity, not absolute quality. Existing ground-truth and temporal tests remain.
- The once-per-second log and UI show the latest sampled compute pair. Census, Global (predict + resolve), Match, Median + Scene, Detail, HUD and Warp share eight timestamp boundaries in one disjoint query. Tier codes 0/1/2 mean Quality/Balanced/Performance. A skipped stage was disabled by tier. Unavailable indicates no valid batch. Pair 0 means no completed batch. IDs restart on engine rebuild. The budget includes all intervals from first to last marker, excluding capture and presentation. Sampling targets every fourth submitted pair and tier changes, with one outstanding batch and non-flushing polls. GPU timings exclude queue delay before the first marker.
- Admission tracks spikes immediately and decays the peak by 25% per cheaper sample between diagnostic updates. Existing guards and bounded probes remain. Frame::timestamp() in windows-capture 2.0.1 exposes SystemRelativeTime. Only deltas inform cadence. Repeated, reversed or widely separated timestamps reseed history. Missing samples fall back to host intervals. Host gaps independently invalidate pairs and host deadlines still apply.
- The 0.2.2 executable required the matching 0.2.2 DLL. The live path reads timestamp metadata only, never pixels. Real GPU frame loss, scanout timing and game compatibility require hardware testing.

## 0.2.1 Alpha (historical)

- Warp checks revalidated detail even when the base vector is zero. WARP tests both zero and incorrect nonzero base motion with a valid prior and a cut.
- All profiles check matched flow and warp timestamps before submission. Only Auto changes tiers. Overload probes remain limited to one per eight eligible attempts with at least 2 ms left. No midpoint dispatch while the previous compute event or swap chain slot is unavailable. Already submitted GPU work cannot be cancelled.
- A lost capture, mailbox overwrite or clock discontinuity reseeds motion and HUD history. Intentional source limiting does not count as loss. A newer frame supersedes a pending midpoint and gets an immediate real slot.
- Midpoint Presents include duplicates such as scene-cut fallback. No pixel comparison or unique-frame count. Real and midpoint ages measure host time since capture callback. Pair IDs identify compute samples within each engine instance. The overlay UI and log identify the single WGC adapter.

## Repeatable live comparison

Use AC power, the same laptop power mode, GPU routing, driver, display refresh, borderless resolution, graphics settings and repeatable in-game replay. Record the game GPU and the overlay's logged WGC adapter separately. Disable the motion diagnostic. Use a separate game frame-time counter for all four modes. Start with a game cap of **60** and set the app source cap to **60** in all three live runs. Check the active Windows refresh rate and keep the same scene, camera path and focus. Record any focus loss or outage separately. Repeat at other caps only as separate groups.

1. **Baseline** — close the overlay and collect the game's FPS and frame times.
2. **Capture only** — repeat with WGC and ownership copies. Stop from the app.
3. **Real only** — repeat with capture, overlay copy and presentation. Ctrl+Shift+F11 stops the overlay.
4. **X2** — repeat with the chosen profile. Use Auto for the initial comparison and record tier changes. Repeat a fixed tier separately if needed.

Warm up for 15 seconds and measure the same following 60 seconds three times per mode. Save each run's `larpfg-hlsl.log` segment with version, cap, mode and adapter. From v0.2.5 onward sum only non-overlapping window counts within the measurement interval; the session summary covers the entire run including warm-up. For older releases use differences of cumulative counts. Compare game frame times and median game FPS separately from captures, mailbox replacements, real and midpoint Presents, busy attempts, deadlines, host peaks, copy samples and p95 gaps. A source limit does not guarantee that rate. Present success cannot prove scanout or unique images. The shared GPU queue, lock contention, WGC and compositor can still delay output. Neither benchmark timing nor software tests validate gameplay speedups.

## 0.2.0 Alpha — adaptive temporal engine

This is an experimental **X2** alpha, not a verified speedup on a physical gaming GPU. The independent HLSL branch keeps the DX11/WGC same-device GPU frame path, bounded real-frame-priority pacing and the v0.1.9 camera predictor. Neither main nor Reborn/RIFE is changed.

- Adaptive detail: Quality and Balanced dispatch an 8×8-pixel subgrid. Coherent high-confidence 16×16 motion is unchanged; ambiguous subtiles compare neighboring forward/backward hypotheses on a symmetric five-sample RGB patch. A validated prior pair's backward vector may be reprojected into the current pair. Quality can test four quarter-pixel refinements. Every proposed detail vector must independently pass the existing per-pixel Warp confidence/color/context checks; existing accepted hypotheses keep priority. This is not a dense semantic flow estimator.
- Temporal history: filtered motion, confidence and scene flags ping-pong entirely in VRAM. Cuts, reseeds, focus loss, device/size changes and dropped/discontinuous pairs discard invalid history. Quality additionally stores four independent saturating 4-bit pixel stability ages per 2×2 R32_UINT texel. After seven unchanged pair comparisons a stable pixel can remain unwarped even without a sharp edge; changed pixels clear immediately. This is a screen-space heuristic, not game-provided HUD data.
- Performance skips both detail and HUD passes and retains the 0.1.9 image path. Balanced runs adaptive detail but not the HUD age pass; Auto selects the tier with the existing asynchronous compute/deadline and real-frame priority controller. These are workload limits, not speed guarantees.
- Optional motion diagnostic colors generated frames using signed XY motion and confidence. Real frames remain ordinary; expect alternating diagnostic and real images. Switch it off for normal play.
- Explicit Save game profile stores the selected source cap, mode and GPU tier in a local file under LOCALAPPDATA/LarpFG, keyed by executable path. The profile loads when that executable's window is selected. If the process does not permit executable metadata queries, profile save is unavailable. No profiles are transmitted.
- Bounded rolling p50/p95/p99 arrival-to-successful-Present age and p95 successful-Present gap. These are host measurements, not scanout or input-to-photon latency; no game-render FPS counter is inferred.
- WARP regression includes prior-motion recovery with a deliberately unreliable current grid, cut rejection, packed HUD age changes/resets, known camera and object midpoint cases, plus v0.1.9 parity for the underlying motion field and Performance output. The software-renderer regression is not a physical GPU timing benchmark.

**Not in this alpha:** X3/4, cross-adapter FG, semantic HUD detection, HDR or certified game compatibility. These require measured hardware/pacing/transfer validation. The 1–2 ms and under-5% base-FPS-loss goals remain targets, not results. Do not use diagnostic mode to judge final image quality.

## 0.1.9 parallel camera search and discrete boundary recovery

The full-resolution camera predictor distributes the previous four 64-lane search partitions across four independent GPU workgroups instead of a single 256-lane workgroup. A tiny 4×1 RGBA32F candidate texture and an extra GPU-only resolve dispatch preserve the original 36-point sampling, search ranges, candidate order, scores and tie rules. This is intended to increase GPU scheduling parallelism rather than reduce total comparisons; the added dispatch can offset any gain on some GPUs.

Quality and Balanced now try discrete neighboring motion hypotheses only where the ordinary full-resolution warp has substantial color disagreement and the local flow field is discontinuous. A candidate must have reliable flow, valid sample bounds and a strong symmetric RGB match at the output pixel and two context taps. When no candidate passes, the original occlusion fallback is used. Performance retains the previous warp. Scene cuts and static HUD edge protection remain ahead of the new path. No extra full-frame surfaces, CPU pixel access, models or runtime dependencies.

The independent implementation is informed by parallel candidate evaluation in GhostFrame (WGSL) and local motion hypotheses in ps5-framegen (HLSL); no third-party source copied. This is not semantic HUD recognition or a complete disocclusion solution. The WARP harness compares all three tiers with a frozen 0.1.8.1 reference (predictor/flow parity and Performance output), exercises two controlled motion seams and keeps the existing known-midpoint, cut, HUD and object gates. Real GPU throughput, input latency, and improvement in actual gameplay still need measurement.

## 0.1.8.1 performance profile quality correction

The initial v0.1.8 CI passed but its aggressive Performance tier's 18-point camera search introduced severe aliasing in fractional-cell camera motion (14,6 case MAE 79.559 instead of Quality's 0.000). Its +/-4px local range also lost most of the v0.1.7 moving-object quality gain (48px object's core MAE 69.521 rather than 5.011). Do not recommend that candidate. The maintenance package retains 36 global samples and +/-6 local range while keeping the reduced Census search and omitting the local quadratic fit. This focuses workload reduction on less destructive operations. Stronger regression gates now require Performance to retain coherent camera accuracy and object-quality gains. No claim of measured hardware speedup.

## 0.1.8 adaptive compute budget and real-frame priority

The default Auto profile starts at Balanced. Quality preserves the v0.1.7 shader algorithms. Balanced and Performance cap the independent RGB search at +/-6 pixels (48 even candidates plus at most eight odd refinements); Performance narrows the initial coarse Census search (9 instead of 25 positions) and skips the quadratic local refinement. All three keep 36 global RGB samples. All three preserve the same full-resolution warp, scene-cut/HUD checks and GPU-only frame path. They are bounded work profiles, not speed guarantees. Select Quality/Balanced/Performance manually to keep a fixed tier.

Auto uses fresh, tier-tagged asynchronous GPU timestamps (flow plus warp sampled durations) and the last diagnostic window's missed midpoint ratio to lower the tier under pressure; three good windows are required to raise it. The available compute deadline is the estimated half-source period minus a guard. A frame already too late is never submitted for midpoint compute; Every profile skips an estimated-over-budget submission and permits a bounded periodic probe instead of permanently disabling FG. No fresh samples for two windows clears the estimate. Skipped/seed-only/busy real frames are due immediately, not forced to wait an extra half period; if a pending midpoint expires, the real frame gets the earliest remaining slot. A successfully presented midpoint retains the intended paired real deadline. This does not prove actual display refresh or physical latency.

A capture device/size mismatch triggers a fresh native engine rather than submitting an incompatible pair; this is a compatibility recovery path, not claimed physical multi-GPU verification. The UI/log reports chosen profile, active tier, fresh timing, compute budget, estimated bypasses, deadline misses, tier switches and engine rebuilds. Asynchronous diagnostics and bounded mailbox remain. No new AI models, CPU readback or runtime dependencies.

The WARP harness retains frozen v0.1.4–0.1.7 references, verifies Quality's output matches v0.1.7, exercises all three tiers on 12 cases and checks per-tier static, camera, HUD, scene-cut and independent-motion results. Rust tests cover automatic downgrade, slow upgrade, fixed manual profiles, deadline admission, periodic probes, stale estimates and immediate unpaired real frames.

## 0.1.7 independently moving objects

When the global RGB predictor reports an approximately unchanged scene with exactly zero translation, changed local tiles can try an independent bidirectional full-resolution RGB search (bounded +/-8 pixels). Five source taps stay in registers. Expanding two-pixel rings stop early for a near-exact verified match; an eight-candidate odd-pixel refinement is available if needed. An independent four-point diagonal check must agree before the selected vector earns the verified flag. Unchanged Census blocks and verified static or moving regions resist median suppression; unverified blocks keep the previous Census/median fallback. This aims to reduce smearing of smaller objects into stationary backgrounds without applying the extra search to coherent moving-camera tiles. Worst case is 88 candidates per direction per eligible changed tile, plus validation; no new dispatches, textures, dependency, or CPU pixel access. Physical GPU cost is not yet established. The motion grid remains 16 pixels, arbitrary occlusion and large independent movement remain unresolved.

WARP regression now keeps the v0.1.4/0.1.5 references, additionally freezes v0.1.6, and tests 48px and 32px independently translating textured foreground objects over a stationary textured background. The tests require verified foreground vectors, improved interior midpoint error, preserved distant background, and no material regression in the region including occlusion boundaries.

## 0.1.6 pixel-precision camera motion and thin static HUD protection

GlobalPredict now caches 36 staggered, full-resolution RGB samples in group-shared memory and searches the same +/-64 pixel range on a 4-pixel grid. Four independent 64-lane reductions retain distinct candidate neighborhoods; 196 bounded pixel-level candidates refine the camera hint. The hint remains in quarter-grid units but can represent integer full-resolution pixel motion, including non-multiple-of-four displacements. With high global confidence, a five-point RGB cross verifies a candidate against its local tile and against zero motion before a fast path can bypass the existing Census search. Other tiles keep the bidirectional Census/local refinement and median/confidence/scene logic. Static screen-space pixels on sharp edges can preserve their current color when unchanged at both endpoints even if their coarse flow tile moves. This heuristic is not semantic HUD detection; it can miss dynamic/translucent HUD or preserve coincidentally identical edge pixels.

No new live dispatches, textures, CPU pixel access or dependencies. Fixed global workload: at most 1285 candidate evaluations of 36 cached-source samples (46,260 destination samples, plus the baseline score). Tile validation adds bounded samples and can avoid expensive local searches on coherent motion; overall physical GPU timing is not yet known. Local independent-motion accuracy and adaptive blocks remain open. WARP tests compare the frozen v0.1.4 and v0.1.5 shader references, require actual improvement on non-multiple-of-four camera shifts, preserve previous regression gates and exercise a one-pixel static crosshair over moving background. These tests are not actual game performance measurements.

## 0.1.5.1 review fixes

The frame scheduler assigns distinct 64-bit IDs to each midpoint/real presentation. A busy DXGI retry reuses the already prepared back buffer instead of repeatedly copying the same full frame; a superseding slot or terminal Present invalidates the old preparation. Diagnostics now use a bounded nonblocking queue and a dedicated writer thread, with a bounded drain only after capture ends. Live rendering still has no CPU pixel readback. The shader algorithm is unchanged. See [source audit](REVIEW-v0.1.5.md) for remaining hardware and quality risks. The displayed maintenance version is 0.1.5.1; Cargo uses the SemVer-compatible 0.1.5+fix.1 identifier.

## 0.1.5 coherent camera predictor and fractional fine refinement

A GPU-only GlobalPredict compute pass uses the existing 1/4 Census descriptors. A single 256-thread group evaluates a bounded +/-16-cell (64 full-pixel) translation search on 36 distributed samples and reduces the cost to a 1x1 GPU texture. Only sufficiently reliable predictions become additional local fine-search candidates; local costs and zero-motion protection still decide each tile. In non-exact, well-constrained fine matches, a bounded quadratic fit to adjacent candidate scores gives fractional motion (up to +/-2 full pixels). No readback or new live CPU pixel arrays. Timing includes GlobalPredict in Census/Flow. Global translation is not an affine rotation/zoom model; local 16px blocks remain and adaptive block sizing is deferred pending evidence. Extra work is fixed-size, but actual GPU time and gameplay smoothness are unverified.

The WARP regression harness uses a frozen v0.1.4 reference. It keeps the static, scene-cut and local-change checks, verifies global hint direction and midpoint MAE against synthetic translated ground truth, exercises faster camera motion and fractional refinement, and preserves descriptor equivalence. Gradual confidence/fallback is not a guarantee of safe interpolation in every game.

## 0.1.4 motion reliability and conservative scene fallback

The raw bidirectional block search, source descriptors, capture, real-frame scheduler and zero-CPU-pixel live path are preserved. Match emits per-direction confidence from patch residual cost and improvement over zero motion. Median uses the original 19-comparator median while preserving a reliable, locally supported center vector at larger motion boundaries, and reduces confidence if filtering displaces a less reliable vector. Warp additionally checks confidence before accepting an inverse-consistent sample. A single 8x8 GPU group samples motion confidence, transported consistency and coarse descriptors over the scene; if at least 48 of 64 samples are unreliable or have a flat luma jump, the warp emits the current real frame instead of guessing. This is a heuristic fallback for cuts, illumination jumps and unresolved camera motion, not full semantic scene detection. It may choose fewer interpolated-looking frames when uncertain; the successful Present counter is not a claim that each midpoint is visually novel. No live flag or pixel readback. The existing median/warp GPU timing includes the tiny scene-gate dispatch. New WARP tests preserve descriptor/raw search equivalence, check coherent translation against known synthetic midpoint ground truth, validate confidence range, and test static/flat-cut/local-change behavior. Hardware speed and game quality are not yet verified.

## 0.1.3 shader optimizations

In 0.1.3 the live capture/presentation architecture and scheduler were unchanged from 0.1.2. The four shader stages and their output formats were also unchanged in 0.1.3. The aim is lower GPU work without intentionally changing motion quality:

- Census: cooperative 10x10 luma tile in groupshared memory for each 8x8 output group; 100 source samples per full group instead of 576, per computed frame/level. All lanes reach the group barrier, including partial edge groups.
- Match: cache the five source descriptors per pyramid level/direction and skip already-evaluated candidates; retain the original search, cost and tie-breaking order.
- Median: 19-comparator componentwise median-of-nine network replacing 36 bubble exchanges.
- Warp: exact-zero-motion shortcut and deferred original-frame samples; same fallback rules.
- The 0.1.3 standalone CI regression compared precompiled optimized shaders with the 0.1.2 reference on synthetic static, translated and cut frames, including odd-sized inputs and cached descriptors, via the D3D11 software renderer (WARP). Its readback applies only to synthetic test textures in a separate executable, never to captured gameplay and never linked into the release. This is not a discrete GPU benchmark.

No measured RTX/AMD/Intel speedup or gameplay quality improvement is claimed until hardware testing. The previous 0.1.2 artifact remains available in Actions.

## 0.1.2 performance changes

- Absolute capture-rate limiter, not time since last accepted frame. A 40-Hz source capped at 30 must not automatically fall to 20 Hz.
- Event-driven wake + high-resolution Windows timer when available; no busy-spin or global timer-resolution changes.
- Source arrival clock estimates the actual interval and schedules the real frame on an absolute half-interval deadline. Midpoint and real-frame presentation are separate nonblocking operations. A midpoint that misses its deadline is skipped rather than sliding subsequent output deadlines.
- Bounded latest-frame mailbox and at most one pending real frame/associated midpoint. Real presentation no longer checks the optical-flow completion query. A busy compute pipeline reseeds from the newest real frame; no stale backlog.
- Do not hide/reset the overlay on each missed midpoint. Hide on focus loss or sustained presentation outage. DirectComposition flip swapchain uses three buffers with maximum frame latency 1; Present and composition/window calls are outside the explicit D3D11 multithread lock. Driver-internal synchronization may still occur.
- Separate capture-only and real-only diagnostics; real-only does not allocate interpolation shaders/textures or dispatch compute. Log accepted rate, limiter skips, capture drops, mailbox replacements, skipped mid/real frames, busy submit/mid GPU query/Present retry counts, per-second peak host time, input arrival-to-Present age and maximum gap. Disk logging outside stats lock.
- 72 FPS source-cap choice for 144-Hz testing. Shader algorithm/quality unchanged between 0.1.1 and 0.1.2.

## GPU pipeline

WGC texture -> bounded owned D3D11 textures (one GPU capture copy) -> same adapter and immediate context -> cached 1/8 and 1/4 Census descriptors -> coarse-to-fine bidirectional matching -> median -> consistency-gated full-resolution backward warp -> GPU copy to waitable DirectComposition swapchain. No live frame staging, Map, CPU pixel readback or CPU image arrays. GPU copies and metadata updates remain. This is not independent hardware async compute; capture and compute/present share an ordered immediate context with multithread protection. Capture exclusion is best effort; host callback times govern deadlines and ages, WGC timestamps inform cadence. Native driver or compositor delays may remain. Windows chooses the capture adapter; the overlay logs it. No physical GPU validation in CI.

## Build

CMake DLL, Rust frontend. CI compiles all actual HLSL entry points into embedded bytecode, runs standalone WARP shader regression and host-clock scheduler tests, and builds the release EXE and DLL. No third-party model weights shipped.
