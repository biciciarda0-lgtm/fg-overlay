# QWFG 1.1.0 Alpha 4.0 C · validation

## Alpha 4.0 Package C deterministic gates
`sync_engine_test` runs production-path `Source`, `Plan`, `SyncEngine`, `Publication`, `CompletionSlot`, and `RealAudit` across:
- 30, 60, 72, 80, 90, 120, 144, and 240 FPS @ 144 Hz (`priority40` Auto with `capInterval = period(144)` and `FractionalBudget` verifying fractional FG throughput at 80/90/120 FPS and 0 FG at >=144 FPS).
- Explicit 60 FPS user cap with 120 FPS input @ 144 Hz (`explicitCap = 60`).
- 68–90 FPS variable jitter @ 144 Hz and `realDiagnostic` uncapped mode.
- Early/late GPU results, busy slot draining, 18 ms and 35 ms GPU latencies, 50/120/200 ms stalls, preemption, focus reset, shutdown, and epoch/identity guards.

## Alpha 2.7 candidate gates (historical baseline)

## Alpha 2.7 candidate gates
`alpha27_replay` exercises isolated/outlasting/repeated GPU overruns under
fixed virtual cadence, probe rate limits, no late real hold, slow Present
and mixed clock rejection, and scale-change invalidation. The extended
`cadence_guard` fixture checks Alpha 2.7 on 18 asynchronous workload/cadence
combinations; clean 48 FPS and mixed 30 FPS remain identical to the control.
These are CPU policy simulations. They do not model Vulkan driver scheduling.

`adaptive_fg_load` tests non-consecutive GPU-pressure misses, sustained
headroom loss, CPU-only misses, history expiration and ninety consecutive
healthy completions before promotion. The Windows build, WARP and UI checks,
Linux GPU smoke and independent Defender checks are required before treating
an artifact as a build candidate. Live cross-API barrier batching still
requires physical hardware validation.

On the same game and scene, run 30 FPS and uncapped, comparing Alpha 2.6
and Alpha 2.7 (System WGC, Auto, X2 recovery / Alpha 2.7, fixed Balanced then
Adaptive FG). Record independent FG-off/FG-on game FPS, source/real/generated
submit rates, budget skips per second, bounded probes, scale switches, fence
time and frame-pacing gaps. Never publish synthetic rates as physical FPS.

## Deterministic checks (Alpha 2.4 historical baseline)

The reference is `f75a0e321ebf3a2bf6c6ae59a55015dd14fbdca1`.
Run the portable fixture from the repository root, or use CTest
`worker_phases` in an existing build.

```sh
g++ -std=c++20 -Iqwfg qwfg/worker_phase_replay.cpp -o /tmp/qwfg-worker-phases
/tmp/qwfg-worker-phases
```

At 144 Hz, the new fixture compares all original phase fields with detail
off and on for 96 inputs each at 30, 48 and 60 FPS. Repeat with a late
16 ms request, slow 8 ms draw, source hiatus and credit denial. Also
exercise replacement, stale IDs, a 48.4 ms drain across reset, unavailable
GPU timing, pre-submit abort, stop, post-join collection and trace overflow.
The intervals are synthetic. Windows WARP separately checks private copy
versus no-copy drain timing, key return and the attempt CSV header.

Compare stdout of `cadence_guard_replay`, `a2_replay` and `phase_replay`
against the exact reference using the same compiler and options. Require
byte-for-byte equality. The original table below remains the expected
Alpha 2.3 policy result. No replay simulates a driver or display.

## Controlled hardware comparison

1. Fix AC power, GPU, driver, 144 Hz, VRR/VSync, resolution, shaders and
   camera route. Warm up first. Use Native X2, Auto, System WGC, HUD off
   and **X2 stutter / Alpha 2.3** throughout. Test uncapped and game-capped
   30 FPS separately in shader Minecraft, then repeat in a demanding game.
2. For throughput, alternate trusted builds of the pinned source and
   Alpha 2.4 with trace off. Run at least three focused 120 s pairs,
   reversing order each pair. Record real and FG submits/s, FG/real,
   budget exclusions, replacements and independent game FPS and 1% lows.
   The old 46.31 + 43.65 uncapped and 28.17 + 25.12 capped rates provide
   context only. Compare matched runs.
3. For attribution, alternate **System WGC + trace and marker** (A) and
   **System WGC + trace, marker and worker phases** (B) in the same 2.4
   build for three 30 s pairs. Both use the same marker and sparse probe.
   This measures diagnostic overhead. For a cross-version tail comparison
   use ordinary trace in both builds. Check omissions and focus resets,
   repeat incomplete runs and keep all stalls in the focused window.
4. Join within a session by chain and B ID. Use `success=1` Present start
   gaps in QPC order, and `(end_qpc-begin_qpc)/qpc_hz` for host seconds.
   Report failed attempts separately. Include both published and drained
   jobs for request tails. Split out censored attempts, negative slack,
   credit waits, and gaps crossing nonadjacent source IDs. Inspect the
   preceding job before a budget skip. Compare its fence wait, GPU,
   Flush, release and collection timings to successful requests with
   similar windows. A gap after a source hiatus cannot be repaired later.

