# QWFG 1.1.0 Alpha 4.1 · stable profiles and dynamic FG

## Alpha 4.0 Package C architecture
- **Display-bounded source intake (`priority40` Auto)**: `Source::capInterval` decouples rate limiting (`period(hz)`) from WGC timestamp lead/age validation (`Source::interval = period(autoCap(hz))`), removing the mandatory half-refresh cap in `priority40` Auto while honoring explicit user caps (`explicitCap`) and preserving legacy/Alpha 3.1 behavior.
- **Fractional, jitter- and slot-aware midpoint scheduling**: `Plan` owns all timing deadlines (`realDue`, `midDue`, `cutoff`, `expiry`, `retry`), tracks recent cadence/jitter via `CadenceWindow` (`cadence40`), and gates optional midpoints above half-refresh using a bounded `FractionalBudget` (`fractional40`, accumulating `span - displayPeriod` capped at one `displayPeriod`). On 144 Hz, this targets up to 30+30, 60+60, 72+72, 80+64, 90+54, 120+24, and 144+0 while preserving real-frame priority, GPU budget gates, and bounded latency.
- **Single coordination & observability**: `SyncEngine` coordinates admission, slot/epoch validation, preemption, and draw outcomes on one snapshot without duplicating `Plan` deadlines. `Sample`, `intervalLog()`, and F10 `Hud::update` report admission, queue pressure, preemption, adaptive switches, sync drops, and `Scanout N/A` / `physical_scanout=unknown`.

## Alpha 2.7 architecture (historical baseline)

## Alpha 2.7 architecture
The new recovery policy is enabled by the separate Alpha 2.7 timing option.
It does not alter any calculated midpoint, cutoff or real presentation target.
All existing worker, real-priority, presentation credit, trusted timestamp
and sequence gates apply before optional work can launch. Late submissions
must still drain; no second job is queued or forced through a pending fence.
A scale change invalidates the cheap-history estimate, not the recorded
cost, and requalifies at the existing gates.

Batch the three independent image ownership transitions and the private
scratch dependency into one acquisition barrier and the three releases into
one release barrier. Retain ALL_COMMANDS and access scopes deliberately:
optimistic narrowing or asynchronous reuse of imported resources requires
separate cross-API validation. No Flush, keyed ownership or fence wait is
removed. The fence minus measured GPU time is only an overlapping residual;
it may include queueing, ownership, barriers, timestamp scopes and CPU wake.
Fewer barrier calls do not imply a measured reduction in GPU wait.

Adaptive FG now observes actual submitted request duration relative to
the original job budget and the fence interval. A rolling 16-job history
avoids reacting to one spike. Two GPU-related misses or six tight jobs
downshift; sustained headroom (90 published samples) is required to upshift.
Missing GPU measurements age the pressure history but never trigger a switch.
Both engines and sequence-keyed caches are kept independent, and only swap
after confirmed completion.

## Why measure the handoff (Alpha 2.4 historical baseline)

**Evidence.** In unmatched uncapped sessions, Alpha 2.3 reached 46.31 real
and 43.65 generated submissions/s with 4.24% budget exclusions. A later
capture experiment reached 46.40 and 28.79 with 32.05% exclusions. Worker
means were about 2.98 and 3.7 ms, Present means 0.754 and 1.02 ms. Only
the latter session supplied the 2.71 ms mean fence wait, 0.92 ms GPU
interval and roughly 48.4 ms worker peak. Pool pressure and context entry
showed little evidence of contention. These averages cannot identify the
slow phase on the same job or establish why the sessions differed.

**Hypothesis.** Start with the elapsed host wait for the Vulkan fence.
The single submission depends on keyed input ownership and can sit behind
other GPU work. Its fence also covers work outside the interpolation
timestamps. Host descheduling can extend the observed wait. A long request
can miss its cutoff and suppress later jobs through the existing cost
estimate. Slow Present calls can independently block the presenter or
trigger its draw-cost guard. Subtracting a GPU mean from a fence mean
cannot isolate queueing, mutex contention or CPU wake delay.

The patch therefore measures each job. No evidence supports changing
the two required D3D Flush sites, key transitions, queue, barriers, fence
wait or private result publication. Alpha 2.3 still drains submitted work
on cancellation, checks freshness again after handoff and quarantines
uncertain completion. The capture loop, `pacing.h` and Vulkan command
recording and submission paths are unchanged. Edge blur needs a separate
image-quality investigation.

## Optional worker columns

The extra System WGC trace choice allocates 8,192 fixed slots before
thread startup (about 1.13 MiB). Only a launched job with a retained
phase row gets a pointer. The worker writes that slot until it publishes
its completion under the existing lock. The presenter matches the B ID
under that lock or after join. Replacement and focus changes never
recycle slots. Both threads join before serialization and storage release.
Overflow uses the existing omission counter. Other choices allocate no
slots, add no clock reads and keep the original phase CSV columns.

Times are integer microseconds. A missing stage is `-1`. A short call
can round to zero. Unobserved jobs have no usable phase data.

