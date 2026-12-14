# Historical audit for 0.2.4

Read-only source comparison using the Git objects below. All paths are relative to `hlsl/`. The implementation starts from 0.2.3. These observations do not rank GPU speed.

| Version and source | What worked | Limitation and decision |
|---|---|---|
| 0.1.2 [ae9327f4](https://github.com/biciciarda0-lgtm/fg-overlay/tree/ae9327f4d45b5cd16ae983679d732913d5002f2c/hlsl) | `src/pacing.rs` SourceLimiter::accept retains absolute phase. `src/main.rs` service_pending uses fixed deadlines. In `native/engine.cpp` only draw_mid tests compute readiness. | X2 still scheduled unpaired reals at arrival + half and present_texture copied again on retry. Keep the independent real path, use immediate unpaired slots and retain later copy tickets. The 16 px match_tile grid and simpler Warp in `native/flow.hlsl` do not measure capture or presentation cost. |
| 0.1.8.1 [7b949541](https://github.com/biciciarda0-lgtm/fg-overlay/tree/7b949541f41ab22fdbd14f541cd0b0752c4a1c06/hlsl) (Cargo 0.1.8+fix.1) | `native/flow.hlsl` global_cost_px keeps 36 samples and independent_match uses at least ±6 px. `native/shader_test.cpp` gates camera error, object core and HUD. `src/pacing.rs` real_due makes unpaired reals immediate. | Keep the quality gates and `native/present_ticket.h` token reuse. Reject smaller aliased searches and the old Auto-only cost check in `src/budget.rs` admit. |
| 0.2.0 [d118a382](https://github.com/biciciarda0-lgtm/fg-overlay/tree/d118a38229186347a7c15708b4a67c8f41745be5/hlsl) | `native/flow.hlsl` Detail validates prior motion on 8×8 subtiles and HudAge packs four ages. `native/engine.cpp` advance swaps flow, scene and HUD history. | Warp returned on zero grid motion before consulting Detail. Keep the later zero-grid fix and cut validation. Exercise actual cached pairs and clear_pair, including HUD changes. |
| 0.2.3 [cf6e2744](https://github.com/biciciarda0-lgtm/fg-overlay/tree/cf6e27440005797fa91e3b545206ec8cac28158d/hlsl) | `native/compute_pipeline.h` dispatch shares three constant uploads across the DLL and benchmark. `src/budget.rs` sample consumes unique pair IDs. `native/engine.cpp` submit checks the compute event and a waitable slot. | `src/main.rs` output could present an old due real before taking the mailbox. A full swap chain counted toward fast compute downgrade, while pending-real reseeds did not inhibit promotion. Inactive estimates expired before the third good window could consult them. Fix those decisions and keep one pending pair. |

## Laptop evidence and limits

User-reported 0.1.1 RTX 5060 Laptop runs, in events per second:

| Source cap | Mean capture | Mean total overlay Present | Mailbox replacements |
|---:|---:|---:|---:|
| 30 | 30.2 | 22.4 | unknown |
| 60 | 46.2 | 50.1 | 382 |

Reported peaks were 37.34 ms host Present, 20.74 ms capture host and 12.52 ms sampled GPU copy. These counters do not establish game FPS, visible scanout, simultaneous peaks or a cause. At cap 30 fewer overlay Presents than captures were reported. At cap 60 the high replacement count makes redundant old-frame work worth testing. Neither run establishes that a cheaper matcher solves end-to-end stalls.

**Hot path.** Producer::push copies a borrowed WGC surface into a bounded owned texture. Capture and compute flush before event polling with DONOTFLUSH. Preserve these progress and lifetime guarantees, plus the final swap-chain copy. Removing the flush can strand work during capture-only or a quiet interval. Instead remove redundant timer polls, retry locking and repeated dispatch setup. Already submitted compute can still delay real copies on the same immediate context. No physical performance inference follows from static inspection or WARP.