**Decision rule.** Compare medians of paired per-run results for each
workload. Require no loss of real submits/s, game FPS or 1% lows, no drop
in uncapped FG/real (historically about 94.3%) and no rise in budget
exclusion rate. Reject stale or duplicate output, hangs, incorrect drains,
or broken focus, minimize, stop and restart. Treat inconsistent pairs or
material trace perturbation as inconclusive. For a future speedup claim,
require at least 5% lower p99 request and Present host durations and
submission gaps with no worse p95, plus at least 5% lower capped 30 FPS
p95 and p99 gaps without sacrificing coverage. Confirm improved visible
cadence independently. These are proposed gates. This diagnostic patch
has no measured hardware gain. Submissions cannot establish unique
scanout, input latency or shader quality.

## Alpha 2.3 bounded worker recovery

The latest hardware log had 309 budget skips, including 271 overrun_backoff
and 32 tighter. In the clean 30 FPS session, all of the largest eleven
submission gaps followed nonadjacent source IDs; no scheduling change
can retrospectively fill an already elapsed source stall. The patch
keeps A2.2 timing and all gate/lease semantics; do not claim to fix WGC
or game stalls. Append raw/host span, latest wait, previous close and work,
drain and batch, and jump/interruption evidence to the existing phase CSV.

The deterministic 600-input event replay models worker cost and a finite
0.5 ms presenter. Worker spikes are fixed to input IDs, not observed FPS.
This can phase-lock backoff with subsequent spikes and amplify differences;
it is a stress test rather than a performance forecast.

| Case | Real A2.2 → A2.3 | FG A2.2 → A2.3 | Budget skips | Late |
|---|---:|---:|---:|---:|
| Clean 48 | 600 → 600 | 599 → 599 | 0 → 0 | 0 → 0 |
| 12-input 12 ms spike | 600 → 600 | 442 → 449 | 108 → 100 | 49 → 50 |
| 13-input 11 ms spike | 600 → 600 | 19 → 461 | 474 → 92 | 31 → 46 |
| 17-input 14 ms spike | 600 → 600 | 144 → 494 | 420 → 70 | 35 → 35 |
| Sustained 35 ms region | 600 → 600 | 252 → 252 | 297 → 297 | 9 → 9 |
| 48, 4.4 ms draws + spikes | 600 → 600 | 298 → 298 | 252 → 252 | 49 → 49 |
| Mixed 30, 12 ms spikes | 598 → 598 | 537 → 537 | 40 → 40 | 20 → 20 |

Extended tests assert credit/clock/sequence guards, probe spacing,
long-stall rejection, no cold probe, no fast probe on slow Presents,
finite retries under sustained overload, reset and CSV alignment.
Real age may increase as a recovering mode resumes real/FG pairs.
The legacy/Stable/A2/A2.1/A2.2 controls preserve prior scheduling.

Local replay of 19 selected 5-second windows from the latest logs used
3320 valid normalized source/admission records, observed worker request
cost when present, the window median for unobserved requests, and a
modeled fixed 0.5 ms draw. Independent windows reset policy state; they
are not matched measured frame rates. Result: 3256 real in both modes,
2849 → 2885 FG, 263 → 227 budget skips, 31 late in both, 153 → 154
gaps under 8 ms, three extra probes. No private source logs or timestamps
are committed. Tail gaps caused by source hiatus remain. Actual GPU
contention, missing worker timings, physical presentation and game load
are not reconstructed. Test on hardware under identical conditions before
making A2.3 the default. Use System WGC + trace, Native, Auto, HUD off
and separately test 30 FPS and uncapped for at least 30 seconds each.



## Alpha 2.2 balanced cadence

Same 600-input event model as A2.1 below; counts are virtual submissions, not physical frames.

| Workload | Real A2.1 → A2.2 | FG A2.1 → A2.2 | Gaps under 8 ms | Gap p95 (ms) |
|---|---:|---:|---:|---:|
| Mixed 30 | 599 → 598 | 598 → 597 | 239 → 0 | 36.538 → 28.243 |
| Mixed 30 with spikes | 599 → 598 | 586 → 585 | 227 → 0 | 36.741 → 28.279 |
| Mixed 30, 4.4 ms draw | 599 → 598 | 598 → 597 | 358 → 0 | 37.250 → 29.251 |
| Uniform 48 with spikes | 600 → 600 | 563 → 563 | 0 → 0 | 10.699 → 10.699 |
| Jittery 48 with spikes | 557 → 503 | 470 → 443 | 255 → 28 | 31.043 → 31.071 |

A2.2 deliberately falls back to A2 when mixed cadence is not established. This reduces short gaps but can lose real/FG submissions compared to A2.1 on irregular higher-rate inputs. Local replay of 740 normalized 30 FPS input timestamps with modeled costs yields 709 → 702 real, 651 → 683 FG and 280 → 26 short gaps. The 1648 uncapped inputs reproduce A2 exactly; no clamps. No private trace is shipped. Hardware validation is pending: compare A2.1 and A2.2 at 30 FPS and uncapped, with the same scene, capture mode and trace. Check real loss, FG/real, gap distribution and visual quality; no physical latency claim.


## Alpha 2.1 irregular-cadence deadline guard

At 30 FPS, 144 Hz WGC can alternate about 20.8 and 41.7 ms. A2 schedules a real after 3/4 of the last interval, so a shorter following arrival may replace it despite a successful generated frame. The new independent input history bounds unusually long real deadlines without extending the FG cutoff. Legacy, A1.1 Stable and A2 are unchanged controls.