| Appended fields | Measurement |
|---|---|
| dispatch_us | Enqueue to pickup. Subtract from request_us to recover worker service time. |
| input_key_us, input_context_us | D3D input AcquireSync calls together, then protected context entry. |
| input_copies, input_copy_us | Count of shared input copies and time from context entry through checks, copy and leave. Zero copies means an untouched abort after key acquisition. |
| input_flush_us, input_release_us | Input Flush and the subsequent key releases. An untouched abort can release without flushing. |
| vk_host_us | End of input releases to start of output acquisition. Includes recording, submit, fence, optional query read and cache update. |
| queue_submit_us, fence_wait_us | Existing host intervals inside vk_host_us, rounded separately. Vulkan keyed waits cannot be isolated within these timings. |
| interpolate_gpu_us | Existing overlapping timestamp interval, including resampling in Half. Missing, invalid or implausibly long samples are unavailable. |
| output_key_us, result_host_us | AcquireSync(1), then freshness check through ReleaseSync(0). |
| output_copy_us, output_flush_us, output_release_us | Subsets of result_host_us. A late drain can return key 0 without a copy or Flush. A copy can also be rejected by the final freshness check. |
| finish_lag_us, collect_lag_us | Worker end to recording the publication decision under lock, then to presenter collection. Both are outside request_us. Post-join collection leaves collect_lag_us unavailable. |

Use the top-level times independently. Checks, accounting and scheduling
can leave a residual. Collection lag includes presenter activity and wake
delay. No new measurement feeds the estimator or authorizes texture reuse.
Use `worker_state` for lifecycle and `fg` for outcome. A published result
can still miss presentation. No extra GPU queries, waits, files or live
per-frame writes are required.

GUI logs omit titles, process IDs and filesystem error paths. Reservation
uses the timestamp, counter and exclusive directory creation. The existing
fixed-name, bounded STORE writer, CRC verification and no-replace publication
remain in place. Use a trusted writable directory. Verification does not
protect against another writer racing changes to local session files.

## QWFG 1.1.0 Alpha 2 · budget and logging

## What A2 changes

A2 uses Legacy's source and arrival checks, optional midpoint deadline,
cutoff and immediate real fallback. Stable remains independent. No new
queue, wait loop, clock, automatic resolution switch or GPU command.
A2 still charges every submitted job, including a cancelled one, from
enqueue to worker completion. This includes dispatch, D3D handoff,
Vulkan and fence wait, and output handling. The existing fence and
shader counters overlap portions of this host cost. Do not add them.
The separate Present estimate covers host draw cost including copy.

BudgetRecovery remembers the last six consecutive published requests
with duration plus 350 us at most two thirds of their individual windows.
A pre-submit abort clears the evidence. A skipped job gives no service
sample. An expensive submitted job can arm one early attempt if recent
history qualifies for the existing 100 ms retry and its duration is
at most three original windows. No early attempt follows a long stall.
Legacy backoff uses presenter observation time as before. The extra A2
gate uses actual worker completion time. This distinction avoids
accelerating sustained probes due to polling delays.

Only consider that attempt when the ordinary estimate still blocks
admission. Require all of the following.

* 40 to under 100 ms since completion, two successful real submissions
  without a half-step miss, no intervening replacement, clock break,
  drawing failure, lost credit or reset.
* Source and host spans within 12.5% of each other, available window at
  least 7/8 of the original request budget, and recent nonzero draw cost
  at most one third of the current window.
* The maximum of the six durations plus 700 us fits within two thirds
  of the new window. The usual 800 us floor, latest Present guard,
  worker availability, cooldown, spacing, actual swap-chain credit,
  freshness, cutoff, publication ID and real-priority checks remain.

The attempt consumes its evidence. It leaves the high cost estimate
intact until a submitted sample updates it. An immediate repeat overrun
returns to normal backoff. There is no unconditional retry on every
skipped input. Tighter windows without qualifying history keep the
original retry policy. Missing observations cannot prove recovery.

## Diagnostics

`x2_timing=adaptive_alpha2` and `a2_early_probes` identify the arm and
launched early jobs. Original CSV fields remain in place. Phase rows
append the following microsecond fields grouped by real B ID.

| Fields | Definition |
|---|---|
| estimate_age_us, estimate_us | Age since worker completion, effective estimate for this decision. Age -1 if unavailable. A stale estimate may expire to zero. |
| admit_slack_us, present_cost_us | Cutoff minus admission minus guarded estimate with floor, and separate recent draw estimate |
| budget_reason | not_evaluated, cold, fit, window_floor, tighter, estimate, overrun_backoff, present_pressure, retry_probe or early_probe. Read fg and real for final outcomes including denial of credit. |
| worker_state | published, drained after submission, censored before submission or unobserved (including no job) |
| request_us, request_budget_us, worker_slack_us, worker_end_us | Actual enqueue-to-end duration, cutoff minus enqueue, signed remaining budget and completion time. Negative slack means overrun. A censored duration covers only partial work. |

Ignore numeric defaults on not_evaluated rows. Source/arrival/admission
timestamps isolate capture delay. Submitted observations are associated
by ID even if the ticket was replaced. The bounded trace can omit later
tickets. No per-frame disk writes were added to the active path.

## Session persistence

The GUI creates a fresh directory for each start and closes its log
under the log lock. Trace output follows worker and capture joins.
After stop the app builds a ZIP32 STORE image from fixed flat names,
with a 32 MiB payload cap and per-file CRC32. It checks the reopened
temporary file byte-for-byte and checks payload CRCs before a same-volume
no-replace move on Windows. Only verified inputs are removed. A failure
before publication leaves original files in place. An error cleaning up
after publication can leave a verified ZIP and extra raw files. No shell,
external archiver or extraction code runs in the application.

## Earlier versions

## QWFG 1.1.0 Alpha 1.1 · cadence-confirmed real phase

