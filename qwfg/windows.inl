// SPDX-License-Identifier: MIT
// Included in main.cpp on Windows only.
namespace capture=winrt::Windows::Graphics::Capture;
namespace directx=winrt::Windows::Graphics::DirectX;
using winrt::com_ptr;
using namespace qw;
struct Apartment {
    Apartment(){winrt::init_apartment(winrt::apartment_type::multi_threaded);}
    ~Apartment(){winrt::uninit_apartment();}
};
void hr(HRESULT rc,const char* op){
    if(FAILED(rc))throw std::runtime_error(std::string(op)+" HRESULT="+std::to_string(uint32_t(rc)));
}
Us qpcFrequency(){
    static const auto freq=[](){LARGE_INTEGER f;QueryPerformanceFrequency(&f);return f.QuadPart;}();
    return freq;
}
Us ticksNow(){
    LARGE_INTEGER t; QueryPerformanceCounter(&t);
    return t.QuadPart;
}
Us nowUs(){
    return qpcUs(ticksNow(),qpcFrequency());
}
struct Event {
    winrt::handle h;
    explicit Event(bool manual=false):h(CreateEventW(nullptr,manual,FALSE,nullptr)){
        require(bool(h),"CreateEvent failed");
    }
    void set()const{SetEvent(h.get());}
    bool signaled()const{return WaitForSingleObject(h.get(),0)==WAIT_OBJECT_0;}
};
enum class Mode {x2,preview,real,captureOnly,realDiagnostic};
struct Target {HWND hwnd{};DWORD pid{};};
bool exists(Target t){
    DWORD pid=0;
    return GetWindowThreadProcessId(t.hwnd,&pid)&&pid==t.pid&&IsWindowVisible(t.hwnd)&&!IsIconic(t.hwnd);
}
bool focused(Target t){
    auto front=GetForegroundWindow();
    return front && GetAncestor(front,GA_ROOT)==t.hwnd && exists(t);
}
struct Config {
    Target target;
    Mode mode;
    unsigned cap;
    LUID luid;
    std::wstring adapter;
    bool paced=false,trace=false,stable=false,fastBudget=false,guardedCadence=false,balancedCadence=false,stutterRecovery=false;
    bool workerPhases=false;
    Scale scale=Scale::native;
    bool recovery27=false,dynamic28=false,pipeline29=false,priority40=false,explicitCap=false,stability41=false,alpha50=false;
    GpuPriorityMode gpuPriorityMode=GpuPriorityMode::normal;
    bool explicitRealtimePriority=false;
    MultiplierMode multiplier=MultiplierMode::dynamic2x;
    bool experimentalCameraWarp=false,autoBackend=true;
};
struct Average {
    uint64_t n=0;
    double sum=0,peak=0;
    void add(double ms){++n;sum+=ms;peak=std::max(peak,ms);}
    double mean()const{return n?sum/n:-1;}
};
std::ostream& operator<<(std::ostream& o,const Average& a){
    return o<<a.n<<"/"<<a.mean()<<"/"<<(a.n?a.peak:-1.);
}
struct Range {
    uint64_t n=0;
    double sum=0,lo=0,hi=0;
    void add(Us us){
        double v=us/1000.;
        if(!n||v<lo)lo=v;
        if(!n||v>hi)hi=v;
        ++n;sum+=v;
    }
};
std::ostream& operator<<(std::ostream& o,const Range& r){
    if(!r.n)return o<<"0/-/-/-";
    return o<<r.n<<"/"<<r.lo<<"/"<<r.sum/r.n<<"/"<<r.hi;
}
struct Metrics {
    Cadence stamps,arrivals;
    uint64_t notices=0,wakes=0,empty=0,multiple=0;
    uint64_t retained=0,leased=0,pendingQueries=0,mailboxTaken=0;
    uint64_t bufferPeak=0,coalesced=0,focusDiscard=0,intervalChanges=0,intervalErrors=0;
    uint64_t gpuHolds=0,requestHolds=0;
    uint64_t bufferedWaits=0,fgWithoutCredit=0,midRetryDrops=0;
    uint64_t cancelFocus=0,cancelCutoff=0,cancelReject=0,cancelLate=0,cancelStop=0;
    Average schedulingDelay,midDelay,realDelay,submitToFence;
    uint64_t fenceWaitFallback=0,canceledDrains=0;
    Average mailboxAge,overwriteAge,sourceInterval,arrivalInterval;
    Average handoff,dispatch,keyIn,keyOut,queue,fence,resultHost,requestCost,requestBudget;
    uint64_t drained=0,evaluated=0,unfocused=0,focusReset=0,idleHide=0,preFocus=0;
    uint64_t duplicate=0,backward=0,zero=0,future=0,old=0,lead=0,untrusted=0,jumps=0;
    uint64_t expiredCopy=0,lostFocus=0,seeds=0,expiredReal=0,lateReal=0;
    std::array<uint64_t,size_t(Skip::count)> skip{};
    Range rawAge,rawDelta,arrivalDelta;
    Average drain,surface,waitContext,queryCall,copyCall,close;
    uint64_t captured=0,accepted=0,limited=0,invalid=0,busy=0,replaced=0;
    uint64_t jobs=0,completed=0,real=0,mid=0,late=0,skipped=0,stale=0,abandoned=0,submittedCost=0;
    uint64_t noCredit=0,drawing=0,cached=0,paused=0;
    uint64_t workerPreSubmitAbort=0,workerNoResult=0,earlyMidReject=0;
    uint64_t paceDelayed=0,shortToMid=0,shortToReal=0;
    uint64_t estimateSkips=0,windowSkips=0,gap50=0,gap100=0;
    uint64_t budgetProbes=0;
    uint64_t frameBytes=0,inputCopies=0,inputAvoided=0,inputAbortBeforeCopy=0;
    uint64_t cachedAfterCancel=0,cacheReuseAfterCancel=0,backAvoided=0;
    uint64_t noCreditMid=0,noCreditReal=0,creditProbe=0,creditCanceled=0,midLostCredit=0;
    uint64_t pendingSeen=0,pendingKept=0,replaceExpired=0,replaceMissing=0;
    uint64_t replaceMid=0,replaceAfter=0,replaceOnly=0;
    unsigned latency=0;
    WorkSize work{};
    bool reduced=false,activeHalf=false;
    uint64_t downscales=0,upscales=0,balancedJobs=0,halfJobs=0,scaleSwitches=0;
    Average down,engine,up,fenceResidual;
    Average overlap;
    uint64_t fenceReady=0,privateHits=0,deadlineMisses=0,paired=0;
    Average creditMid,creditReal,inputContext,backContext;
    Average age,copy,flush,outputFlush,captureFlush,worker,workerSubmitted,flow,submit,backcopy,present,gap,realAge,midAge;
    SyncCounters sync{};
    Average presentBlock;
    double queuePressure=-1.0;
    bool queuePressureValid=false;
    GpuPriorityState gpuPriorityState=GpuPriorityState::normal;
    uint64_t repeatedFrames=0,motionReuseHits=0,prepCount=0,synthCount=0,pairSynth=0,pairB=0;
    bool overloadFallback=false;
    std::array<uint64_t,5> gaps{};
    Average motionEst,synthesis;
    float lastPhase=0.5f;
    unsigned requestedMultiplier=2,effectiveMultiplier=2;
    GenRejectReason lastRejectReason=GenRejectReason::none;
    bool qwEngineActive=false,qwEngineFailed=false;
    bool cameraWarpRequested=false,cameraWarpDispatched=false;
    CameraWarpState cameraWarpState=CameraWarpState::off;
    CameraWarpFallbackReason cameraWarpFallback=CameraWarpFallbackReason::disabled;
    Average camReduce,camWarp;
    uint64_t camWarpDispatchedCount=0,camWarpFallbackCount=0;
    // Alpha 5.2 diagnostics
    uint32_t qwProcW=0,qwProcH=0;
    float qwProcScale=1.0f;
    uint64_t qwResSwitches=0;
    const char* qwResReason="initial_full";
    const char* backendSwitchReason="initial_qw";
    uint64_t backendSwitchesToCompat=0,backendSwitchesToQw=0;
    FrameIntervalStats frameIntervals{};
    Us last=0;
    unsigned hz=0,recommendedCap=0;
};
struct ImageSlot {
    com_ptr<ID3D11Texture2D> tex;
    Frame frame; // immutable for this lease
};
using Real=std::shared_ptr<ImageSlot>;
struct Session {
    Config cfg;
    Event stop{true},wake;
    std::atomic<bool> done=false,quarantined=false;
    std::atomic<unsigned> hud{0};
    bool traceWritten=false,filesOK=true;
    bool hudPlain=false; // immutable after hotkey registration, before worker start
    std::mutex mutex;
    Metrics totals;
    RealAudit audit;
    std::mutex priorityMutex;
    GpuPriorityController gpuPriority;
    void terminal(const Real& r,Outcome why,Us at){
        if(!cfg.priority40||!r)return;
        std::lock_guard guard(mutex);
        audit.finish(r->frame.rawId,why,at,r->frame.id);
    }
    CaptureBuffer<ImageSlot> buffer;
    std::atomic<Id> focusEpoch{0};
    // The lease itself stays under mutex. Readers can cancel optional
    // work while holding the D3D context without taking a session lock.
    std::atomic<bool> mailboxFull{false};
    std::wstring status=L"Preparing capture";
    std::string error;
    explicit Session(Config c):cfg(std::move(c)),audit(cfg.priority40),buffer(cfg.pipeline29){
        if(!gpuPriority.configure(cfg.gpuPriorityMode,cfg.explicitRealtimePriority)){
            report("gpu_priority_unsupported=1 reason=realtime_or_invalid_mode_fallback_normal");
            totals.gpuPriorityState=GpuPriorityState::unsupported;
        }
    }
    bool running()const{return !stop.signaled();}
    void fail(std::string e){
        {std::lock_guard g(mutex);if(error.empty())error=std::move(e);}
        stop.set();
    }
    void state(const wchar_t* message){std::lock_guard g(mutex);status=message;}
    template<class F> void count(F f){std::lock_guard g(mutex);f(totals);}
    Metrics snapshot(){std::lock_guard g(mutex);return totals;}
    Real take(){
        std::lock_guard g(mutex);
        if(!buffer.count)return {};
        const Us now=nowUs();
        const Us behindStep=(cfg.priority40&&!cfg.explicitCap&&totals.hz)?period(totals.hz):period(cfg.cap);
        const Us coalesceStep=cfg.alpha50?std::max<Us>(behindStep,period(cfg.cap)):behindStep;
        if(buffer.behind(now,coalesceStep)){
            auto old=buffer.pop();
            if(cfg.priority40)audit.finish(old.lease->frame.rawId,Outcome::coalesced,now,old.lease->frame.id);
            totals.overwriteAge.add((now-old.at)/1e3);++totals.coalesced;
        }
        auto first=buffer.pop();
        ++totals.mailboxTaken;
        totals.mailboxAge.add((now-first.at)/1e3);
        mailboxFull.store(buffer.count!=0,std::memory_order_release);
        return std::move(first.lease);
    }
    void clearBuffer(bool stopSession=false){
        std::lock_guard g(mutex);
        if(!stopSession)totals.focusDiscard+=buffer.count;
        while(buffer.count){
            auto r=buffer.pop().lease;
            if(cfg.priority40)audit.finish(r->frame.rawId,stopSession?Outcome::stopped:Outcome::focus,nowUs(),r->frame.id);
        }
        mailboxFull.store(false,std::memory_order_release);
    }
    // A queued successor invalidates legacy speculative work only. In 2.9
    // the presenter owns the active lease until Present, expiry or reset.
    bool ticketValid(Id epoch)const{
        return cfg.pipeline29?epoch==focusEpoch.load():!newer();
    }
    bool newer()const{return mailboxFull.load(std::memory_order_acquire);}
    template<class F> void protect(F fn){
        try{Apartment apt;fn();}
        catch(const winrt::hresult_error& e){fail("Windows capture error "+std::to_string(int32_t(e.code())));}
        catch(const std::filesystem::filesystem_error& e){fail("Session file error "+std::to_string(e.code().value()));}
        catch(const std::exception& e){fail(e.what());}
        catch(...){fail("Unexpected session failure");}
    }
};
void summary(Session& s,Us start,const char* label){
    auto m=s.snapshot();
    CopyCounts copies{m.copyCall.n,m.inputCopies,m.outputFlush.n,m.backcopy.n};
    double seconds=(nowUs()-start)/1e6;
    if(s.cfg.pipeline29)report("buffer_capacity=",s.buffer.capacity," buffer_peak=",m.bufferPeak,
        " buffer_coalesced=",m.coalesced," buffer_focus_discard=",m.focusDiscard,
        " wgc_adjustments=",m.intervalChanges," wgc_adjust_errors=",m.intervalErrors);
    if(s.cfg.mode==Mode::realDiagnostic)report("real_diagnostic=1 source_cap_disabled=1 physical_scanout=unknown");
    if(s.cfg.priority40)report("sync_admit_seed=",m.sync.admitSeed,
        " sync_admit_generate=",m.sync.admitGenerate,
        " sync_admit_cadence=",m.sync.admitCadence,
        " sync_admit_pressure=",m.sync.admitPressure,
        " sync_admit_budget=",m.sync.admitBudget,
        " sync_admit_refresh=",m.sync.admitRefresh,
        " sync_admit_stale=",m.sync.admitStale,
        " sync_preempt_capture=",m.sync.preemptCaptureWaiting,
        " sync_drop_cutoff=",m.sync.dropCutoff,
        " sync_drop_late_gpu=",m.sync.dropLateGpu,
        " sync_drop_credit_timeout=",m.sync.dropCreditTimeout,
        " sync_drop_rejected=",m.sync.dropRejected,
        " sync_drop_draw_late=",m.sync.dropDrawLate,
        " sync_drop_retry_limit=",m.sync.dropRetryLimit,
        " sync_drop_focus=",m.sync.dropFocus,
        " sync_drop_stop=",m.sync.dropStop,
        " sync_present_mid=",m.sync.presentMid,
        " sync_present_real=",m.sync.presentReal,
        " sync_expired_real=",m.sync.expiredReal,
        " sync_stall_recoveries=",m.sync.stallRecoveries);
    if(s.cfg.pipeline29)report("buffered_while_committed=",m.bufferedWaits,
        " gpu_overload_skips=",m.gpuHolds," request_overload_skips=",m.requestHolds,
        " fg_launched_without_credit=",m.fgWithoutCredit," mid_retry_drops=",m.midRetryDrops,
        " async_fence_waits=",m.fenceWaitFallback," drained_without_copy=",m.canceledDrains,
        " cancel_focus=",m.cancelFocus," cancel_cutoff=",m.cancelCutoff,
        " cancel_rejected=",m.cancelReject," cancel_draw_late=",m.cancelLate," cancel_stop=",m.cancelStop,
        " [n/mean/peak_ms] arrival_to_admit=",m.schedulingDelay,
        " queue_return_to_fence=",m.submitToFence," mid_due_to_draw=",m.midDelay," real_due_to_draw=",m.realDelay);
    report(std::fixed,std::setprecision(3),label," seconds=",seconds,
        " fg_path=",m.work.w?(m.reduced?(m.activeHalf?"half":"balanced"):"native"):"off"," work=",m.work.w,"x",m.work.h," balanced_jobs=",m.balancedJobs," half_jobs=",m.halfJobs," scale_switches=",m.scaleSwitches,
        " downscales=",m.downscales," upscales=",m.upscales,
        " hz=",m.hz," WGC=",m.captured," accepted=",m.accepted," limited=",m.limited,
        " invalid_stamp=",m.invalid," pool_busy=",m.busy," mailbox_replaced=",m.replaced,
        " pool_lease_skips=",m.leased," pool_query_pending=",m.pendingQueries,
        " batch_candidates_rejected=",m.retained," mailbox_taken=",m.mailboxTaken,
        " notices=",m.notices," wakes=",m.wakes," empty_wakes=",m.empty," multi_batches=",m.multiple,
        " raw_bins=",m.stamps," arrival_bins=",m.arrivals,
        " drained_extra=",m.drained," evaluated=",m.evaluated," focus_discard=",m.unfocused,
        " zero=",m.zero," duplicate=",m.duplicate," backward=",m.backward," future=",m.future," old=",m.old,
        " lead_over_1ms=",m.lead," clock_real_only=",m.untrusted," source_gap=",m.jumps,
        " copy_expired=",m.expiredCopy," copy_focus_lost=",m.lostFocus,
        " focus_reset=",m.focusReset," idle_hide=",m.idleHide," pre_focus=",m.preFocus,
        " seeds=",m.seeds," expired_real=",m.expiredReal," late_real_draw=",m.lateReal,
        " jobs=",m.jobs," completed=",m.completed," submitted_cost_samples=",m.submittedCost," worker_pre_submit_abort=",m.workerPreSubmitAbort," worker_no_result=",m.workerNoResult," early_mid_reject=",m.earlyMidReject," cached_A=",m.cached,
        " real_present=",m.real," generated_present=",m.mid," late_mid=",m.late,
        " paired_real=",m.paired," paired_real_pct=",m.real?100.*m.paired/m.real:-1.,
        " result_deadline_misses=",m.deadlineMisses," private_input_hits=",m.privateHits,
        " fence_already_ready=",m.fenceReady,
        " capture_copies=",copies.capture," input_copies=",copies.input," result_copies=",copies.result," back_copies=",copies.back,
        " logical_copy_mib_s=",copies.logicalMiBs(m.frameBytes,seconds),
        " input_copies_avoided=",m.inputAvoided," input_abort_before_copy=",m.inputAbortBeforeCopy,
        " cached_after_cancel=",m.cachedAfterCancel," cache_reuse_after_cancel=",m.cacheReuseAfterCancel," back_copies_avoided=",m.backAvoided,
        " admission_skip=",m.skipped," stale=",m.stale," replaced_real=",m.abandoned,
        " pending_seen=",m.pendingSeen," pending_kept=",m.pendingKept,
        " replace_expired=",m.replaceExpired," replace_missing_credit=",m.replaceMissing,
        " replace_mid_pending=",m.replaceMid," replace_after_mid=",m.replaceAfter," replace_real_only=",m.replaceOnly,
        " max_frame_latency=",m.latency," no_credit_mid=",m.noCreditMid," no_credit_real=",m.noCreditReal,
        " credit_probe_hit=",m.creditProbe," credit_cancel=",m.creditCanceled," mid_lost_credit=",m.midLostCredit,
        " no_credit=",m.noCredit," still_drawing=",m.drawing," pauses=",m.paused,
        " skip_replace=",m.skip[size_t(Skip::replace)]," skip_worker=",m.skip[size_t(Skip::worker)],
        " skip_credit=",m.skip[size_t(Skip::credit)]," skip_retry=",m.skip[size_t(Skip::retry)],
        " skip_cooldown=",m.skip[size_t(Skip::cooldown)]," skip_id=",m.skip[size_t(Skip::sequence)],
        " skip_source_fast=",m.skip[size_t(Skip::sourceFast)]," skip_source_slow=",m.skip[size_t(Skip::sourceSlow)],
        " skip_host_fast=",m.skip[size_t(Skip::hostFast)]," skip_host_slow=",m.skip[size_t(Skip::hostSlow)],
        " skip_budget=",m.skip[size_t(Skip::budget)]," skip_clock=",m.skip[size_t(Skip::clock)],
        " skip_pacing=",m.skip[size_t(Skip::pacing)]," pacing_delayed_jobs=",m.paceDelayed,
        " skip_present_pressure=",m.skip[size_t(Skip::presentPressure)]," worker_recovery_probes=",m.budgetProbes,
        " budget_estimate_skips=",m.estimateSkips," budget_window_skips=",m.windowSkips,
        " present_gap_ge50ms=",m.gap50," present_gap_ge100ms=",m.gap100,
        " short_present_gap_to_mid=",m.shortToMid," short_present_gap_to_real=",m.shortToReal,
        " [n/min/mean/max_ms] raw_age=",m.rawAge," raw_delta=",m.rawDelta," arrival_delta=",m.arrivalDelta,
        " [n/mean/peak_ms] drain=",m.drain," surface=",m.surface," context_enter=",m.waitContext,
        " wgc_positive_interval=",m.sourceInterval," batch_interval=",m.arrivalInterval,
        " mailbox_residence=",m.mailboxAge," mailbox_overwrite_age=",m.overwriteAge," queued_host_work=",m.overlap,
        " capture_to_publish=",m.handoff," worker_dispatch=",m.dispatch,
        " worker_request_to_completion=",m.requestCost," worker_request_budget=",m.requestBudget," input_key=",m.keyIn,
        " queue_submit=",m.queue," fence_wait=",m.fence," submit_completion_minus_gpu=",m.fenceResidual," output_key=",m.keyOut," result_host=",m.resultHost,
        " pool_query=",m.queryCall," copy_end=",m.copyCall," frame_close=",m.close," WGC_age=",m.age," capture_copy_host=",m.copy," shared_flush=",m.flush,
        " downscale_gpu=",m.down," engine_gpu=",m.engine," upscale_gpu=",m.up,
        " output_flush=",m.outputFlush," capture_flush=",m.captureFlush," worker=",m.worker," worker_submitted=",m.workerSubmitted," interpolate_gpu=",m.flow," submit_fence_host=",m.submit,
        " input_context_enter=",m.inputContext," back_context_enter=",m.backContext," back_copy_host=",m.backcopy," Present_host=",m.present," gap=",m.gap,
        " credit_wait_mid=",m.creditMid," credit_wait_real=",m.creditReal,
        " present_block=",m.presentBlock," submit_span_budget_ratio=",m.queuePressure,
        " gpu_priority_state=",gpuPriorityStateName(m.gpuPriorityState),
        " repeated_frames=",m.repeatedFrames,
        " actual_gen_ratio=",(m.real?double(m.mid)/double(m.real):0.0),
        " requested_mult=",m.requestedMultiplier," scheduled_mult=",m.effectiveMultiplier,
        " achieved_mult=",(m.real?std::to_string(1.+double(m.mid)/m.real):"NA"),
        " game_fps=NA scanout=NA gpu_busy_ms=NA cam_confirmed=NA",
        " qw_prepare=",m.prepCount," qw_synth=",m.synthCount," last_qw_pair_b=",m.pairB," pair_synth=",m.pairSynth,
        " gap_bins_lt8_12_17_34_ge34_ms=",m.gaps[0],",",m.gaps[1],",",m.gaps[2],",",m.gaps[3],",",m.gaps[4],
        " phase=",m.lastPhase," prepare_occlusion_ms=",m.motionEst," synth_reconstruct_blit_ms=",m.synthesis,
        " qw_engine=",(m.qwEngineActive?"active":m.overloadFallback?"alpha41_deadline":m.qwEngineFailed?"alpha41_init":"off"),
        " motion_reuse=",m.motionReuseHits," gen_reject=",genRejectReasonName(m.lastRejectReason),
        " camera_warp_req=",m.cameraWarpRequested," camera_warp_dispatched=",m.cameraWarpDispatched,
        " camera_warp_state=",cameraWarpStateName(m.cameraWarpState),
        " camera_warp_fallback=",cameraWarpFallbackName(m.cameraWarpFallback),
        " cam_reduce_ms=",m.camReduce," cam_warp_ms=",m.camWarp,
        " cam_warp_dispatches=",m.camWarpDispatchedCount," cam_warp_skips=",m.camWarpFallbackCount,
        " real_age=",m.realAge," mid_age=",m.midAge,
        " qw_proc=",m.qwProcW,"x",m.qwProcH," qw_scale=",m.qwProcScale,
        " qw_res_switches=",m.qwResSwitches," qw_res_reason=",m.qwResReason,
        " backend_reason=",m.backendSwitchReason,
        " backend_sw_compat=",m.backendSwitchesToCompat," backend_sw_qw=",m.backendSwitchesToQw,
        " gap_p50_ms=",m.frameIntervals.p50Ms()," gap_p95_ms=",m.frameIntervals.p95Ms()," gap_p99_ms=",m.frameIntervals.p99Ms());
}
// Interval deltas, not session averages. The HUD and interval log share the
// same definitions. These are capture/present rates, never game-engine FPS.
struct Sample {
    Cadence stamps,arrivals;
    uint64_t notices,wakes,empty,multiple,extra,evaluated,unfocused;
    double handoff,dispatch,keyIn,keyOut,queue,fence,resultHost,close,flush,creditMid,context,requestCost,requestBudget;
    WorkSize work{};
    bool reduced=false,activeHalf=false;
    double down=-1,engine=-1,up=-1,fenceResidual=-1;
    uint64_t gpuHolds=0,requestHolds=0;
    double seconds=0,validSelected=0,capture=0,accepted=0,real=0,mid=0,coverage=0;
    double gpu=-1,worker=-1,submitted=-1,copy=-1,present=-1,credit=-1,gap=-1;
    uint64_t jobs=0,late=0,replace=0,budget=0,noCredit=0,earlyReject=0,preSubmitAbort=0,noResult=0;
    uint64_t paceSkip=0,paceDelayed=0,shortToMid=0,shortToReal=0;
    uint64_t estimateSkips=0,windowSkips=0,gap50=0,gap100=0;
    uint64_t presentPressure=0,budgetProbes=0;
    uint64_t limited=0,invalid=0,busy=0,expiredCopy=0,mailbox=0,expiredReal=0,lateReal=0;
    uint64_t leased=0,pendingQueries=0,retained=0,deadlineMisses=0,privateHits=0,fenceReady=0;
    double sourceInterval=-1,arrivalInterval=-1,mailboxAge=-1,overwriteAge=-1,overlap=-1,pairedPct=-1;
    CopyCounts copies{};
    uint64_t avoided=0,reused=0;
    double logicalCopyMiBs=0;
    uint64_t admitSeed=0,admitGenerate=0,admitCadence=0,admitPressure=0,admitBudget=0,admitRefresh=0,admitStale=0;
    uint64_t preemptCapture=0,dropCutoff=0,dropLateGpu=0,dropCreditTimeout=0,dropRejected=0,dropDrawLate=0,dropRetryLimit=0,dropFocus=0,dropStop=0;
    uint64_t stallRecoveries=0,coalesced=0,bufferedWaits=0,bufferPeak=0,scaleSwitches=0;
    double admitDelay=-1,presentBlock=-1,queuePressure=-1.0,actualGenRatio=0.0;
    bool queuePressureValid=false;
    GpuPriorityState gpuPriorityState=GpuPriorityState::normal;
    uint64_t repeatedFrames=0,motionReuseHits=0,prepCount=0,synthCount=0,pairSynth=0,pairB=0;
    bool overloadFallback=false;
    std::array<uint64_t,5> gaps{};
    double motionEstMs=-1.0,synthesisMs=-1.0;
    float lastPhase=0.5f;
    unsigned requestedMultiplier=2,effectiveMultiplier=2;
    GenRejectReason lastRejectReason=GenRejectReason::none;
    bool qwEngineActive=false,qwEngineFailed=false;
    bool cameraWarpRequested=false,cameraWarpDispatched=false;
    CameraWarpState cameraWarpState=CameraWarpState::off;
    CameraWarpFallbackReason cameraWarpFallback=CameraWarpFallbackReason::disabled;
    double camReduceMs=-1.0,camWarpMs=-1.0;
    uint64_t camWarpDispatchedCount=0,camWarpFallbackCount=0;
    uint32_t qwProcW=0,qwProcH=0;
    float qwProcScale=1.0f;
    uint64_t qwResSwitches=0;
    const char* qwResReason="initial_full";
    const char* backendSwitchReason="initial_qw";
    uint64_t backendSwitchesToCompat=0,backendSwitchesToQw=0;
    double gapP50Ms=-1.0,gapP95Ms=-1.0,gapP99Ms=-1.0;
    static double mean(const Average& a,const Average& b){
        return a.n>b.n?(a.sum-b.sum)/(a.n-b.n):-1.;
    }
    Sample(const Metrics& a,const Metrics& b,Us duration){
        seconds=std::max<Us>(1,duration)/1e6;
        validSelected=(double(a.evaluated-b.evaluated)-double(a.invalid-b.invalid))/seconds;
        capture=(a.captured-b.captured)/seconds;accepted=(a.accepted-b.accepted)/seconds;
        real=(a.real-b.real)/seconds;mid=(a.mid-b.mid)/seconds;
        coverage=real>0?100*mid/real:-1;
        // Attribute a pair when its real succeeds, even across HUD windows.
        pairedPct=a.real>b.real?100.*(a.paired-b.paired)/(a.real-b.real):-1.;
        limited=a.limited-b.limited;invalid=a.invalid-b.invalid;
        busy=a.busy-b.busy;expiredCopy=a.expiredCopy-b.expiredCopy;mailbox=a.replaced-b.replaced;
        expiredReal=a.expiredReal-b.expiredReal;lateReal=a.lateReal-b.lateReal;
        leased=a.leased-b.leased;pendingQueries=a.pendingQueries-b.pendingQueries;retained=a.retained-b.retained;
        deadlineMisses=a.deadlineMisses-b.deadlineMisses;privateHits=a.privateHits-b.privateHits;
        fenceReady=a.fenceReady-b.fenceReady;overlap=mean(a.overlap,b.overlap);
        sourceInterval=mean(a.sourceInterval,b.sourceInterval);arrivalInterval=mean(a.arrivalInterval,b.arrivalInterval);
        mailboxAge=mean(a.mailboxAge,b.mailboxAge);overwriteAge=mean(a.overwriteAge,b.overwriteAge);
        stamps=difference(a.stamps,b.stamps);arrivals=difference(a.arrivals,b.arrivals);
        notices=a.notices-b.notices;wakes=a.wakes-b.wakes;empty=a.empty-b.empty;
        multiple=a.multiple-b.multiple;extra=a.drained-b.drained;
        evaluated=a.evaluated-b.evaluated;unfocused=a.unfocused-b.unfocused;
        handoff=mean(a.handoff,b.handoff);dispatch=mean(a.dispatch,b.dispatch);
        requestCost=mean(a.requestCost,b.requestCost);requestBudget=mean(a.requestBudget,b.requestBudget);
        keyIn=mean(a.keyIn,b.keyIn);keyOut=mean(a.keyOut,b.keyOut);
        queue=mean(a.queue,b.queue);fence=mean(a.fence,b.fence);resultHost=mean(a.resultHost,b.resultHost);
        close=mean(a.close,b.close);flush=mean(a.flush,b.flush);creditMid=mean(a.creditMid,b.creditMid);
        context=mean(a.waitContext,b.waitContext);
        work=a.work;reduced=a.reduced;activeHalf=a.activeHalf;
        fenceResidual=mean(a.fenceResidual,b.fenceResidual);
        down=mean(a.down,b.down);engine=mean(a.engine,b.engine);up=mean(a.up,b.up);
        gpu=mean(a.flow,b.flow);worker=mean(a.worker,b.worker);submitted=mean(a.workerSubmitted,b.workerSubmitted);copy=mean(a.copy,b.copy);
        present=mean(a.present,b.present);credit=mean(a.creditReal,b.creditReal);gap=mean(a.gap,b.gap);
        jobs=a.jobs-b.jobs;late=a.late-b.late;replace=a.abandoned-b.abandoned;
        gpuHolds=a.gpuHolds-b.gpuHolds;requestHolds=a.requestHolds-b.requestHolds;
        estimateSkips=a.estimateSkips-b.estimateSkips;windowSkips=a.windowSkips-b.windowSkips;
        gap50=a.gap50-b.gap50;gap100=a.gap100-b.gap100;
        budget=a.skip[size_t(Skip::budget)]-b.skip[size_t(Skip::budget)];
        noCredit=a.noCredit-b.noCredit;
        earlyReject=a.earlyMidReject-b.earlyMidReject;preSubmitAbort=a.workerPreSubmitAbort-b.workerPreSubmitAbort;
        noResult=a.workerNoResult-b.workerNoResult;
        paceSkip=a.skip[size_t(Skip::pacing)]-b.skip[size_t(Skip::pacing)];
        paceDelayed=a.paceDelayed-b.paceDelayed;
        presentPressure=a.skip[size_t(Skip::presentPressure)]-b.skip[size_t(Skip::presentPressure)];
        budgetProbes=a.budgetProbes-b.budgetProbes;
        shortToMid=a.shortToMid-b.shortToMid;shortToReal=a.shortToReal-b.shortToReal;
        copies={a.copyCall.n-b.copyCall.n,a.inputCopies-b.inputCopies,
                a.outputFlush.n-b.outputFlush.n,a.backcopy.n-b.backcopy.n};
        avoided=(a.inputAvoided-b.inputAvoided)+(a.backAvoided-b.backAvoided);
        reused=a.cacheReuseAfterCancel-b.cacheReuseAfterCancel;
        logicalCopyMiBs=copies.logicalMiBs(a.frameBytes,seconds);
        admitSeed=a.sync.admitSeed-b.sync.admitSeed;
        admitGenerate=a.sync.admitGenerate-b.sync.admitGenerate;
        admitCadence=a.sync.admitCadence-b.sync.admitCadence;
        admitPressure=a.sync.admitPressure-b.sync.admitPressure;
        admitBudget=a.sync.admitBudget-b.sync.admitBudget;
        admitRefresh=a.sync.admitRefresh-b.sync.admitRefresh;
        admitStale=a.sync.admitStale-b.sync.admitStale;
        preemptCapture=a.sync.preemptCaptureWaiting-b.sync.preemptCaptureWaiting;
        dropCutoff=a.sync.dropCutoff-b.sync.dropCutoff;
        dropLateGpu=a.sync.dropLateGpu-b.sync.dropLateGpu;
        dropCreditTimeout=a.sync.dropCreditTimeout-b.sync.dropCreditTimeout;
        dropRejected=a.sync.dropRejected-b.sync.dropRejected;
        dropDrawLate=a.sync.dropDrawLate-b.sync.dropDrawLate;
        dropRetryLimit=a.sync.dropRetryLimit-b.sync.dropRetryLimit;
        dropFocus=a.sync.dropFocus-b.sync.dropFocus;
        dropStop=a.sync.dropStop-b.sync.dropStop;
        stallRecoveries=a.sync.stallRecoveries-b.sync.stallRecoveries;
        coalesced=a.coalesced-b.coalesced;
        bufferedWaits=a.bufferedWaits-b.bufferedWaits;
        bufferPeak=a.bufferPeak;
        scaleSwitches=a.scaleSwitches-b.scaleSwitches;
        admitDelay=mean(a.schedulingDelay,b.schedulingDelay);
        presentBlock=mean(a.presentBlock,b.presentBlock);
        queuePressure=a.queuePressureValid?a.queuePressure:-1.0;
        queuePressureValid=a.queuePressureValid;
        gpuPriorityState=a.gpuPriorityState;
        repeatedFrames=a.repeatedFrames-b.repeatedFrames;
        motionReuseHits=a.motionReuseHits-b.motionReuseHits;
        prepCount=a.prepCount-b.prepCount;synthCount=a.synthCount-b.synthCount;
        pairSynth=a.pairSynth;pairB=a.pairB;overloadFallback=a.overloadFallback;
        for(size_t i=0;i<gaps.size();++i)gaps[i]=a.gaps[i]-b.gaps[i];
        motionEstMs=mean(a.motionEst,b.motionEst);
        synthesisMs=mean(a.synthesis,b.synthesis);
        lastPhase=a.lastPhase;
        requestedMultiplier=a.requestedMultiplier;
        effectiveMultiplier=a.effectiveMultiplier;
        lastRejectReason=a.lastRejectReason;
        qwEngineActive=a.qwEngineActive;
        qwEngineFailed=a.qwEngineFailed;
        cameraWarpRequested=a.cameraWarpRequested;
        cameraWarpDispatched=a.cameraWarpDispatched;
        cameraWarpState=a.cameraWarpState;
        cameraWarpFallback=a.cameraWarpFallback;
        camReduceMs=mean(a.camReduce,b.camReduce);
        camWarpMs=mean(a.camWarp,b.camWarp);
        camWarpDispatchedCount=a.camWarpDispatchedCount-b.camWarpDispatchedCount;
        camWarpFallbackCount=a.camWarpFallbackCount-b.camWarpFallbackCount;
        actualGenRatio=real>0?mid/real:0.0;
        qwProcW=a.qwProcW;qwProcH=a.qwProcH;qwProcScale=a.qwProcScale;
        qwResSwitches=a.qwResSwitches;qwResReason=a.qwResReason;
        backendSwitchReason=a.backendSwitchReason;
        backendSwitchesToCompat=a.backendSwitchesToCompat;
        backendSwitchesToQw=a.backendSwitchesToQw;
        gapP50Ms=a.frameIntervals.p50Ms();
        gapP95Ms=a.frameIntervals.p95Ms();
        gapP99Ms=a.frameIntervals.p99Ms();
    }
};
void intervalLog(const Sample& v,unsigned hud){
    report(std::fixed,std::setprecision(2),"interval seconds=",v.seconds,
        " notices=",v.notices," wakes=",v.wakes," empty_wakes=",v.empty," multi_batches=",v.multiple,
        " drained_extra=",v.extra," evaluated=",v.evaluated," focus_discard=",v.unfocused,
        " raw_bins=",v.stamps," arrival_bins=",v.arrivals,
        " capture_fps=",v.capture," valid_selected_fps=",v.validSelected," accepted_fps=",v.accepted," real_present_fps=",v.real,
        " generated_present_fps=",v.mid," total_present_fps=",v.real+v.mid," generated_per_real_pct=",v.coverage,
        " paired_real_pct=",v.pairedPct," game_fps=unknown scanout=unknown",
        " wgc_positive_interval_ms=",v.sourceInterval," batch_interval_ms=",v.arrivalInterval,
        " batch_candidates_rejected=",v.retained," limited=",v.limited," invalid_stamp=",v.invalid,
        " pool_lease_skips=",v.leased," pool_query_pending=",v.pendingQueries," pool_busy=",v.busy,
        " copy_expired=",v.expiredCopy," mailbox_replaced=",v.mailbox," mailbox_residence_ms=",v.mailboxAge,
        " mailbox_overwrite_age_ms=",v.overwriteAge," expired_real=",v.expiredReal," late_real_draw=",v.lateReal,
        " fg_path=",v.work.w?(v.reduced?(v.activeHalf?"half":"balanced"):"native"):"off"," work=",v.work.w,"x",v.work.h,
        " down_ms=",v.down," engine_ms=",v.engine," up_ms=",v.up,
        " gpu_ms=",v.gpu," worker_ms=",v.worker," worker_submitted_ms=",v.submitted," capture_copy_ms=",v.copy," present_ms=",v.present,
        " capture_to_publish_ms=",v.handoff," frame_close_ms=",v.close," capture_context_ms=",v.context,
        " worker_dispatch_ms=",v.dispatch," worker_request_ms=",v.requestCost," worker_budget_ms=",v.requestBudget,
        " input_key_ms=",v.keyIn," shared_flush_ms=",v.flush,
        " queue_submit_ms=",v.queue," fence_wait_ms=",v.fence," submit_completion_minus_gpu_ms=",v.fenceResidual," output_key_ms=",v.keyOut,
        " queued_host_work_ms=",v.overlap," fence_already_ready=",v.fenceReady," private_input_hits=",v.privateHits,
        " result_deadline_misses=",v.deadlineMisses,
        " result_host_ms=",v.resultHost," mid_credit_ms=",v.creditMid,
        " real_credit_ms=",v.credit," present_gap_ms=",v.gap," jobs=",v.jobs," late=",v.late,
        " replaced_real=",v.replace," budget_skip=",v.budget," no_credit=",v.noCredit,
        " early_mid_reject=",v.earlyReject," pre_submit_abort=",v.preSubmitAbort," worker_no_result=",v.noResult,
        " skip_pacing=",v.paceSkip," pacing_delayed_jobs=",v.paceDelayed,
        " skip_present_pressure=",v.presentPressure," worker_recovery_probes=",v.budgetProbes,
        " budget_estimate_skips=",v.estimateSkips," budget_window_skips=",v.windowSkips,
        " present_gap_ge50ms=",v.gap50," present_gap_ge100ms=",v.gap100,
        " gpu_overload_skips=",v.gpuHolds," request_overload_skips=",v.requestHolds,
        " short_present_gap_to_mid=",v.shortToMid," short_present_gap_to_real=",v.shortToReal,
        " capture_copies=",v.copies.capture," input_copies=",v.copies.input," result_copies=",v.copies.result," back_copies=",v.copies.back,
        " admit_seed=",v.admitSeed," admit_generate=",v.admitGenerate," admit_cadence=",v.admitCadence,
        " admit_pressure=",v.admitPressure," admit_budget=",v.admitBudget," admit_refresh=",v.admitRefresh,
        " admit_stale=",v.admitStale," preempt_capture=",v.preemptCapture,
        " drop_cutoff=",v.dropCutoff," drop_late_gpu=",v.dropLateGpu," drop_credit_timeout=",v.dropCreditTimeout,
        " drop_rejected=",v.dropRejected," drop_draw_late=",v.dropDrawLate," drop_retry_limit=",v.dropRetryLimit,
        " drop_focus=",v.dropFocus," drop_stop=",v.dropStop," stall_recoveries=",v.stallRecoveries,
        " buffer_coalesced=",v.coalesced," buffered_waits=",v.bufferedWaits," buffer_peak=",v.bufferPeak,
        " scale_switches=",v.scaleSwitches," admit_delay_ms=",v.admitDelay,
        " present_block_ms=",v.presentBlock," submit_span_budget_ratio=",v.queuePressure,
        " gpu_priority_state=",gpuPriorityStateName(v.gpuPriorityState),
        " requested_mult=",v.requestedMultiplier," scheduled_mult=",v.effectiveMultiplier,
        " achieved_mult=",(v.real?std::to_string(1.+double(v.mid)/v.real):"NA"),
        " game_fps=NA scanout=NA gpu_busy_ms=NA cam_confirmed=NA",
        " qw_prepare=",v.prepCount," qw_synth=",v.synthCount," last_qw_pair_b=",v.pairB," pair_synth=",v.pairSynth,
        " gap_bins_lt8_12_17_34_ge34_ms=",v.gaps[0],",",v.gaps[1],",",v.gaps[2],",",v.gaps[3],",",v.gaps[4],
        " phase=",v.lastPhase," prepare_occlusion_ms=",v.motionEstMs," synth_reconstruct_blit_ms=",v.synthesisMs,
        " qw_engine=",(v.qwEngineActive?"active":v.overloadFallback?"alpha41_deadline":v.qwEngineFailed?"alpha41_init":"off"),
        " motion_reuse=",v.motionReuseHits," gen_reject=",genRejectReasonName(v.lastRejectReason),
        " camera_warp_req=",v.cameraWarpRequested," camera_warp_dispatched=",v.cameraWarpDispatched,
        " camera_warp_state=",cameraWarpStateName(v.cameraWarpState),
        " camera_warp_fallback=",cameraWarpFallbackName(v.cameraWarpFallback),
        " cam_reduce_ms=",v.camReduceMs," cam_warp_ms=",v.camWarpMs,
        " cam_warp_dispatches=",v.camWarpDispatchedCount," cam_warp_skips=",v.camWarpFallbackCount,
        " actual_gen_ratio=",v.actualGenRatio," repeated_frames=",v.repeatedFrames,
        " qw_proc=",v.qwProcW,"x",v.qwProcH," qw_scale=",v.qwProcScale,
        " qw_res_switches=",v.qwResSwitches," qw_res_reason=",v.qwResReason,
        " backend_reason=",v.backendSwitchReason,
        " backend_sw_compat=",v.backendSwitchesToCompat," backend_sw_qw=",v.backendSwitchesToQw,
        " gap_p50_ms=",v.gapP50Ms," gap_p95_ms=",v.gapP95Ms," gap_p99_ms=",v.gapP99Ms,
        " logical_copy_mib_s=",v.logicalCopyMiBs," stale_copies_avoided=",v.avoided," canceled_input_reused=",v.reused," hud=",hud);
}
unsigned refresh(HMONITOR monitor){
    MONITORINFOEXW m{};m.cbSize=sizeof(m);
    DEVMODEW d{};d.dmSize=sizeof(d);
    if(!GetMonitorInfoW(monitor,&m)||!EnumDisplaySettingsW(m.szDevice,ENUM_CURRENT_SETTINGS,&d)||
       d.dmDisplayFrequency<20||d.dmDisplayFrequency>1000)return 0;
    return d.dmDisplayFrequency;
}
com_ptr<IDXGIFactory2> dxFactory(){
    com_ptr<IDXGIFactory2> f;
    hr(CreateDXGIFactory1(__uuidof(IDXGIFactory2),f.put_void()),"DXGI factory");
    return f;
}
struct Graphics {
    unsigned w=0,h=0;
    com_ptr<IDXGIFactory2> factory;
    com_ptr<ID3D11Device> dev;
    com_ptr<ID3D11DeviceContext> ctx;
    void open(const Config& c){
        factory=dxFactory();
        com_ptr<IDXGIAdapter1> adapter;
        for(UINT i=0;;++i){
            com_ptr<IDXGIAdapter1> a;
            HRESULT r=factory->EnumAdapters1(i,a.put());
            if(r==DXGI_ERROR_NOT_FOUND)break;
            hr(r,"Enumerate DXGI");
            DXGI_ADAPTER_DESC1 d{};hr(a->GetDesc1(&d),"Adapter");
            if(compatibleLuid(!(d.Flags&DXGI_ADAPTER_FLAG_SOFTWARE),&d.AdapterLuid,&c.luid)){adapter=a;break;}
        }
        require(bool(adapter),"Selected hardware adapter changed. Refresh the list");
        D3D_FEATURE_LEVEL level{};
        hr(D3D11CreateDevice(adapter.get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,
           nullptr,0,D3D11_SDK_VERSION,dev.put(),&level,ctx.put()),"D3D11CreateDevice");
        require(level>=D3D_FEATURE_LEVEL_11_0,"D3D feature level 11 required");
        auto mt=ctx.as<ID3D11Multithread>();
        mt->SetMultithreadProtected(TRUE);
        require(mt->GetMultithreadProtected(),"Shared context protection unavailable");
    }
    com_ptr<ID3D11Texture2D> texture(){
        D3D11_TEXTURE2D_DESC d{};
        d.Width=w;d.Height=h;d.ArraySize=d.MipLevels=d.SampleDesc.Count=1;
        d.Format=DXGI_FORMAT_B8G8R8A8_UNORM;d.Usage=D3D11_USAGE_DEFAULT;
        com_ptr<ID3D11Texture2D> t;
        hr(dev->CreateTexture2D(&d,nullptr,t.put()),"Create frame");
        return t;
    }
    void validateSurface(ID3D11Texture2D* src){
        D3D11_TEXTURE2D_DESC d{};src->GetDesc(&d);
        require(d.Width>=w&&d.Height>=h&&d.Format==DXGI_FORMAT_B8G8R8A8_UNORM&&
                d.SampleDesc.Count==1&&d.ArraySize==1,"Unexpected WGC texture");
    }
    void copy(ID3D11Texture2D* dst,ID3D11Texture2D* src){
        D3D11_BOX box{0,0,0,w,h,1};
        ctx->CopySubresourceRegion(dst,0,0,0,0,src,0,&box);
    }
};