A deterministic event-based replay uses 600 inputs, finite 0.5 ms draws, synthetic 1.5–2.1 ms worker service, 4 ms capture lead, and independent next-arrival events. No physical GPU or scanout is simulated.

| Workload | Real A2 → A2.1 | FG A2 → A2.1 | Replaced A2 → A2.1 |
|---|---:|---:|---:|
| 30 FPS irregular | 360 → 599 | 359 → 598 | 240 → 1 |
| 48 FPS uniform | 600 → 600 | 599 → 599 | 0 → 0 |
| 48 FPS with spikes | 600 → 600 | 563 → 563 | 0 → 0 |
| 30 FPS uniform | 600 → 600 | 599 → 599 | 0 → 0 |
| Irregular 30 FPS with spikes | 360 → 599 | 359 → 586 | 240 → 1 |

In the irregular clean case, mean real age increases 9.047 → 13.565 ms because more real frames are actually presented; attempt-gap p95 decreases 48.380 → 36.538 ms. Do not interpret this as lower physical input latency. A local replay of 442 normalized timestamp/admission records from the in-game 30 FPS test, with modeled worker and draw costs (not real GPU timings), obtained 289 → 432 real and 274 → 392 FG, 153 → 10 replacements. No private raw log is committed. The 47 FPS region of 1894 inputs yielded 1866 → 1890 real, 1858 → 1877 FG; both replay estimates can differ materially from hardware. Adversarial source transitions, bounded history reset, slow draw and 60/120/165 Hz cases are covered by the new test. Use CTest cadence_guard or build and run cadence_guard_replay.cpp directly.

Hardware acceptance: retest uncapped and 30-limited identical gameplay at 144 Hz, Native + System WGC trace, comparing Alpha 2 versus Alpha 2.1; examine source FPS, real replacements, actual FG/real, submit gap p95/p99 and latency tradeoff. The deadline guard cannot forecast surprise arrivals or guarantee a free presentation credit. A real may still be legitimately dropped under pressure.

## Alpha 2 original validation

## Synthetic policy results

Each workload has 600 source inputs at 144 Hz Auto with 4 ms source
lead, 200–379 us admission delay, ordinary worker service 2.55–3.50 ms
and 200 us host draws unless specified. The spike is 12.5 ms every 50
inputs. First retry measures the delay from completion of the first
overrun. No session CSV was reconstructed. Each pair below is
A1.1 Legacy → A2. Compiling against unmodified 1037 also gave the same
Legacy summaries. All numbers describe virtual submissions.

| Case | Real | FG | Budget skips | Real age mean ms | Gap p95 ms | Gap p99 ms |
|---|---:|---:|---:|---:|---:|---:|
| 48 clean | 600 | 599 | 0 | 11.604 | 10.417 | 10.417 |
| 47 spikes | 600 | 527 → 563 | 60 → 24 | 10.613 → 11.331 | 21.277 → 10.639 | 22.596 |
| 48 spikes | 600 | 527 → 563 | 60 → 24 | 10.317 → 11.014 | 20.833 → 10.417 | 22.041 |
| 48→72→36 with spikes | 599 | 518 → 543 | 68 → 43 | 10.288 → 10.799 | 13.889 | 27.778 → 22.041 |
| 48 sustained 35 ms | 600 | 0 | 525 | 0.116 | 20.833 | 26.207 |
| 48 spikes with 4.4 ms real draw | 600 | 527 | 60 | 10.317 | 20.833 | 22.041 |
| 48 stalls and 42 ms jobs | 600 | 507 | 56 | 9.911 | 20.833 | 22.041 |

The faster arrival at the cadence switch replaces one pending real
in both arms. At 48 with spikes the first retry moves from 112.384 to
49.852 ms. Both have 12 late jobs. The 35 ms workload has 13 attempts
in each arm. A repeating overload after a qualified excursion permits
one early attempt. Slow draws and long stalls permit none. Additional
assertions cover 47/48/60/72 FPS at 60/120/144/165 Hz with Source
filtering. This scheduler model omits actual Windows thread contention,
physical display, game pressure and real driver queues.

## Reproduce from the repository root with full history

```bash
set -eu
d=$(mktemp -d)
g++ -std=c++20 -O2 -Iqwfg qwfg/a2_replay.cpp -o "$d/a2-replay"
"$d/a2-replay" > "$d/results"
grep '^legacy/' "$d/results" > "$d/control"
for rev in e871ccb2b011f0411ef314f8c97eee84f0b6db09 2a097e4d0a0b27e0fa20f9ec39721967d5bad76b
do
  git show "$rev:qwfg/pacing.h" > "$d/pacing.h"
  g++ -std=c++20 -O2 -DBASELINE -I"$d" qwfg/a2_replay.cpp -o "$d/old"
  "$d/old" > "$d/reference"
  diff -u "$d/reference" "$d/control"
done
cat "$d/results"
```

Run the README build and CTest procedure. The Windows test-only workflow
is scoped to qwfg-alpha2. It requires Python for an independent ZIP
reader. Tests verify CRC, bounded payload, missing inputs, no overwrite
and preservation on failure. The Python reader extracts both single-log
and four-file archives and compares every byte. WARP also runs two
session log lifecycles with and without trace in one process, checking
actual CSV serialization, content and log isolation. On live Windows, stop
two sessions in the same second, open both archives in Explorer, check
chain IDs and compare prior root files with pre-test hashes.