Alpha 1.1 extends only RealPhase's target selection in stable timing.
Eight mutually comparable source/arrival intervals confirm a conservative
lower-envelope span. A compressed span (below configured cap period),
large change, loss, replacement, or untrusted clock withdraws confirmation.
For a confirmed span longer than the cap period, the new target is the
nonnegative minimum of 12 ms, 3/4 confirmed span minus recent positive
capture lead, and cap period minus 1.25 ms minus lead. This retains a
nominal margin for a sudden cap-rate arrival, not a guarantee against all
possible jitter. Otherwise the original Alpha 1 target is used. Existing
offset slew, overload, midpoint cutoff, lifetime and synchronization gates
are retained. Legacy is untouched. Phase CSV adds confirmed/candidate
span, confirmation count, available admission window, cost and probe delay;
session-specific filenames preserve all three traces at stop.

The following sections describe the Alpha 1 foundation; the original cap
formula below is now the fallback for unconfirmed cadence.

# QWFG 1.1.0 Alpha 1 · real deadlines

## A1 policy and bounds

Only the dynamic, X2-enabled presenter opts into RealPhase. Source IDs,
WGC arrival and source QPC microseconds, the single pending real, one
worker publication and the chain-owned credit retain their 1.0.3.7 roles.
No queue or polling loop was added. Grant still waits on stop, wake,
credit, timer and messages. Minimize retains the existing stop/restart
contract. A focus reset cancels publication and clears phase state.

At admission, desired offset is max(0, min(12 ms, 3/4 configured cap
period) minus estimated positive source lead). The lead estimate follows
increases immediately and decays by at most 125 us per input. The real
deadline is the latest of admission, source plus offset, and previous real
completion plus half a refresh. That last floor protects against bursts
after a stall. Offset bounds do not bound driver or OS delays. Stale
tickets still expire at the existing source age limit. A newer lease can
replace a ticket even after a successful FG. Measure these losses.

Reset the offset on replacement, broken sequence, clock discontinuity,
expired/abandoned real or previous real completion at least half a cap
period late. Restore at most 1 ms per accepted input after reset. During
repeated overload (existing worker backoff at least 500 ms), shed 1 ms
per ticket until the last 150 ms before a probe, then restore gradually.
No change to Plan::sample, estimate history, retry thresholds or probe
selection. A shorter optional window can still affect measured budgets.

Aim for the earlier of the old midpoint target and the center between
last real completion and this real deadline, clamped for arrival and
existing spacing. The cutoff never exceeds the original cutoff or the
real deadline minus half a refresh. Reject optional work if the window
collapses. Dropped, refused, rejected, late, successful or uncredited FG
cannot move the admitted stable real deadline. Backoff, missing grants
and blocking driver calls may delay actual submission. Legacy keeps its
immediate fallback. The existing adaptive recovery and Vulkan paths are
unchanged.

## Phase trace

An optional presenter-owned vector reserves 8192 tickets and counts
overflow. It writes once on shutdown. Join qwfg-phase.csv to the original
attempt trace by chain_token and b_id. Times use integer QPC microseconds.
Source, arrival, admission, original plans and cutoff describe the ticket
before draw attempts. Zero mid plan/cutoff means no candidate was timed.
Submit is the last attempted Present start for each kind, blank if absent.
Error is signed start minus admission plan, including legacy fallback.
Use successful rows for cadence. Real end includes host bookkeeping.
prev_fg refers to the previous successful real's paired FG. Compare it
with fg=ok on real=ok rows. Inspect replaced, expired, late, focus and
stop separately. A requested FG on a cancelled ticket can remain pending.

hold_plan_us excludes source_wait_us (positive source lead remaining at
admission). held_us measures only waits after the source time with no
outstanding FG, credit or retry before the real target. credit_wait_us
counts waits entered without credit. other_wait_us includes worker,
timer, source, retry and oversleep time outside those two categories.
These measure presenter wait calls, excluding CPU work and Present.
Check phase events, focus_resets and omitted counts. OS history remains
sampled. Physical scanout stays unknown.

## Earlier engineering notes

## 1.0.3.6 · Transient GPU pressure and sampled content

Real game logs in 1.0.3.5 showed low shader timestamps alongside much
longer fence and Present host waits. No measured causal separation of
the game, compositor and graphics driver is available. Avoid moving
work to another device or weakening synchronization without evidence.
The single worker, shared texture protocol, upstream shader set, capture
interval and DXGI configuration are unchanged.

For adaptive admission, use the request-to-completion cost of submitted
jobs (including dispatch delay), measured even when publication is
cancelled. Compare to the remaining request-to-cutoff interval with
the existing margin. A measured overrun starts 250 ms probe delay;
successive overt deadline cost samples double to 500/1000 ms. An
affordable probe replaces the expired cost rather than retaining the peak.
Separate Draw wall-time observation (including copy, Present and trace
overhead in trace mode) retains a recent decaying peak for 250 ms.
If predicted midpoint draw completion reaches the original real target,
skip optional work without shifting real time, issuing a GPU job, or
charging a failed midpoint. Both checks are estimates, not preemption.
Repeated slow draws can suppress FG. Credit, freshness and actual
cutoffs remain authoritative.

Trace mode only: after a successful FG submission, take 5 × 16 × 16
aligned sparse samples of the exact private A/B/FG textures into one
80 × 48 BGRA staging texture, then issue an event. The owner polls once
per 50 ms at most, no Flush, no blocking map and no new fence. No probe
starts more often than every 500 ms or while a previous probe is pending.
The owner serializes this copy before another job can reuse the FG
result, and immutable A/B leases survive until submission. D3D context
command order and normal resource tracking protect the queued read;
producer reuse is ordered after it on the same context. A failed probe
disables content diagnostics, not the primary output. Results are
bounded to 1,024 rows, token-associated, and saved at stop; the last
pending sample is not waited on. Only mean absolute RGB8 differences
and classifications are written. This sparse readback is not included
in ordinary live operation, and does not prove full-frame interpolation
or physical scanout. The trace marker is excluded because the sample
uses the private generated image rather than the marked back buffer.