struct CopyTiming {
    Us enter=0,query=0,copy=0;
    bool expired=false;
    unsigned leased=0,pending=0;
};
// Explicitly enter the same runtime lock used by the protected immediate
// context. No session lock, WGC Close, allocation or GPU wait inside it.
struct ContextGuard {
    ID3D11Multithread* mt;
    Us entered;
    ContextGuard(ID3D11Multithread* m,CopyTiming& cost):mt(m){
        Us t=nowUs();mt->Enter();entered=nowUs();cost.enter+=entered-t;
    }
    ~ContextGuard(){mt->Leave();}
};
struct CapturePool {
    struct Storage {
        std::weak_ptr<ImageSlot> lease;
        com_ptr<ID3D11Texture2D> tex;
        com_ptr<ID3D11Query> copied;
        bool pending=false;
    };
    std::array<Storage,6> slots;
    size_t cursor=0;
    Graphics& g;
    com_ptr<ID3D11Multithread> mt;
    explicit CapturePool(Graphics& gfx):g(gfx),mt(g.ctx.as<ID3D11Multithread>()){
        for(auto& p:slots){
            p.tex=g.texture();
            D3D11_QUERY_DESC q{D3D11_QUERY_EVENT,0};
            hr(g.dev->CreateQuery(&q,p.copied.put()),"Copy completion");
        }
    }
    Real publish(ID3D11Texture2D* src,Frame frame,CopyTiming& cost,Us expiry){
        // Visit the oldest candidate first. A completed query alone never
        // permits overwriting a texture still leased by either consumer.
        for(size_t i=0;i<slots.size();++i){
            size_t index=(cursor+i)%slots.size();
            auto& slot=slots[index];
            if(!slot.lease.expired()){++cost.leased;continue;}
            if(slot.pending){
                ContextGuard guard(mt.get(),cost);
                HRESULT r=g.ctx->GetData(slot.copied.get(),nullptr,0,D3D11_ASYNC_GETDATA_DONOTFLUSH);
                cost.query+=nowUs()-guard.entered;
                if(r==S_FALSE){++cost.pending;continue;}
                hr(r,"Capture completion");
                slot.pending=false;
            }
            {
                ContextGuard guard(mt.get(),cost);
                if(guard.entered>=expiry){cost.expired=true;return {};}
                g.copy(slot.tex.get(),src);
                g.ctx->End(slot.copied.get());
                cost.copy=nowUs()-guard.entered;
            }
            slot.pending=true;
            auto lease=std::make_shared<ImageSlot>(ImageSlot{slot.tex,frame});
            slot.lease=lease;
            cursor=(index+1)%slots.size();
            return lease;
        }
        return {};
    }
};
struct CaptureSession {
    capture::Direct3D11CaptureFramePool pool{nullptr};
    capture::GraphicsCaptureSession session{nullptr};
    ~CaptureSession(){
        try{if(session)session.Close();}catch(...){}
        try{if(pool)pool.Close();}catch(...){}
    }
};
// Build with SDK 26100. Query the optional WinRT interface at runtime.
struct IntervalProbe {
    capture::IGraphicsCaptureSession5 api{nullptr};
    std::string before="NA",after="NA",status="unsupported";
    Us target=0;
    HRESULT error=S_OK;
    CaptureInterval cadence;
    void configure(const capture::GraphicsCaptureSession& session,const Config& cfg,unsigned hz){
        target=requestedTicks(cfg.cap);
        api=session.try_as<capture::IGraphicsCaptureSession5>();
        if(!api)return;
        try{
            status="read_failed";
            auto value=api.MinUpdateInterval().count();
            before=std::to_string(value);
            if(cfg.pipeline29&&cfg.paced)target=cadence.start(cfg.cap,hz,value,true);
            if(cfg.stability41&&cfg.paced&&cadence.enabled&&hz){
                target=std::min<Us>(target,std::max<Us>(10000,(period(hz)-250)*10));
                cadence.current=cadence.ceiling=target;
            }
            if(cfg.pipeline29&&cfg.paced&&!cadence.enabled){
                status=value<0?"invalid":"already_short_enough";
            }else if(changeInterval(cfg.paced,value,target)){
                status="set_failed";
                api.MinUpdateInterval(winrt::Windows::Foundation::TimeSpan{target});
                status="requested";
            }else status=!cfg.paced?"system":value<0?"invalid":"already_short_enough";
        }catch(const winrt::hresult_error& e){error=e.code();cadence.enabled=false;}
    }
    void adapt(Session& s,Us stamp,Us now){
        auto ticks=cadence.observe(stamp,now);
        if(!ticks)return;
        try{
            api.MinUpdateInterval(winrt::Windows::Foundation::TimeSpan{*ticks});
            s.count([](Metrics& m){++m.intervalChanges;});
        }catch(const winrt::hresult_error& e){
            // Some systems support configuration only before StartCapture.
            cadence.enabled=false;
            s.count([](Metrics& m){++m.intervalErrors;});
            report("wgc_adjust_disabled_hr=",int32_t(e.code()));
        }
    }
    void readback(bool paced){
        HRESULT read=S_OK;
        if(api){
            try{after=std::to_string(api.MinUpdateInterval().count());}
            catch(const winrt::hresult_error& e){read=e.code();}
        }
        report("wgc_interval supported=",bool(api)," opt_in=",paced," status=",status,
            " target_100ns=",target," before_100ns=",before," after_start_100ns=",after,
            " config_hr=",int32_t(error)," readback_hr=",api?std::to_string(int32_t(read)):"NA");
    }
};
struct Notices : Event {std::atomic<uint64_t> count{0};};
void captureLoop(Session& s,Graphics& g,capture::GraphicsCaptureItem item){
    CapturePool owned(g);
    auto dx=g.dev.as<IDXGIDevice>();
    com_ptr<IInspectable> inspectable;
    hr(CreateDirect3D11DeviceFromDXGIDevice(dx.get(),inspectable.put()),"WinRT D3D11");
    auto device=inspectable.as<directx::Direct3D11::IDirect3DDevice>();
    CaptureSession cap;
    cap.pool=capture::Direct3D11CaptureFramePool::CreateFreeThreaded(device,
        directx::DirectXPixelFormat::B8G8R8A8UIntNormalized,3,{int(g.w),int(g.h)});
    auto arrived=std::make_shared<Notices>();
    auto closed=std::make_shared<Event>(true);
    // No callback touches session memory or the D3D context.
    auto onFrame=cap.pool.FrameArrived(winrt::auto_revoke,[arrived](auto const&,auto const&){++arrived->count;arrived->set();});
    auto onClose=item.Closed(winrt::auto_revoke,[closed](auto const&,auto const&){closed->set();});
    cap.session=cap.pool.CreateCaptureSession(item);
    // Keep the WGC default capture border. No borderless-access request.
    IntervalProbe interval;
    interval.configure(cap.session,s.cfg,s.snapshot().hz);
    cap.session.StartCapture();
    interval.readback(s.cfg.paced);
    HANDLE waits[]={s.stop.h.get(),closed->h.get(),arrived->h.get()};
    Source source(s.cfg.cap,true,s.cfg.pipeline29);
    ProfileMeter profile;
    if(s.cfg.stability41){source.stability41=true;source.displayPeriod=period(s.snapshot().hz?s.snapshot().hz:120);}
    source.paced31=s.cfg.pipeline29&&s.cfg.paced;
    source.uncapped=s.cfg.mode==Mode::realDiagnostic;
    if(s.cfg.priority40&&!s.cfg.explicitCap&&s.cfg.mode!=Mode::realDiagnostic){
        const unsigned displayHz=s.snapshot().hz;
        source.capInterval=period(displayHz?displayHz:120);
    }
    Us lastKick=0,priorRaw=0,priorArrival=0,priorClose=0,priorWork=0;
    Us priorDequeued=0;
    unsigned queued=0;
    bool hadFocus=false;
    auto lostFocus=[&]{
        if(hadFocus&&s.cfg.pipeline29){++s.focusEpoch;s.wake.set();}
        hadFocus=false;interval.cadence.gap();
    };
    auto kick=[&]{
        auto t=nowUs();g.ctx->Flush();lastKick=nowUs();
        s.count([&](Metrics& m){m.captureFlush.add((lastKick-t)/1e3);});
    };
    while(s.running()){
        Us waitStart=nowUs();
        DWORD r=WaitForMultipleObjects(3,waits,FALSE,500);
        if(r==WAIT_TIMEOUT)continue;
        if(r==WAIT_OBJECT_0)break;
        require(r==WAIT_OBJECT_0+2,"Capture ended or source closed");
        Us drainStart=nowUs();
        capture::Direct3D11CaptureFrame f{nullptr};
        unsigned drained=0,retained=0;
        Us selectedStamp=0;Id rawId=0;
        Average intervals;
        for(unsigned i=0;i<3;++i){
            auto next=cap.pool.TryGetNextFrame();
            if(!next)break;
            ++drained;
            auto nextSize=next.ContentSize();
            require(nextSize.Width==int(g.w)&&nextSize.Height==int(g.h),"Source resized. Restart capture");
            Us candidate=wgcUs(next.SystemRelativeTime().count());
            if(priorDequeued>0&&candidate>priorDequeued)intervals.add((candidate-priorDequeued)/1e3);
            priorDequeued=candidate;
            const bool retain=f&&s.cfg.dynamic28&&!preferCapture(source,selectedStamp,candidate,nowUs());
            if(s.cfg.priority40){
                std::lock_guard guard(s.mutex);
                auto at=nowUs();
                auto key=s.audit.begin(candidate,at);
                if(retain)s.audit.finish(key,Outcome::batch,at);
                else{s.audit.finish(rawId,Outcome::batch,at);rawId=key;}
            }
            if(retain){
                next.Close();++retained;continue;
            }
            if(f)f.Close();
            f=std::move(next);selectedStamp=candidate;
        }
        auto notices=arrived->count.load();
        if(!f){
            s.count([&](Metrics& m){m.notices=notices;++m.wakes;++m.empty;});
            // Preserve the last nonempty producer iteration for attribution.
            continue;
        }
        Us drainedAt=nowUs();
        bool active=focused(s.cfg.target);
        Us stamp=active?selectedStamp:0;
        Us now=nowUs();
        CaptureEvidence evidence{stamp>0&&priorRaw?stamp-priorRaw:0,
            active&&priorArrival?now-priorArrival:0,drainStart-waitStart,priorClose,priorWork,
            drainedAt-drainStart,drained,false,source.interrupted};
        auto decision=active?source.accept(stamp,now):Source::Take::invalid;
        evidence.jumped=active&&source.jumped;
        s.count([&](Metrics& m){
            m.notices=notices;++m.wakes;m.multiple+=drained>1;
            m.captured+=drained;m.drained+=drained-1;m.drain.add((drainedAt-drainStart)/1e3);
            m.retained+=retained;
            m.sourceInterval.n+=intervals.n;m.sourceInterval.sum+=intervals.sum;
            m.sourceInterval.peak=std::max(m.sourceInterval.peak,intervals.peak);
            if(!active){s.audit.finish(rawId,Outcome::inactive,now);++m.unfocused;return;}
            if(decision!=Source::Take::frame)s.audit.finish(rawId,
                decision==Source::Take::limited?Outcome::limited:Outcome::invalid,now);
            ++m.evaluated;
            if(stamp>0){
                m.rawAge.add(now-stamp);
                if(priorRaw){m.rawDelta.add(stamp-priorRaw);m.stamps.add(stamp-priorRaw);}
            }
            if(priorArrival){
                m.arrivalDelta.add(now-priorArrival);m.arrivals.add(now-priorArrival);
                m.arrivalInterval.add((now-priorArrival)/1e3);
            }
            m.jumps+=source.jumped;
            if(decision==Source::Take::limited)++m.limited;
            if(decision==Source::Take::invalid)++m.invalid;
            using R=Source::Reject;
            switch(source.reason){
                case R::duplicate:++m.duplicate;break;
                case R::zero:++m.zero;break;
                case R::backward:++m.backward;break;
                case R::future:++m.future;break;
                case R::old:++m.old;break;
                default:break;
            }
        });
        priorRaw=stamp>0?stamp:0;priorArrival=active?now:0;
        if(s.cfg.stability41&&s.cfg.mode==Mode::realDiagnostic){
            if(!active){profile.reset();}
            else if(decision!=Source::Take::invalid){
                auto recommended=profile.observe(stamp,s.snapshot().hz);
                s.count([&](Metrics& m){m.recommendedCap=recommended;});
            }
        }
        if(!active){source.gap();priorDequeued=0;lostFocus();}
        else hadFocus=true;
        if(decision!=Source::Take::frame){
            Us closeStart=nowUs();f.Close();Us end=nowUs();
            priorClose=end-closeStart;priorWork=end-drainStart;
            if(decision==Source::Take::limited)interval.adapt(s,stamp,end);
            else interval.cadence.gap();
            continue;
        }
        Us surfaceStart=nowUs();
        auto access=f.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
        com_ptr<ID3D11Texture2D> tex;
        hr(access->GetInterface(__uuidof(ID3D11Texture2D),tex.put_void()),"Capture surface");
        g.validateSurface(tex.get());
        Us surfaceEnd=nowUs(),expiry=stamp+maxAge(source.interval);
        CopyTiming timing;
        auto held=owned.publish(tex.get(),{source.serial,stamp,now,source.trusted,evidence,rawId},timing,expiry);
        // The private lease and its query are already ordered on the
        // same protected context. Keep WGC refs here until Close returns.
        Us closing=0;
        finishCopy([&]{
            if(!held){
                source.gap();
                if(rawId)s.count([&](Metrics&){s.audit.finish(rawId,timing.expired?Outcome::copyExpired:Outcome::pool,nowUs(),source.serial);});
                return;
            }
            bool focusLost=!focused(s.cfg.target);
            if(focusLost)lostFocus();
            {
                std::lock_guard guard(s.mutex);
                auto& m=s.totals;
                Us offer=nowUs();
                if(focusLost||offer>=expiry||!s.running()){
                    source.gap();
                    s.audit.finish(rawId,focusLost?Outcome::focus:offer>=expiry?Outcome::copyExpired:Outcome::stopped,offer,source.serial);
                    if(focusLost)++m.lostFocus;else if(offer>=expiry)++m.expiredCopy;
                    return;
                }
                ++m.accepted;m.age.add((now-stamp)/1e3);m.handoff.add((offer-now)/1e3);
                m.lead+=stamp>now+1000;m.untrusted+=!source.trusted;
                auto displaced=s.buffer.push(held,offer);
                if(displaced.lease){
                    s.audit.finish(displaced.lease->frame.rawId,Outcome::displaced,offer,displaced.lease->frame.id);
                    ++m.replaced;m.overwriteAge.add((offer-displaced.at)/1e3);}
                m.bufferPeak=std::max<uint64_t>(m.bufferPeak,s.buffer.count);
                s.mailboxFull.store(true,std::memory_order_release);
            }
            s.wake.set();
        },[&]{
            closing=nowUs();
            tex=nullptr;access=nullptr;f.Close();
        });
        Us copied=nowUs();
        priorClose=copied-closing;
        s.count([&](Metrics& m){
            m.surface.add((surfaceEnd-surfaceStart)/1e3);
            m.leased+=timing.leased;m.pendingQueries+=timing.pending;
            m.waitContext.add(timing.enter/1e3);m.queryCall.add(timing.query/1e3);
            if(held)m.copyCall.add(timing.copy/1e3);
            else if(timing.expired)++m.expiredCopy;
            else ++m.busy;
            m.close.add((copied-closing)/1e3);
            m.copy.add((copied-now)/1e3);
        });
        if(!held){
            if(!timing.expired&&timing.pending&&copied-lastKick>50000)kick();
        }else if(s.cfg.mode==Mode::captureOnly && ++queued==4){kick();queued=0;}
        if(hadFocus&&source.trusted&&!evidence.jumped&&!evidence.interrupted)
            interval.adapt(s,stamp,copied);
        else interval.cadence.gap();
        priorWork=nowUs()-drainStart;
    }
}
#include "interop.inl"
#include "output.inl"