## Hardware gate

On the same powered RTX 5060 Laptop, use 144 Hz, System WGC, Auto and
manual Native, fixed shader settings and identical camera path. Warm
up and alternate Legacy, Stable and A2 for at least three 120 s runs
each. Include game-only and Real only. Measure game-process FPS and
1% low independently with trace and HUD off. Run separate matched
short diagnostic passes with trace on, keeping below 8192 attempts.
Repeat Half manually, then repeat the protocol in Skyrim ENB. Preserve
all ZIPs and account for unfocused windows, stalls and omissions.

Require game FPS loss ≤3%, 1% low loss ≤5%, better FG/real than Legacy,
no increase in real loss and acceptable input latency. Aim for about
90% FG/real and ≤10% budget skips in healthy conditions. Compare p95
and p99 submission gaps, real age, negative worker slack, discarded
frames and recovery failures. Check ETW and high-speed camera evidence
before inferring visible cadence. No hardware pass is implied.

## Earlier versions

## QWFG 1.1.0 Alpha 1.1 · cadence-window regression

`phase_window_replay.cpp` generates 600 frames at 144 Hz / 3 refreshes
per source frame, ~4.1–4.75 ms timestamp lead, ~0.2–0.38 ms admission
overhead, and repeatable worker excursions. Inspired by Minecraft log
summaries, NOT a reconstruction of missing Stable per-ticket data.

| Policy | Real | FG | Budget skips | Mean requested window | Mean real age |
| --- | ---: | ---: | ---: | ---: | ---: |
| Pinned Alpha 1 Legacy | 600 | 599 | 0 | 9061 us | 11142 us |
| Pinned Alpha 1 Stable | 600 | 279 | 306 | 6587 us | 5354 us |
| Alpha 1.1 Legacy | 600 | 599 | 0 | 9061 us | 11142 us |
| Alpha 1.1 Stable | 600 | 599 | 0 | 8779 us | 8112 us |

These are deterministic simulated submissions, not game FPS or scanout.
The new stable policy trades about 2.76 ms of modeled real age for a wider
window compared with the old stable policy. Existing phase replay retains
360 real frames across its abrupt cadence-switch/quantization tests,
including the overload simulation. Compile the same window source with
`-DPINNED_ALPHA1 -I<directory of unmodified Alpha1 pacing.h>` for baseline.
Windows CI also runs the new regression. Real RTX 5060 test is required.

The following is the Alpha 1 test record.

# QWFG 1.1.0 Alpha 1 · controlled A/B

## Deterministic policy comparison

Run from the repository root in Linux. The first executable sees only
the exact published header. The second runs both paths. Compare the
legacy lines as well as running CTest. No workflow or release is needed.

```bash
set -eu
d=$(mktemp -d)
git show 2a097e4d0a0b27e0fa20f9ec39721967d5bad76b:qwfg/pacing.h > "$d/pacing.h"
g++ -std=c++20 -O2 -DPINNED_1037 -I"$d" qwfg/phase_replay.cpp -o "$d/old"
g++ -std=c++20 -O2 -Iqwfg qwfg/phase_replay.cpp -o "$d/new"
"$d/old" > "$d/old.txt"
"$d/new" > "$d/new.txt"
grep '^legacy' "$d/new.txt" | diff -u "$d/old.txt" -
cat "$d/new.txt"
```

360 synthetic inputs per row at 144 Hz, Auto, deterministic arrival
jitter, 3.5–3.9 ms lead, worker availability changes, credit misses,
rejections, late and immediate completions, 150 us virtual Present.
Switch uses 120 inputs each at 48, 72 and 36 Hz. Quantized alternates
two to four refresh periods and deliberately stresses replacement.
No inference of unlogged capture or GPU events from the game CSVs.

| Input / plan | Real / FG | FG without real | Transition error p95 ms | All gaps p95 / p99 ms | Mean real age ms |
|---|---:|---:|---:|---:|---:|
| 48 legacy | 360 / 253 | 0 | 12.101 | 22.321 / 22.507 | 8.454 |
| 48 stable | 360 / 253 | 0 | 0.125 | 20.943 / 20.958 | 6.677 |
| Switch legacy | 360 / 253 | 0 | 17.280 | 27.778 / 31.080 | 8.469 |
| Switch stable | 360 / 253 | 0 | 0.125 | 27.695 / 27.903 | 6.677 |
| Quantized legacy | 264 / 180 | 96 | 12.074 | 27.776 / 31.032 | 2.864 |
| Quantized stable | 360 / 253 | 0 | 0.125 | 20.942 / 27.886 | 6.677 |

Transition error is the absolute difference between consecutive real
submit spacing and corresponding source spacing when paired FG state
changes. All gaps include every successful virtual submission. Age is
real submit start minus source, conditional on survival. The quantized
comparison has different surviving populations. Its higher mean age
and the missed gap targets require live review.

Additional checks cover Source filtering at 48/60/72 on 60/120/144/165
Hz, slow real recovery, clock trust and skew, stale replacement,
cancellation, reset/stop, real-only fallback, bounded CSV and credit
retry. Sustained 35 ms virtual jobs give 360 real, 6 jobs, 219 zero-hold
tickets. Portable tests model focus loss and stop. Only Windows can
exercise actual minimize, grant waits, driver stalls and teardown.

