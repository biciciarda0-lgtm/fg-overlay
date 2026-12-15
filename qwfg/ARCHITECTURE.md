# QWFG 1.0.3.4 engineering review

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

1. The UI requires an explicit target and a registered stop shortcut. It passes HWND and PID only. The free-threaded WGC pool targets the game HWND with the default border. Callbacks own only wake events. `captureLoop` drains up to three frames per wake, retaining the newest. It checks size, focus and [SystemRelativeTime](https://learn.microsoft.com/en-us/uwp/api/windows.graphics.capture.direct3d11captureframe.systemrelativetime) in the QPC domain, converting 100 ns ticks to microseconds. `Source` rejects invalid, nonmonotonic, old or excessively future samples and limits cadence. A gap advances the sequence. IDs never restart within a session.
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