Plain F10 is registered for the lifetime of a capture session,
toggles detailed/off, and is released on teardown; the independent
legacy chord retains its cycle behavior. Hotkey conflicts are reported.

## 1.0.3.5 · Capture and output audit

**Timing hypothesis.** Recurrent three-refresh spacing even without interpolation makes a capture-side experiment useful. It cannot identify a game limiter, source changes, composition scheduling or an OS default. Cheap Vulkan timestamps can coexist with long worker or Present calls. Small observed D3D lock waits provide little basis for splitting devices and adding transfers.

- [MinUpdateInterval](https://learn.microsoft.com/en-us/uwp/api/windows.graphics.capture.graphicscapturesession.minupdateinterval) uses a TimeSpan. Build with Windows SDK 26100. Query IGraphicsCaptureSession5 at runtime. System mode reads only. In Paced mode follow [WebRTC](https://webrtc.googlesource.com/src/+/refs/heads/main/modules/desktop_capture/win/wgc_capture_session.cc) for ordinary positive intervals, keeping shorter settings. Treat zero through 9,999 ticks as ambiguous based on [sample issue 82](https://github.com/robmikh/Win32CaptureSample/issues/82) and [capture issue 144](https://github.com/NiiightmareXD/windows-capture/issues/144). These reports do not establish universal behavior. Negative values are left alone.
- Request whole milliseconds rounded down from 1000 / cap, with cap bounded to 20–144. This gives 33/16/13 ms for 30/60/72, leaving fractional headroom. No zero or sub-ms requests. Missing interface, failed reads or setter errors leave capture on the available session settings. Log the target, original value, status, HRESULTs and independent post-start readback. No retry loop. The source admission policy still applies. QueryDisplayConfig logs configured active target ratios once. They do not measure VRR or scanout.
- FrameArrived increments an atomic and sets an auto-reset event. Notices, wakes, empty wakes and multi-frame batches are sampled asynchronously. Signals can merge. Only drained_extra counts known superseded frames. Neither notices minus wakes nor a gap measures OS losses. Focused raw stamp and local evaluation deltas use the same seven bins in ms, ≤0, (0,3.5), [3.5,10.5), [10.5,17.5), [17.5,24.5), [24.5,31.5), ≥31.5. Focus-discarded samples break the interval series.
- In 1.0.3.4 the mailbox waited for COM release and WGC Close after the private copy. Now publish and signal after CopySubresourceRegion and End(query), outside the context guard. Only the producer retains WGC references. Consumers use the ordered protected context. The lease prevents recycling during release. No new queue, flush, CPU pixel access or GPU fence. Keep expiry and focus checks before handoff and again in the presenter. A slow Close can still stall subsequent frames.
- Capture-to-publish measures evaluation to mailbox handoff. Capture copy host includes release. Frame close covers texture/interface release and Close for attempted ownership copies. Worker dispatch is request to pickup. Input/output key metrics cover D3D acquires. Queue submit and fence wait split the existing host duration. Result host includes validity checks, optional private copy, Flush and key release. Worker, GPU, waits and submission measures overlap. Present host excludes DXGI credit waits and optional queries.

**Visibility.** Only trace mode uploads a small constant marker after the private back-buffer copy, once per prepared token including retries. It records every attempted Present up to the fixed bound in owner-thread memory. The file is written after hiding and joining. It queries [GetLastPresentCount](https://learn.microsoft.com/en-us/windows/win32/api/dxgi/nf-dxgi-idxgiswapchain-getlastpresentcount) only on S_OK. [Flip-model guidance](https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/dxgi-flip-model) relates that ID to PresentCount. Probe [GetFrameStatistics](https://learn.microsoft.com/en-us/windows/win32/api/dxgi/nf-dxgi-idxgiswapchain-getframestatistics) at most ten times per second of successful submissions. Accept only advancing, nonzero exact ID/refresh matches from a bounded 128-entry table with a plausible sync clock. Ignore repeats, clear history on hide, disjoint, errors or regressions. SyncQPCTime is a scheduler sample. It is not the physical display time of a particular pixel.

Multi-monitor and other fullscreen applications can invalidate statistics. Hardware flip queues may return stale observations without DwmFlush. Never force this blocking synchronization. [GetFrameStatisticsMedia](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_3/nf-dxgi1_3-idxgiswapchainmedia-getframestatisticsmedia) concerns custom refresh approval. This chain requests no custom duration. No display rate or inferred dropped-frame total is derived from these probes.

## 1.0.3.4 · Bounded interpolation workload

Session counters pointed to budget skips much more often than spacing skips. Shader changes in the game were not instrumented. That observation motivates an opt-in workload change. Admission, spacing, deadline, credit, cancellation and focus policies remain as in 1.0.3.3.

**Source audit.** The [pinned ZeroFG API](https://github.com/hy300leosquizz-ctrl/ZeroFG/blob/1e4b887c535d68d94051a9603026d04f60994e0b/include/zerofg/zerofg.h) describes ReallyZero as the economy engine. ZeroLight is for the other engine. [Integration guidance](https://github.com/hy300leosquizz-ctrl/ZeroFG/blob/1e4b887c535d68d94051a9603026d04f60994e0b/INTEGRATION.md) describes optional device features and direct packed output. There is no lower ReallyZero quality preset in CreateInfo. No new feature set, engine, shader or lab switch is enabled.

The actual [DfContext::PlanLevels](https://github.com/hy300leosquizz-ctrl/ZeroFG/blob/1e4b887c535d68d94051a9603026d04f60994e0b/src/df/df_context.cc) selects a finest flow level between 1 and 3 with a width threshold of 400 and available pyramid levels. At 1920×1080 it uses level 3, roughly 240×135. A 75% width can increase flow density by selecting level 2 at 1440. A trial with a width floor to avoid that transition failed the unchanged HD pan comparison. Exact halving produces level 2 at 960×540 with roughly the same 240×135 flow grid. This primarily reduces full-picture work, including synthesis and cleanup. It does not quarter every pass.

**Half FG transaction.** Shared keyed BGRA textures, private real leases and presentation surfaces keep the original extent. The presenter and capture device perform the same D3D11 operations. Only the Vulkan worker changes its image usage and work between acquisition and release.

1. Verify the additional BGRA blit source and packed linear filtering features plus the actual external usage at import. Acquire the shared inputs in TRANSFER_SRC_OPTIMAL and the output in TRANSFER_DST_OPTIMAL. The external layout remains GENERAL with the same first-output discard and keyed mutex protocol.
2. Linear-blit the inputs into two persistent device-local sampled BGRA images. Use ceil(width/2) × ceil(height/2). Transition the written images to shader-read layout. The cached previous B is eligible only by matching nonzero sequence after a completed submission. A D3D copy canceled before submission cannot populate this separate cache.
3. Call the same ReallyZero/Compat Interpolate at 0.5. Direct storage output goes into a private A2B10G10R10 image. A single linear blit converts and enlarges it into the full-size BGRA output. Native retains its original engine fallback blit. Return all shared images to external ownership, wait on the same worker fence and perform the unchanged D3D11 handoff. No new live pixel mapping, submit, queue, fence wait or per-pair texture allocation.
4. Total GPU timestamps include both resampling steps. The optional intermediate timestamp intervals are approximate GPU boundaries on that queue and may reflect concurrent GPU work. `down_ms`, `engine_ms`, `up_ms` are interval means. Session `downscales` and `upscales` count completed operations. Native has no separate resampling markers. A missing timing is -1. The scheduler still uses submitted worker cost. Logical copy counters cover D3D copies only and exclude Vulkan resampling and internal memory traffic.

## 1.0.3.3 midpoint spacing guard

Use the last successful real host completion timestamp, reset with the
focus epoch. Adaptive admission may advance the midpoint due time to
the last real completion plus half a display period, but may not move
the cutoff or the real target. If the earliest permitted midpoint meets
or exceeds the original cutoff, select real-only without launching a
worker or charging a midpoint failure. This is a conservative policy
choice, not a measured compositor schedule; real frames are never delayed
to satisfy this guard. It does not prevent a short interval to an urgent
real following a slow Present. Log short host intervals to both kinds
separately. Preserve the native waitable credit, no additional queue.

## 1.0.3.2 copy budget

After acquiring the input keys, the worker checks freshness again. The
short immediate-context lock groups input copies and rechecks the
deadline and publication without waiting on GPU or session locks.
If no write occurred, return both acquired keys to zero and leave the
cache unchanged. If B was copied, flushed and released to zero before
submission was cancelled, retain its exact frame ID in the cache; a
subsequent matching A uses the same existing cached-input keyed protocol.
The swap-chain path also rechecks freshness before the back-buffer copy
and deadline after context entry. Native credits and final Present checks
remain unchanged. No change to shader passes or external barriers.
Copy payload counts and context-entry timings are diagnostic estimates,
not measured transfer bandwidth or proof of game FPS improvement.

## What carried over

| Evidence | Design decision |
| --- | --- |
| HLSL 0.2.6, `hlsl/native/output_wait.h`, `present_ticket.h` and `hlsl/src/scheduler.rs` | Retain a consumed latency credit and a single prepared buffer across retries. Older observations of capture/copy stalls, long Present calls and frequent credit misses make a shader-only speed estimate unsafe. Version 0.2.6 already addressed credit handling. No physical improvement is assumed. |
| ZeroFG 0.2.0, `zerofg/live_preview.inl` | It copied a captured frame into a shared image, blitted inputs and outputs, waited for compute and showed generated frames in a preview. Preserve the NT-handle and keyed ownership design. Replace the sequential loop, conversion copies, local sequence as a clock and generated-only output. |
| Earlier isolated 720p test | The only hardware evidence is an RTX 5060 Laptop running the earlier ReallyZero/Compat workload, 768/768 valid over 12 runs, 0.299 ms median Vulkan and 0.375 ms median host submit/wait. The 780M was enumerated only. This excludes capture, interop and presentation. The BGRA workload here is different. |

Camera ghosting remains a risk. External frames supply no depth, engine motion vectors or reliable HUD mask. The test reticle measures a controlled case. There is no injection, driver control, game integration, model or separate HUD pass.

## Bounded live path

1. The UI requires an explicit target and a registered stop shortcut. It passes HWND and PID only. The free-threaded WGC pool targets the game HWND with the default border. Callbacks own wake events and a notification counter. `captureLoop` drains up to three frames per wake, retaining the newest. It checks size, focus and [SystemRelativeTime](https://learn.microsoft.com/en-us/uwp/api/windows.graphics.capture.direct3d11captureframe.systemrelativetime) in the QPC domain, converting 100 ns ticks to microseconds. `Source` rejects invalid, nonmonotonic, old or excessively future samples and limits cadence. A gap advances the sequence. IDs never restart within a session.
2. The producer copies a BGRA region while the WGC frame is valid. Six reusable private textures have immutable shared leases. Recycling requires released consumers and a completed D3D event, queried without flushing. Reads and subsequent writes use the same multithread-protected immediate context in command order. A full pool drops the capture. Only the newest lease occupies the mailbox. Capture-only batches a Flush every four submitted copies and pool pressure can kick submission at most once per 50 ms. Submission costs are logged.
3. `pump` owns the only output ticket and the last successfully presented real A. A fresh B can replace pending work. A midpoint requires consecutive IDs, sane source and arrival spacing, available worker and refresh headroom. A single worker has at most one job including work awaiting pickup. There is no backlog. Worker waits do not hold the session mutex. Capture and output perform no keyed wait or CPU pixel map.
4. A DirectComposition visual shows the flip-sequential chain in a topmost layered, nonactivating, click-through window. Capturing a specific other HWND is primary isolation. Display affinity exclusion is best effort. The same path serves corner preview. The chain uses three buffers, maximum latency two (experimental) and a [waitable credit](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_3/nf-dxgi1_3-idxgiswapchain2-getframelatencywaitableobject). The owner waits on stop, producer/worker wake, missing credit, timer and messages. Present uses sync interval 1 with DO_NOT_WAIT. A busy retry retains the credit and prepared token with 1/2/4/8 ms backoff. A different token must copy anew. Driver calls can still stall or contend on the shared context.

## Interop audit

`Graphics::open` selects DXGI hardware. `Interop::open` requires a valid identical Vulkan LUID, graphics+compute queue and external memory and keyed mutex extensions. The test for each image includes format, usage, tiling, extent, importable compatible handle type and sample count. Three single-level, single-sample BGRA8 textures use D3D11 NT handles and keyed mutexes. `SharedImage::create` intersects image and handle memory type masks with device-local types, dedicates each allocation to its image and closes the application handle after import. The imported memory retains its own reference. Hybrid display or WGC routing can still incur additional copies.

| Resource | D3D11 before submission | Vulkan acquire → release | D3D11 afterward |
| --- | --- | --- | --- |
| Fresh A and B | Acquire 0, copy, batch Flush, release 1 | 1 → 0 | Available for reuse |
| A matching the last computed B by ID | Leave untouched | 0 → 0 | Available for reuse |
| Shared output | Initially key 0 | 0 → 1 | Acquire 1, copy to a private result if current, Flush that copy, release 0 |

- Each submit uses [Win32 keyed mutex info](https://docs.vulkan.org/refpages/latest/refpages/source/VkWin32KeyedMutexAcquireReleaseInfoKHR.html). Explicit EXTERNAL ↔ local queue-family transfers surround interpolation. D3D11's [external layout](https://docs.vulkan.org/spec/latest/chapters/resources.html#resources-external-image-layouts) is GENERAL, including preserved input on first acquire. Only the first full output write discards prior contents. Inputs use SHADER_READ_ONLY_OPTIMAL locally. The engine blits its internal packed output to BGRA and returns GENERAL. All images leave in GENERAL.
- Both `Bench::pair` and `Interop::generate` call `Bench::execute`. Before timestamps and every Interpolate, one ALL_COMMANDS → ALL_COMMANDS memory barrier makes earlier writes visible to subsequent reads and writes, including internal scratch. The host fence controls command reuse. External image transfers alone do not order private buffers. See [Vulkan synchronization](https://docs.vulkan.org/spec/latest/chapters/synchronization.html#synchronization-queue-transfers).
- A separate **intra-call** hazard requires the one upstream change. CMake hashes ZeroFG 1.3.0 and its `src/df/df_context.cc`, compiles a marked copy with a compute/transfer → transfer barrier before the cleanup clear of `clean_.buffer()`, and leaves upstream sources and SPIR-V intact. See NOTICE and [the pinned source](https://github.com/hy300leosquizz-ctrl/ZeroFG/tree/1e4b887c535d68d94051a9603026d04f60994e0b).
- `consumeOutput` submits CopyResource and measures [Flush](https://learn.microsoft.com/en-us/windows/win32/api/d3d11/nf-d3d11-id3d11device-opensharedresource) **before** ReleaseSync(0). Flush submits work. The [keyed protocol](https://learn.microsoft.com/en-us/windows/win32/api/dxgi/nf-dxgi-idxgikeyedmutex-releasesync) orders the next writer. A late result still drains key 1 and returns 0 without copying. A canceled pre-submit input transaction returns key 0. The private result cannot be overwritten by a second job while its ticket is eligible. The eventual back-buffer copy is ordered on the same D3D context.

## Order, cancellation and failure

A seed is due as soon as its timestamp permits. In live sessions, span is the minimum of source delta and host delta, after display, configured cap and pair-coherence checks. The previous fixed-period policy remains in legacy replay tests. The anchor is the earlier of arrival B and source B + T/2. Target AB at anchor + 0.25 span, discard it by +0.45, target B at +0.75. This defers B for interpolation. Missing the midpoint deadline promotes B immediately. An old real expires after max(50 ms, 2T). A decaying recent worker peak and guard margin reject jobs unlikely to fit. Two missed midpoints trigger a cooldown of at least 100 ms. Live estimates expire after one second to permit controlled recovery probes. Submitted cancelled jobs report their actual wall time; pre-submit cancellations do not replace that estimate. Falling below target refresh selects real only.

Tokens 2B−1 and 2B identify midpoint and real. Worker completion never advances this cursor. Cancellation disarms publication under the same lock as completion. A late worker cannot republish an old ID. The worker rechecks freshness after the output handoff. The presenter checks focus, stop, mailbox and deadline again before Present. Focus reset hides output, clears prepared, pending and ready state, drops leases and rejects captures older than the new epoch. A fresh real must seed again. A Present already accepted by the OS cannot be withdrawn. Focus checks are sampled and an extremely brief focus change may go unobserved.

Stop wakes waiters, hides output and joins both threads before retiring resources. WGC callbacks are revoked before the pool closes. Resize, source closure, minimize, device loss or interop failure end the session. A D3D keyed wait is limited to 100 ms, Vulkan keyed waits to 250 ms each and the live fence wait to 3 s. If fence completion is uncertain the graph is retained until process exit and restart is disabled. Driver calls themselves have no hard real-time guarantee. No physical monitor, interop or latency conclusion follows from the tests.

## Capture and pacing review for 1.0.1

A low acceptance ratio was observed even with output and interpolation disabled. The old single invalid counter could not distinguish duplicates from delay or clock skew. A fast isolated GPU sample cannot diagnose a stopped capture path. This patch keeps the engine, image formats, worker, shader set, synchronization protocol, compute budget and midpoint deadlines unchanged.

- The WinRT duration conversion divides 100 ns ticks by ten. Host QPC uses frequency-scaled whole seconds and remainder. Both yield microseconds. The producer records their signed difference before surface access. No measured offset justifies rebasing, replacing a missing stamp with arrival time or relaxing the old-frame cutoff.
- A duplicate or out-of-order stamp leaves the watermark, cap phase and sequence untouched. A cap rejection advances only the observed watermark. A future outlier never sets it. A backwards jump must catch up to a fresh, strictly increasing stamp in the shared QPC domain. With a genuine persistent clock mismatch output can remain unavailable. The app will not replay past pixels. A source gap over 1.5 periods, observed focus break or failed ownership copy breaks adjacency once on resumption. Source IDs identify candidates. The accepted counter includes only fresh copies delivered to the mailbox.
- The real ticket cannot run before its stamp. In 1.0.1 a lead above 1 ms and no greater than the smaller of 8 ms and half a source interval permitted a deferred real only. Version 1.0.2 supersedes this restriction. A larger lead is rejected. Three invalid zero, old or excessive future observations before the next eligible frame also mark that frame untrusted. Interpolation requires two trusted endpoints plus all prior admission checks. Nothing is queued for an invalid stamp.
- A busy midpoint loses its retry delay on expiry or replacement. Credit is still mandatory. The old 150 ms no-output reset discarded the mailbox and moved the focus boundary on a stall. A short stall now holds the last visual without another Present. At 250 ms the output hides without consuming the next fresh real. Real expiry and pair checks remain active. Actual focus loss still cancels the worker result, hides immediately on observation and invalidates both source and arrival times from the old epoch.
- Capture times explicit entry into the already protected D3D11 immediate context. Lock sections cover only a non-flushing completion poll or the copy and event marker. A lease that aged out waiting for the context is dropped before copying. Check age again after frame release and any capture-only Flush. The worker does not hold this lock across keyed waits or Vulkan submission. Timing entry includes instrumentation and scheduling overhead. It cannot by itself attribute contention to a particular thread.

## Clock and overlay review for 1.0.2

Previously a coherent positive source lead over 1 ms passed capture yet disabled interpolation. Keep the existing lead limit of min(8 ms, half a cap period) and the existing age, monotonicity and discontinuity checks. Three invalid zero, old or excessive future observations still disqualify the next accepted endpoint. When either endpoint leads, require the difference between the source interval and the arrival interval to stay within the same lead limit, in addition to both independent cadence checks. A swing outside that range selects real-only output for that pair. No offset is estimated or subtracted. The real due time is at least the raw source time even with compressed callbacks or an expired midpoint.

Only the presenter waits for a DXGI grant. The stop event has the first index. If another event wins while a grant is missing, the owner performs one nonblocking credit probe before returning to scheduling. A direct wait result already consumed the signal. Both paths latch it until Present consumes it, including across retry and replacement. The GPU worker never waits on this handle.

A newer real supersedes an older real without adding an interpolation failure, including after a missed midpoint was already charged. Superseding an outstanding midpoint still records one loss. Replacing a ticket always prioritizes the new real. No second application ticket is created.

In 1.0.2 both surfaces retained three buffers and maximum frame latency one. Previous miss counts alone cannot isolate sustained compositor pressure from a simultaneous wake or a long Present call. Increasing latency to two could queue another stale frame and add a refresh of delay. Measure the new wait breakdown first. This release makes no claim about physical DXGI scheduling.


## 1.0.3 adaptive live policy

The capture limiter in Auto resolves to approximately display Hz / 2 at
session start. The manually chosen caps retain their ceiling. A valid
pair has adjacent IDs, bounded source and host spans and matching clocks,
with a maximum dynamic source interval of 50 ms at the usual caps.
No source timestamps are rewritten. The output still has one CPU-side
ticket, one worker, one mailbox and six capture textures.

Before starting an optional interpolation, the output thread acquires
the existing native credit without blocking. If there is no credit, the
real becomes due without charging a midpoint failure. A reserved credit
remains chain-owned. Maximum frame latency two is an explicit A/B trial
for the prior credit starvation, not a guarantee of lower latency.
Never bypass the waitable object or use a stale midpoint to increase counts.

Measured submitted worker duration is delivered even when the result is
cancelled, and checked under the worker mutex before the next admission.
When that exceeds the pair's deadline, the budget gate suppresses similar
work until one second has elapsed. Focus reset cancels tickets, not GPU
work already submitted. The next sufficiently cheap probe can recover.
A GPU already busy with a job cannot be forcibly preempted by this policy.

The optional diagnostics window is independent of the frame path,
click-through, off by default and updated at 4 Hz. It does not read image
pixels. Capture exclusion is best effort. Metrics are counter deltas and
mean-duration deltas; these do not measure actual game FPS, scanout,
GPU utilization or end-to-end latency. Five-second log windows and
250 ms HUD windows use the same definitions. The final summary preserves
cumulative diagnostic counts and duration peaks.


## 1.0.3.1 ticket correctness

Worker publication records either a ready ID or an explicitly rejected
ID under the same mutex. Arming/cancelling clears both. A rejection is
actionable only if it matches the current pending midpoint, and promotes
the real at max(now, source stamp), still subject to the native grant.
A cancelled or stale completion cannot affect the next ticket. Deadline
expiry retains chain-owned credit state but clears the expired ticket's
retry/backoff. The same rule applies when a new arrival replaces an
already expired ticket before the scheduler's action step.

Capture and presentation reject at the exact same max-age boundary.
Invalid admissions do not overwrite the active ticket's reason.
The existing asynchronous ownership, Vulkan shader set, BGRA formats,
six capture leases and max frame latency two are unchanged. The submitted
worker mean excludes pre-submit attempts, while the overall worker mean
includes them. Early active rejections and deadline misses are distinct
counters. A rejected/cancelled job is not necessarily a failed GPU dispatch.

## 1.0.3.7 budget recovery

An optional early probe is permitted only after six recent low-cost
submitted requests, with the stored cheap estimate fitting the current
window. Its delay is 100 ms; repeated misses return to conservative
250/500/1,000 ms backoff. A prior fitting estimate that blocks a shorter
capture interval expires after 250 ms in that tighter window. Availability,
output credit, clock validation, hard deadlines, and the real target
remain mandatory. No fence/key ownership or texture transfer changes.


## Alpha 2.1 (experimental): bounded input cadence guard

Only the new cadence timing selector enables this policy. It uses the A2 budget estimator and observes a ring of eight valid adjacent input intervals, independent of the last displayed real. The lower envelope is cleared on sequence, clock, focus or long-gap discontinuity. A proposed Legacy/A2 real deadline may move earlier than the original deadline (never before the source or admission time), leaving 2–6 ms of estimated Present/dispatch headroom before the earliest recent callback. If shortened, its FG cutoff is also bounded by the real deadline minus the existing half-refresh gap; unavailable interpolation is skipped. No new backlog, worker lifetime, GPU synchronization or forced Present is introduced. The guard is an estimate, not a guarantee of next arrival. Credit, overload and focus guards retain priority. Trace rows append cadence_floor_us and deadline_advance_us; the session reports a21_deadline_clamps.

## Alpha 2.2 (experimental): balanced mixed cadence

The new selector retains A2 budget recovery but only guards real deadlines when a ring of up to eight adjacent trusted source/arrival spans establishes a repeated short/long cadence. It requires at least four samples, two short intervals, a robust long/short ratio and a slower mean cadence. After short gaps in history only the classification can remain; the normal sequence and clock gates still block invalid interpolation. Stale classification expires. The actual previous real completion anchors the desired generated midpoint, bounded by admission time, minimum gap, original cutoff and current real deadline minus draw headroom. No extra ticket or forced Present. If no feasible window remains, skip optional work. Nonmixed cadence uses the unchanged A2 policy. Trace adds balanced_mid_shift_us and mixed_cadence_mean_us; report adds a22_deadline_clamps and a22_balanced_adjustments without extra files. Retained controls are unchanged.

## Alpha 2.3 (experimental): isolated worker recovery

The new selector includes A2.2 mixed-cadence scheduling. A separate
four-sample history of completed cheap requests recognizes an isolated
2x-plus-1 ms cost excursion (up to 30 ms). A candidate expires after
180 ms. After two on-time real completions and at least 35 ms for an
overrun, or one timely real and 15 ms for a successful long-window
outlier, an extra probe may use the recent cost bound plus conservative
headroom. It still requires a window of at least 4.5 ms, sufficiently
small Present cost, stable source/arrival timing, free worker, valid
sequence/clock, and actual presentation credit. No extension of real
deadline/cutoff. Consume the evidence on a probe and leave a 250 ms
minimum interval between extra probes. Sustained pressure, an invalid
sequence, stale history, missed real, cancellation before submission,
or presentation error invalidates the candidate; keep the usual A2
cost/backoff history. A2 early probe remains available under its
original criteria. Trace budget_reason=spike_probe and session
a23_spike_probes identify extra accepted probes.

The capture thread attaches observations to its immutable frame lease:
raw and host spans relative to the previous evaluated sample, latest
event wait (not a physical capture clock), prior nonempty producer
iteration duration and final Close duration, current drain cost and
batch count, source timestamp jump and previous interruption. These are
attribution aids rather than causal proof; discarded samples are still
counted in existing summary fields and do not get phase rows. No new
CSV, worker, queue, lock or GPU dispatch is introduced. The interpolation
engine and sampler keep their existing behavior.


## Adaptive reduced workload

Balanced and Half share the same transfer layout and external keyed textures.
Two independent interpolators and their private downscale and midpoint images
are allocated once before capture. The active path swaps ownership of those
resources and its input cache index after a completed fence, never shared
external ownership. No new queue or change in presentation deadlines. A
returning path may have stale cached sequence IDs; exact-ID tests prevent
reuse of the wrong input. The budget controller uses actual GPU and Vulkan
wall time relative to remaining job deadline and has asymmetric hysteresis.