## Hardware decision gate

1. On AC power, fix the same 144 Hz display, GPU mode, driver, game
   settings, ENB/shaders, resolution, scene, motion, VRR and VSync.
   Warm up and alternate 1.0.3.6, 1.0.3.7, Alpha Legacy and Alpha Stable
   for at least three focused 120 s runs each. Include game-only and Real
   only controls. Use System WGC, Auto, Native first. Repeat Half separately.
2. Keep HUD and diagnostics off for throughput. Collect game-process
   FPS and 1% low independently. For separate short diagnostic runs,
   enable trace and marker, preserve the four files and verify chain,
   timing and overflow. Record focus loss, minimize/restart, long stalls
   and cancellation separately. Do not silently remove long gaps.
3. Compare active p95/p99 Present starts (aim 16.7/25 ms), transition
   error, paired and total FG/real, source losses, real age distribution,
   credit wait, deliberate hold and replacement after mid. Require p95
   improvement, no FG/real regression, game FPS loss <=3% and 1% low loss
   <=5%. Reject stale/duplicate output, hangs, unacceptable latency or
   higher loss. Measure input latency independently before promotion.
4. Use ETW/PresentMon plus independent high-speed filming for visible
   cadence. Sparse content probes cannot certify quality. A visible +50
   in X2 requires at least 50 unique source frames/s and verified display.

## Historical validation

## 1.0.3.6 · Transient pressure and sparse content

The recovery replay compiles the same virtual 72 Hz / 144 Hz input against
the pinned 1.0.3.5 production header and the current one. One 30 ms
submitted excursion is followed by 1.8 ms jobs. Both must preserve all
90 real tickets; the first eligible retry moves from about 1 s to 250 ms.
The policy test verifies 250/500/1000 ms successive overrun backoff, a
cheap recovery, focus reset, and recent slow-draw rejection without
changing the original real target or cutoff. The sustained 35 ms overload
trace still bounds probes. These are pure policy and virtual workload
tests, not physical FPS or GPU measurements.

Content helper tests distinguish static, endpoint and different synthetic
RGB samples and ignore alpha. WARP exercises the real staging-copy and
event-query code using known solid colors and verifies sample count,
exact token and endpoint classification. The WARP test explicitly flushes
and waits within a bounded test loop; the live diagnostic never does.
Hotkey tests check the detailed toggle and legacy cycle transitions.

For physical measurements use the same shader-on and shader-off scene
and game cap on 1.0.3.5 and 1.0.3.6. Compare request duration versus
request budget, recovery probes, present-pressure skips, fence wait,
real/generated Presents and independent game-process FPS. The trace
CSV and new content CSV should be collected separately from performance
runs. A sparse distinct sample is not a proof of quality or scanout.
The physical Minecraft A/B checklist below still applies.

## 1.0.3.5 · Controlled capture replay

Linux compiles capture_replay.cpp with the production 1.0.3.4 pacing header and a model of its Windows close-before-publish order. Both platforms run the current production policy and handoff helper. These are simulated submissions over 120 inputs with immediate credits, 144 Hz configuration, cap 72, 4 ms source lead, 0.3 ms copy, 0.1 ms release, 2.4 ms worker and 0.2 ms Present unless varied. There is no WGC or physical display in this replay.

| Source and isolated variation | 1.0.3.4 capture / FG | 1.0.3.5 capture / FG |
| --- | --- | --- |
| 48 Hz or 72 Hz, no stalls | 120 / 119 | 120 / 119 |
| 48 Hz, 8 ms release every fourth input | 120 / 89 | 120 / 119 |
| 48 Hz, 17 ms worker | 120 / 0 | 120 / 0 |
| 48 Hz, 13.3 ms real Present every fourth input | 120 / 89 | 120 / 89 |

This isolates the avoidable handoff delay. The release still finishes before the next input in these fixtures. The test cannot predict results under a stalled producer, driver serialization or correlated load. The slow Present case retains 30 spacing skips. The slow worker retains budget and deadline rejection.

Additional checks cover opt-in interval boundaries including zero and sub-ms, cadence bins, exact DXGI ID lookup, repeated, reset, regressed, evicted and invalid samples, marker direction and ID bits. WARP verifies both patch types and untouched surrounding pixels, plus CSV attempt/success fields. The hidden UI checks default options. CI cannot validate driver MinUpdateInterval behavior, actual composition statistics, ETW correlation, camera visibility or live cross-API timing. See README for the separate hardware procedure.

## 1.0.3.4 · Matched offline comparison

In PowerShell from the extracted folder, list adapters first. Substitute the correct Vulkan device index. Use the same hardware, driver, power, resolution and workload for both paths.

```powershell
(Start-Process .\QWFG.exe -ArgumentList '--list-adapters' -Wait -PassThru).ExitCode
Get-Content .\qwfg-benchmark.log -Tail 12
(Start-Process .\QWFG.exe -ArgumentList '--benchmark --adapter 0 --1080p' -Wait -PassThru).ExitCode
(Start-Process .\QWFG.exe -ArgumentList '--benchmark --adapter 0 --1080p --reduced' -Wait -PassThru).ExitCode
Get-Content .\qwfg-benchmark.log -Tail 36
```

Repeat with `--720p`. Compare `vulkan_timestamp` median and p95, valid counts and host wait. Total timestamps include resampling in Half FG. The normally timed loop uses eight warm-ups and 64 measured consecutive pairs per run. Compare the full-size output errors as well as time.

CI runs both paths on identical 320×192, 720p and 1080p inputs with Vulkan synchronization validation, two warm-ups and four measured pairs per size. This checks execution and counts, without requiring a timing win on shared CPUs. The same motion gates apply to translation, partial occlusion and camera pan with a stationary reticle. The native static error limit remains 1 RGB8 level. For Half FG, report loss against the original (limit 5) and require error at most 1 versus a separate CPU reference of a 2×2 average and bilinear enlargement for the even-sized offline fixtures. No reference pixels or readback enter timing or live operation. Verify two downscales on a cold pair or sequence gap and one on consecutive pairs. WARP verifies full-size D3D copies and keyed handoff at two sizes plus timing deltas. WARP does not run the Vulkan blits.

Physical game testing remains required. Use the A/B procedure in README and the checklist below. A shorter isolated compute interval can coexist with unchanged credit waits, capture stalls or lower game FPS.

## 1.0.3.3 late real regression

The production adaptive policy test injects a late real completion at
120/144/165/240 Hz. Check the spacing floor, unchanged original real
target and cutoff, exact cutoff boundary fallback, and reset. At 144 Hz
a deterministic two-frame trace against the 1.0.3.2 header and the new
header changes the planned host gap from 1.736 ms to 3.472 ms, with
unchanged real target (12.499 ms after B). At the exact cutoff boundary
the new policy skips the midpoint before worker launch. This is simulated
timing only. The adaptive replay now uses monotonic admission times
even across source-rate transitions. It preserves all 150 real tickets
and produces 148 midpoint tickets, skipping one compressed transition.
The interval-delta test verifies both new short-gap counters and
the pacing skip/delay counters. Real A/B tests still needed.

## 1.0.3.2 copy regression

The policy test verifies exact-ID reuse of a cancelled input (two copies
become one when the next A matches B), stale ID rejection, deadline gates,
and copy-byte accounting. The WARP two-device test writes a distinct
pattern, flushes and releases key zero without interpolation, then
acquires key zero on the other device and compares the reused bytes.
This tests the D3D11 key-zero handoff, not actual Vulkan hardware import.
Check the 5 s copy counts and logical payload rate against 1.0.3.1 in
the same scene and cap; actual VRAM bandwidth, game FPS, and real-world
cancellation frequency require a physical A/B run.

## 1.0.3.1 ticket regression

Production policy tests exercise a worker rejection before the midpoint due
time, rejecting a stale completion, clearing a rejected publication on
cancellation/rearm, and preserving the source-time floor during a positive
WGC lead. A simulated late DXGI drawing retry at expiry used to suppress the
next real for 900 us in the exact same trace; the new policy retires that
retry and makes the next real immediately due. Both explicit expiry and
replacement of an expired ticket are checked. Exact age-boundary rejection,
preservation of the active skip reason on stale arrivals, and the submitted
worker/early rejection metric deltas are verified.

These are deterministic policy and WARP metric tests, not real driver timing
measurements. The physical A/B procedure is unchanged. Compare 1.0.3.1 to
1.0.3, not a new engine, using the same manual cap and HUD setting.

## 1.0.3 targeted regression

The original 1.0.3 adaptive flags were exercised in a 150-frame simulation
of 72/48/36/60/72 Hz on 144 Hz: 150 real, 149 generated tickets, with
no invented sequence gaps or real frames before their source stamp.
A separate 480-frame trace simulates 35 ms submitted work for the first
half (including cancelled tickets), followed by 2 ms work. The local
policy test yielded 480 real, five overload probes, 229 recovered
midpoints and 224 budget skips. A preflight credit denial also verifies
no optional work or midpoint failure is charged. These tests have no
Windows compositor or physical GPU and are not game FPS measurements.

Compare 1.0.2 and 1.0.3 at the same manual cap and resolution, HUD off.
Record baseline game FPS, overlay real Present rate, generated rate,
credit mean, GPU mean, late jobs and replacements. Then try Auto and
repeat HUD compact/detailed/off separately. Verify focus loss hides
both windows and Ctrl+Shift+F10 reliably cycles the modes. If the HUD
hotkey is already taken, it is unavailable for that session.

## Automated checks

On Windows x64 use recent Visual Studio 2022 C++ tools, Windows SDK 10.0.26100.0 and CMake 3.27+. From the repository root run the following commands. The build downloads the two pinned, SHA-256 checked source archives. The packaged executable needs neither download.

```powershell
cmake -S qwfg -B build -A "x64,version=10.0.26100.0"
cmake --build build --config Release --parallel 2
ctest --test-dir build -C Release --output-on-failure
cmake --install build --config Release --prefix package
```

- The scheduler tests run production `Source`, `Plan` and `Publication`. Nine deterministic 120-frame traces combine 30/60/72 caps with 60/120/144 Hz, jitter, ordered midpoint identity and refresh fallback. Separate cases exercise overload, unavailable worker, stale estimate, stalls, late completion, credit starvation, retry delay, invalid timestamps, expiry, cancellation on reset, fresh seed and stop. Pure capability tests reject LUID mismatches, missing import support, extent overflow and empty memory type intersections. They check fresh and cached mutex keys.
- Windows WARP checks the bounded capture pool, copies, event recycling, and the real `consumeOutput` helper across two D3D11 devices. It rewrites the shared image and cancels the second copy, then verifies that the private result still contains the first pattern. An auto-reset event models a waitable credit racing a producer wake. A hidden control panel test checks startup and defaults without starting capture.
- Linux CI uses Mesa Lavapipe with Khronos synchronization validation. The real interpolator runs on software at 320×192, 1280×720 and 1920×1080. Each run checks four scenes, two warm-ups and four measured pairs with valid Vulkan and host samples. The workflow also rejects silent CPU selection, checks the changed paths and verifies all extracted ZIP files against the install tree before testing the packaged EXE.
- These checks do **not** exercise live WGC, an actual swap chain, Vulkan import of a D3D11 image, hybrid routing, click-through input, physical scanout or game performance. WARP and Lavapipe run independently.

## Isolated hardware benchmark

Open PowerShell in the extracted writable folder. Run the first two lines, read **qwfg-benchmark.log**, then replace 0 with the Vulkan index for the intended adapter. Verify the reported name each time. GUI device order may differ. Run each command separately.

```powershell
(Start-Process .\QWFG.exe -ArgumentList '--list-adapters' -Wait -PassThru).ExitCode
Get-Content .\qwfg-benchmark.log -Tail 12
(Start-Process .\QWFG.exe -ArgumentList '--benchmark --adapter 0 --720p' -Wait -PassThru).ExitCode
(Start-Process .\QWFG.exe -ArgumentList '--benchmark --adapter 0 --1080p' -Wait -PassThru).ExitCode
Get-Content .\qwfg-benchmark.log -Tail 32
```

Exit 0 means the command completed. Check valid counts separately. Exit 1 indicates failure, 3 a diagnostic fence failure. Hardware is required by default. Only an explicit CPU adapter with `--software --smoke --adapter N` can run a software smoke. Never use those times as hardware evidence.

The workload is `post-bgra-v1`. A textured object moves eight pixels per pair past a post and reverses in a pre-uploaded eight-image loop. Consecutive sequence IDs allow previous-B reuse. One context runs phase 0.5. Full runs discard eight warm-ups, then measure 64 pairs. Vulkan timestamps surround Interpolate including the BGRA output blit. Valid bits and timestamp period handle rollover. Ambiguous intervals are rejected. Below 75% valid samples the summary reads unavailable. Host time includes submit and fence wait. Compare median and nearest-rank p95 only within the same workload, resolution, adapter, driver and power state. 1080p has 2.25 times the pixels of 720p. Earlier RGB10 and HLSL results have different paths and inputs.

Before timing, the diagnostic alone reads back the generated image. Static mean absolute RGB8 error must be at most 1 level. Translation, partial occlusion and pan with a fixed reticle must differ from both inputs by more than 0.1 level and beat both the best endpoint and an equal blend against the synthetic midpoint. This is a whole-image check. It can miss local artifacts. During development the 320×192 pan at eight pixels returned an endpoint. The tiny smoke uses four pixels for that pan. Both HD pan tests retain eight pixels with identical thresholds. Do not infer robustness to fast camera turns or scene cuts.

## Physical Minecraft A/B checklist

1. Use AC power, one fixed display and driver, the same GPU power profile, render distance, world, weather, route, resource pack and FOV. Disable other frame generators. Use SDR borderless or windowed. Record the actual captured dimensions and display refresh. Start at a game cap of 60 on 144 Hz. Test 30/60 Hz or 72/144 Hz separately. Keep VSync and VRR settings fixed.
2. Start with the RTX 5060 Laptop. Verify the game's adapter independently and select that device in QWFG. Repeat separately on the Radeon 780M if available. Record the game, QWFG and display adapter names separately. A device listed by the benchmark has not passed live interop.
3. Run **QWFG closed**, **Capture only**, **Real only**, **X2 game overlay** in alternating order across at least three repetitions each. Warm up 15 seconds and measure the same 60 seconds in focus. Repeat the same steady pan past a fence, rapid turn, moving entity, UI and still view. Check the corner preview separately for doubled edges or a stuck frame. Use Ctrl+Shift+F11 to stop without alt-tabbing during the sample.
4. Use an independent **game-process** frame-time measurement. Record mean FPS, 1% low and p95 frame time. Compute loss as `100 × (baseline FPS − mode FPS) / baseline FPS`. The target is below 10% for X2. A limiter can conceal lost headroom. Record cap misses, input feel and visible jitter too. Compare cumulative log deltas for the matching interval. Look at generated coverage, real age, gaps, credit pressure, copy, Flush and Present peaks. A successful Present does not establish unique content, visible refresh or input latency.
5. Test stop during motion, switch focus away and back, minimize, resize, close the target and restart. Expect a hidden output during focus loss, a new real before interpolation resumes, and a stopped session on size change or closure. Check keyboard and pointer input reach the game. Stop on black, stuck or misaligned output. If an adapter fails to import, record the error and test capture-only and real-only separately.
6. Share only reviewed excerpts from **qwfg.log** and **qwfg-benchmark.log** beside the EXE, with mode, resolution, refresh, game cap, driver, power state and independent game metrics. Remove any identifying information. No automatic uploads occur.

| Adapter / mode | Game FPS | 1% low | p95 ms | Loss % | Real / generated Presents | Observations |
| --- | --- | --- | --- | --- | --- | --- |
| Baseline | | | | | n/a | |
| Capture only | | | | | n/a | |
| Real only | | | | | | |
| X2 | | | | | | |

## Capture regression replay in 1.0.1

Linux CI compiles the same `replay_test.cpp` twice. The baseline includes the actual `pacing.h` from tag `qwfg-v1.0.0` at `f4131e2fb238828fbb44fb453a229281434455b4`. CTest includes the current header on Windows and Linux. For each cap, feed 120 uniformly spaced valid timestamps and repeat each stamp zero, one or three times before the next unique stamp. The worker is immediately ready, refresh is 144 Hz and every attempted Present succeeds. Counters advance only through the production action/result path. These are simulated ticket counts, not physical FPS or scanout.

| Repeats after each valid frame at 60 Hz | 1.0.0 real / mid | 1.0.1 real / mid | Rejects in each | Final serial, old → new |
| --- | --- | --- | --- | --- |
| 0 | 120 / 119 | 120 / 119 | 0 | 120 → 120 |
| 1 | 120 / 0 | 120 / 119 | 120 | 240 → 120 |
| 3 | 120 / 0 | 120 / 119 | 360 | 480 → 120 |

Both builds give the same respective rows at caps 30 and 72. The original gap on a rejected sample explains lost midpoints in this trace. It does not establish the distribution of rejection reasons on hardware.

Additional tests cover conversion of 100 ns ticks and QPC frequencies, adjacent duplicates and reordering, large backwards steps, bounded positive lead, an old burst, cap phase, a lost focus epoch, return from prolonged stalls and clock fallback. A 144 Hz callback stream with arrival jitter simulates ten seconds of real-only output at each cap. It yields 300, 600 and 720 successful tickets. Retry tests require a busy midpoint to yield at its cutoff even if its retry time is later. WARP also rejects an expired capture before issuing a copy.

## 1.0.2 clock and output regression

Linux CI compiles the same `clock_replay.cpp` against the 1.0.1 production header at `1725842cee93aa08f663811230027ba786cacc7b` and the current header. Windows runs the current fixture as well. It supplies 120 synthetic source frames at approximately 48 Hz with small jitter, a cap of 60, a 144 Hz display setting, 3–6 ms WGC lead, a 0.3 ms ownership cost and a 1.9–2.1 ms simulated worker. The test checks unchanged timestamps, worker readiness, monotonic output identity and the earliest real presentation time. It assumes immediate presentation credit and successful Presents.

| Production policy | Real tickets | Jobs | Midpoint tickets | Clock skips |
| --- | ---: | ---: | ---: | ---: |
| 1.0.1 | 120 | 0 | 0 | 119 |
| 1.0.2 | 120 | 119 | 119 | 0 |

These are deterministic policy counts, not hardware measurements or a replay of private logs. The duplicate, rejection, stall, WARP image and Vulkan image tests remain. Additional tests cover a 6.2 ms lead, the 8 ms boundary and its rejection one microsecond beyond, a sharp change in lead, 30 blocked real replacements, stale candidate retention, recovery and cooldown after actual midpoint losses. The Windows test simulates simultaneous producer, stop and credit events with the production wait helper. It does not create a physical swap chain.

## 1.0.3.7 cadence-aware budget replay

`budget_replay.cpp` runs the actual scheduler with a deterministic virtual
clock. Linux CI also compiles the identical fixture against the pinned
1.0.3.6 header. All non-late simulated Presents succeed; no GPU, capture,
or display timings are measured.

| Synthetic scenario (120 real tickets per run) | 1.0.3.6 midpoint tickets | 1.0.3.7 midpoint tickets | Recovery (old → new) |
| --- | ---: | ---: | ---: |
| Cheap 48 Hz stream, one 12 ms spike | 106 | 113 | 259 → 113 ms |
| Cheap 72 Hz stream, one 12 ms spike | 100 | 110 | 252 → 113 ms |
| Old 7.5 ms estimate, tighter 72 Hz cadence | 48 | 102 | 1,000 → 250 ms |

The new fixture also exercises stale healthy history, repeated overload,
a cheap estimate that cannot fit a tighter deadline, and the hard minimum
budget. The earlier sustained overload replay remains unchanged. These
counts are policy-level evidence only, not hardware FPS estimates.


## Alpha 2.6 GPU scale tests

`adaptive_fg_load` verifies three expensive samples are needed, queue-only
pressure and invalid measurements do not trigger switches, and 90 consecutive
good samples permit a quality recovery. Offline `--benchmark --adapter 0 --software
--smoke --balanced` validates the same four scenes at 75% work dimensions;
`--adaptive` additionally switches to Half and back after validation fences,
checking static and motion imagery and cache misses across sequence gaps.
Software smoke does not establish hardware performance. In game, compare
Native, Balanced 75% and Adaptive FG at 30 FPS and uncapped using identical
settings and the Alpha 2.3 timing. Log full-size real submits, coverage,
GPU/fence timing, long presentation gaps and adaptive switch counts.
