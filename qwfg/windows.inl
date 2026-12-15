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
// Stop is one-way. Preserve the manual-reset wait handle, but avoid a kernel
// poll for every freshness check (including inside context / mailbox locks).
struct StopEvent : Event {
    std::atomic<bool> requested{false};
    StopEvent():Event(true){}
    void set(){requested.store(true);Event::set();}
};
enum class Mode {x2,preview,real,captureOnly};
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
    bool reduced=false,paced=false,trace=false,stable=false,fastBudget=false,guardedCadence=false,balancedCadence=false,stutterRecovery=false;
    bool buffered=false,loadRecovery=false;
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
    Average handoff,dispatch,keyIn,keyOut,queue,fence,resultHost,requestCost,requestBudget;
    uint64_t drained=0,evaluated=0,unfocused=0,focusReset=0,idleHide=0,preFocus=0;
    uint64_t duplicate=0,backward=0,zero=0,future=0,old=0,lead=0,untrusted=0,jumps=0;
    uint64_t expiredCopy=0,lostFocus=0,seeds=0,expiredReal=0;
    std::array<uint64_t,size_t(Skip::count)> skip{};
    Range rawAge,rawDelta,arrivalDelta;
    Average drain,surface,waitContext,queryCall,copyCall,close;
    Average callbackDelay,release,closeOnly,discardClose,skippedClose,producerWork;
    uint64_t merged=0,fullBatch=0,producerBusy=0,lateNotice=0,unclear=0;
    uint64_t captured=0,accepted=0,limited=0,invalid=0,busy=0,replaced=0;
    uint64_t jobs=0,completed=0,real=0,mid=0,late=0,skipped=0,stale=0,abandoned=0,submittedCost=0;
    uint64_t noCredit=0,drawing=0,cached=0,paused=0;
    uint64_t workerPreSubmitAbort=0,workerNoResult=0,earlyMidReject=0;
    uint64_t paceDelayed=0,shortToMid=0,shortToReal=0;
    uint64_t budgetProbes=0;
    uint64_t frameBytes=0,inputCopies=0,inputAvoided=0,inputAbortBeforeCopy=0;
    uint64_t cachedAfterCancel=0,cacheReuseAfterCancel=0,backAvoided=0;
    uint64_t noCreditMid=0,noCreditReal=0,creditProbe=0,creditCanceled=0,midLostCredit=0;
    uint64_t pendingSeen=0,pendingKept=0,replaceExpired=0,replaceMissing=0;
    uint64_t replaceMid=0,replaceAfter=0,replaceOnly=0;
    unsigned latency=0;
    WorkSize work{};
    bool reduced=false;
    uint64_t downscales=0,upscales=0;
    Average down,engine,up;
    Average creditMid,creditReal,inputContext,backContext;
    Average age,copy,flush,outputFlush,captureFlush,worker,workerSubmitted,flow,submit,backcopy,present,gap,realAge,midAge;
    Us last=0;
    unsigned hz=0;
};
struct ImageSlot {
    com_ptr<ID3D11Texture2D> tex;
    Frame frame; // immutable for this lease
};
using Real=std::shared_ptr<ImageSlot>;
struct Session {
    Config cfg;
    StopEvent stop;
    Event wake;
    std::atomic<bool> done=false,quarantined=false;
    std::atomic<unsigned> hud{0};
    bool traceWritten=false,filesOK=true;
    bool hudPlain=false; // immutable after hotkey registration, before worker start
    std::mutex mutex;
    Metrics totals;
    Real newest;
    std::wstring status=L"Preparing capture";
    std::string error;
    explicit Session(Config c):cfg(std::move(c)){}
    bool running()const{return !stop.requested.load();}
    void fail(std::string e){
        {std::lock_guard g(mutex);if(error.empty())error=std::move(e);}
        stop.set();
    }
    void state(const wchar_t* message){std::lock_guard g(mutex);status=message;}
    template<class F> void count(F f){std::lock_guard g(mutex);f(totals);}
    Metrics snapshot(){std::lock_guard g(mutex);return totals;}
    Real take(){std::lock_guard g(mutex);return std::exchange(newest,{});}
    bool newer(){std::lock_guard g(mutex);return bool(newest);}
    template<class F> void protect(F fn){
        try{Apartment apt;fn();}
        catch(const winrt::hresult_error& e){fail("Windows capture error "+std::to_string(int32_t(e.code())));}
        catch(const std::exception& e){fail(e.what());}
        catch(...){fail("Unexpected session failure");}
    }
};
void summary(Session& s,Us start,const char* label){
    auto m=s.snapshot();
    CopyCounts copies{m.copyCall.n,m.inputCopies,m.outputFlush.n,m.backcopy.n};
    double seconds=(nowUs()-start)/1e6;
    report(std::fixed,std::setprecision(3),"capture_summary wgc_buffers=",wgcBuffers(s.cfg.buffered),
        " merged_notices=",m.merged," full_batches=",m.fullBatch,
        " span_producer_busy=",m.producerBusy," span_late_notice=",m.lateNotice," span_unclear=",m.unclear,
        " [n/mean/peak_ms] callback_to_dequeue=",m.callbackDelay," producer_work=",m.producerWork,
        " surface_release=",m.release," close_only=",m.closeOnly,
        " discard_close=",m.discardClose," skipped_close=",m.skippedClose);
    report(std::fixed,std::setprecision(3),label," seconds=",seconds,
        " fg_path=",m.work.w?(m.reduced?"half":"native"):"off"," work=",m.work.w,"x",m.work.h,
        " downscales=",m.downscales," upscales=",m.upscales,
        " hz=",m.hz," WGC=",m.captured," accepted=",m.accepted," limited=",m.limited,
        " invalid_stamp=",m.invalid," pool_busy=",m.busy," mailbox_replaced=",m.replaced,
        " notices=",m.notices," wakes=",m.wakes," empty_wakes=",m.empty," multi_batches=",m.multiple,
        " raw_bins=",m.stamps," arrival_bins=",m.arrivals,
        " drained_extra=",m.drained," evaluated=",m.evaluated," focus_discard=",m.unfocused,
        " zero=",m.zero," duplicate=",m.duplicate," backward=",m.backward," future=",m.future," old=",m.old,
        " lead_over_1ms=",m.lead," clock_real_only=",m.untrusted," source_gap=",m.jumps,
        " copy_expired=",m.expiredCopy," copy_focus_lost=",m.lostFocus,
        " focus_reset=",m.focusReset," idle_hide=",m.idleHide," pre_focus=",m.preFocus,
        " seeds=",m.seeds," expired_real=",m.expiredReal,
        " jobs=",m.jobs," completed=",m.completed," submitted_cost_samples=",m.submittedCost," worker_pre_submit_abort=",m.workerPreSubmitAbort," worker_no_result=",m.workerNoResult," early_mid_reject=",m.earlyMidReject," cached_A=",m.cached,
        " real_present=",m.real," generated_present=",m.mid," late_mid=",m.late,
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
        " short_present_gap_to_mid=",m.shortToMid," short_present_gap_to_real=",m.shortToReal,
        " [n/min/mean/max_ms] raw_age=",m.rawAge," raw_delta=",m.rawDelta," arrival_delta=",m.arrivalDelta,
        " [n/mean/peak_ms] drain=",m.drain," surface=",m.surface," context_enter=",m.waitContext,
        " capture_to_publish=",m.handoff," worker_dispatch=",m.dispatch,
        " worker_request_to_completion=",m.requestCost," worker_request_budget=",m.requestBudget," input_key=",m.keyIn,
        " queue_submit=",m.queue," fence_wait=",m.fence," output_key=",m.keyOut," result_host=",m.resultHost,
        " pool_query=",m.queryCall," copy_end=",m.copyCall," frame_close=",m.close," WGC_age=",m.age," capture_copy_host=",m.copy," shared_flush=",m.flush,
        " downscale_gpu=",m.down," engine_gpu=",m.engine," upscale_gpu=",m.up,
        " output_flush=",m.outputFlush," capture_flush=",m.captureFlush," worker=",m.worker," worker_submitted=",m.workerSubmitted," interpolate_gpu=",m.flow," submit_fence_host=",m.submit,
        " input_context_enter=",m.inputContext," back_context_enter=",m.backContext," back_copy_host=",m.backcopy," Present_host=",m.present," gap=",m.gap,
        " credit_wait_mid=",m.creditMid," credit_wait_real=",m.creditReal,
        " real_age=",m.realAge," mid_age=",m.midAge);
}
// Interval deltas, not session averages. The HUD and interval log share the
// same definitions. These are capture/present rates, never game-engine FPS.
struct Sample {
    Cadence stamps,arrivals;
    uint64_t notices,wakes,empty,multiple,extra,evaluated,unfocused;
    uint64_t merged,fullBatch,producerBusy,lateNotice,unclear;
    double callbackDelay,release,closeOnly,discardClose,skippedClose,producerWork;
    double handoff,dispatch,keyIn,keyOut,queue,fence,resultHost,close,flush,creditMid,context,requestCost,requestBudget;
    WorkSize work{};
    bool reduced=false;
    double down=-1,engine=-1,up=-1;
    double seconds=0,capture=0,accepted=0,real=0,mid=0,coverage=0;
    double gpu=-1,worker=-1,submitted=-1,copy=-1,present=-1,credit=-1,gap=-1;
    uint64_t jobs=0,late=0,replace=0,budget=0,noCredit=0,earlyReject=0,preSubmitAbort=0,noResult=0;
    uint64_t paceSkip=0,paceDelayed=0,shortToMid=0,shortToReal=0;
    uint64_t presentPressure=0,budgetProbes=0;
    CopyCounts copies{};
    uint64_t avoided=0,reused=0;
    double logicalCopyMiBs=0;
    static double mean(const Average& a,const Average& b){
        return a.n>b.n?(a.sum-b.sum)/(a.n-b.n):-1.;
    }
    Sample(const Metrics& a,const Metrics& b,Us duration){
        seconds=std::max<Us>(1,duration)/1e6;
        capture=(a.captured-b.captured)/seconds;accepted=(a.accepted-b.accepted)/seconds;
        real=(a.real-b.real)/seconds;mid=(a.mid-b.mid)/seconds;
        coverage=real>0?100*mid/real:-1;
        stamps=difference(a.stamps,b.stamps);arrivals=difference(a.arrivals,b.arrivals);
        notices=a.notices-b.notices;wakes=a.wakes-b.wakes;empty=a.empty-b.empty;
        merged=a.merged-b.merged;fullBatch=a.fullBatch-b.fullBatch;
        producerBusy=a.producerBusy-b.producerBusy;lateNotice=a.lateNotice-b.lateNotice;unclear=a.unclear-b.unclear;
        callbackDelay=mean(a.callbackDelay,b.callbackDelay);producerWork=mean(a.producerWork,b.producerWork);
        release=mean(a.release,b.release);closeOnly=mean(a.closeOnly,b.closeOnly);
        discardClose=mean(a.discardClose,b.discardClose);skippedClose=mean(a.skippedClose,b.skippedClose);
        multiple=a.multiple-b.multiple;extra=a.drained-b.drained;
        evaluated=a.evaluated-b.evaluated;unfocused=a.unfocused-b.unfocused;
        handoff=mean(a.handoff,b.handoff);dispatch=mean(a.dispatch,b.dispatch);
        requestCost=mean(a.requestCost,b.requestCost);requestBudget=mean(a.requestBudget,b.requestBudget);
        keyIn=mean(a.keyIn,b.keyIn);keyOut=mean(a.keyOut,b.keyOut);
        queue=mean(a.queue,b.queue);fence=mean(a.fence,b.fence);resultHost=mean(a.resultHost,b.resultHost);
        close=mean(a.close,b.close);flush=mean(a.flush,b.flush);creditMid=mean(a.creditMid,b.creditMid);
        context=mean(a.waitContext,b.waitContext);
        work=a.work;reduced=a.reduced;
        down=mean(a.down,b.down);engine=mean(a.engine,b.engine);up=mean(a.up,b.up);
        gpu=mean(a.flow,b.flow);worker=mean(a.worker,b.worker);submitted=mean(a.workerSubmitted,b.workerSubmitted);copy=mean(a.copy,b.copy);
        present=mean(a.present,b.present);credit=mean(a.creditReal,b.creditReal);gap=mean(a.gap,b.gap);
        jobs=a.jobs-b.jobs;late=a.late-b.late;replace=a.abandoned-b.abandoned;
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
    }
};
void intervalLog(const Sample& v,unsigned hud){
    report(std::fixed,std::setprecision(2),"interval seconds=",v.seconds,
        " notices=",v.notices," wakes=",v.wakes," empty_wakes=",v.empty," multi_batches=",v.multiple,
        " merged_notices=",v.merged," full_batches=",v.fullBatch,
        " callback_to_dequeue_ms=",v.callbackDelay," producer_work_ms=",v.producerWork,
        " surface_release_ms=",v.release," close_only_ms=",v.closeOnly,
        " discard_close_ms=",v.discardClose," skipped_close_ms=",v.skippedClose,
        " span_producer_busy=",v.producerBusy," span_late_notice=",v.lateNotice," span_unclear=",v.unclear,
        " drained_extra=",v.extra," evaluated=",v.evaluated," focus_discard=",v.unfocused,
        " raw_bins=",v.stamps," arrival_bins=",v.arrivals,
        " capture_fps=",v.capture," accepted_fps=",v.accepted," real_present_fps=",v.real,
        " generated_present_fps=",v.mid," total_present_fps=",v.real+v.mid," generated_per_real_pct=",v.coverage,
        " fg_path=",v.work.w?(v.reduced?"half":"native"):"off"," work=",v.work.w,"x",v.work.h,
        " down_ms=",v.down," engine_ms=",v.engine," up_ms=",v.up,
        " gpu_ms=",v.gpu," worker_ms=",v.worker," worker_submitted_ms=",v.submitted," capture_copy_ms=",v.copy," present_ms=",v.present,
        " capture_to_publish_ms=",v.handoff," frame_close_ms=",v.close," capture_context_ms=",v.context,
        " worker_dispatch_ms=",v.dispatch," worker_request_ms=",v.requestCost," worker_budget_ms=",v.requestBudget,
        " input_key_ms=",v.keyIn," shared_flush_ms=",v.flush,
        " queue_submit_ms=",v.queue," fence_wait_ms=",v.fence," output_key_ms=",v.keyOut,
        " result_host_ms=",v.resultHost," mid_credit_ms=",v.creditMid,
        " real_credit_ms=",v.credit," present_gap_ms=",v.gap," jobs=",v.jobs," late=",v.late,
        " replaced_real=",v.replace," budget_skip=",v.budget," no_credit=",v.noCredit,
        " early_mid_reject=",v.earlyReject," pre_submit_abort=",v.preSubmitAbort," worker_no_result=",v.noResult,
        " skip_pacing=",v.paceSkip," pacing_delayed_jobs=",v.paceDelayed,
        " skip_present_pressure=",v.presentPressure," worker_recovery_probes=",v.budgetProbes,
        " short_present_gap_to_mid=",v.shortToMid," short_present_gap_to_real=",v.shortToReal,
        " capture_copies=",v.copies.capture," input_copies=",v.copies.input," result_copies=",v.copies.result," back_copies=",v.copies.back,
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
        if(d.Width<w||d.Height<h||d.Format!=DXGI_FORMAT_B8G8R8A8_UNORM||
           d.SampleDesc.Count!=1||d.ArraySize!=1)throw std::runtime_error("Unexpected WGC texture");
    }
    void copy(ID3D11Texture2D* dst,ID3D11Texture2D* src){
        D3D11_BOX box{0,0,0,w,h,1};
        ctx->CopySubresourceRegion(dst,0,0,0,0,src,0,&box);
    }
};

struct CopyTiming {
    Us enter=0,query=0,copy=0;
    bool expired=false;
};
// Explicitly enter the same runtime lock used by the protected immediate
// context. No session lock, WGC Close, allocation or GPU wait inside it.
struct ContextGuard {
    ID3D11Multithread* mt;
    Us entered;
    ContextGuard(ID3D11Multithread* m,CopyTiming& cost):mt(m){
        Us t=nowUs();mt->Enter();entered=nowUs();cost.enter+=entered-t;
    }
    ContextGuard(const ContextGuard&)=delete;
    ContextGuard& operator=(const ContextGuard&)=delete;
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
    Graphics& g;
    com_ptr<ID3D11Multithread> mt;
    bool buffered;
    size_t cursor=0;
    explicit CapturePool(Graphics& gfx,bool fast=false):g(gfx),mt(g.ctx.as<ID3D11Multithread>()),buffered(fast){
        for(auto& p:slots){
            p.tex=g.texture();
            D3D11_QUERY_DESC q{D3D11_QUERY_EVENT,0};
            hr(g.dev->CreateQuery(&q,p.copied.put()),"Copy completion");
        }
    }
    Real publish(ID3D11Texture2D* src,Frame frame,CopyTiming& cost,Us expiry){
        // Buffered starts with the least recently selected slots. Avoid
        // repeatedly probing the copy just submitted when older slots are free.
        for(size_t i=0;i<slots.size();++i){
            size_t index=(cursor+i)%slots.size();
            auto& slot=slots[index];
            if(!slot.lease.expired())continue;
            {
                std::optional<ContextGuard> guard;
                if(slot.pending){
                    guard.emplace(mt.get(),cost);
                    HRESULT r=g.ctx->GetData(slot.copied.get(),nullptr,0,D3D11_ASYNC_GETDATA_DONOTFLUSH);
                    cost.query+=nowUs()-guard->entered;
                    if(r!=S_OK){
                        hr(r,"Capture completion");
                        continue; // Only S_OK confirms completion.
                    }
                    if(!buffered)guard.reset();
                }
                // Buffered can submit under the same guard after a ready
                // query. Recheck expiry *after* GetData in either case.
                Us start;
                if(!guard)start=guard.emplace(mt.get(),cost).entered;
                else start=nowUs();
                if(start>=expiry){cost.expired=true;return {};}
                g.copy(slot.tex.get(),src);
                g.ctx->End(slot.copied.get());
                cost.copy=nowUs()-start;
            }
            if(buffered)cursor=(index+1)%slots.size();
            slot.pending=true;
            auto lease=std::make_shared<ImageSlot>(ImageSlot{slot.tex,frame});
            slot.lease=lease;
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
    void configure(const capture::GraphicsCaptureSession& session,const Config& cfg){
        target=requestedTicks(cfg.cap);
        api=session.try_as<capture::IGraphicsCaptureSession5>();
        if(!api)return;
        try{
            status="read_failed";
            auto value=api.MinUpdateInterval().count();
            before=std::to_string(value);
            if(changeInterval(cfg.paced,value,target)){
                status="set_failed";
                api.MinUpdateInterval(winrt::Windows::Foundation::TimeSpan{target});
                status="requested";
            }else status=!cfg.paced?"system":value<0?"invalid":"already_short_enough";
        }catch(const winrt::hresult_error& e){error=e.code();}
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
struct Notices : Event {NoticeLatch latch;};
void captureLoop(Session& s,Graphics& g,capture::GraphicsCaptureItem item){
    const bool buffered=s.cfg.buffered;
    const unsigned buffers=wgcBuffers(buffered);
    CapturePool owned(g,buffered);
    auto dx=g.dev.as<IDXGIDevice>();
    com_ptr<IInspectable> inspectable;
    hr(CreateDirect3D11DeviceFromDXGIDevice(dx.get(),inspectable.put()),"WinRT D3D11");
    auto device=inspectable.as<directx::Direct3D11::IDirect3DDevice>();
    CaptureSession cap;
    cap.pool=capture::Direct3D11CaptureFramePool::CreateFreeThreaded(device,
        directx::DirectXPixelFormat::B8G8R8A8UIntNormalized,int(buffers),{int(g.w),int(g.h)});
    auto arrived=std::make_shared<Notices>();
    auto closed=std::make_shared<Event>(true);
    // No callback touches session memory or the D3D context.
    auto onFrame=cap.pool.FrameArrived(winrt::auto_revoke,[arrived,buffered](auto const&,auto const&) noexcept {
        if(arrived->latch.notify(nowUs(),buffered))arrived->set();
    });
    auto onClose=item.Closed(winrt::auto_revoke,[closed](auto const&,auto const&){closed->set();});
    cap.session=cap.pool.CreateCaptureSession(item);
    // Keep the WGC default capture border. No borderless-access request.
    IntervalProbe interval;
    interval.configure(cap.session,s.cfg);
    cap.session.StartCapture();
    interval.readback(s.cfg.paced);
    HANDLE waits[]={s.stop.h.get(),closed->h.get(),arrived->h.get()};
    Source source(s.cfg.cap,true);
    Us lastKick=0,priorRaw=0,priorArrival=0,priorEnd=0;
    Retirement prior{};
    Us priorWork=0,priorDiscard=0;
    bool priorSkipped=false;
    DeliveryHistory history;
    unsigned queued=0;
    auto kick=[&]{
        auto t=nowUs();g.ctx->Flush();lastKick=nowUs();
        s.count([&](Metrics& m){m.captureFlush.add((lastKick-t)/1e3);});
    };
    while(s.running()){
        Us waitStart=nowUs();
        DWORD r=WaitForMultipleObjects(3,waits,FALSE,500);
        if(r==WAIT_TIMEOUT)continue;
        if(r==WAIT_OBJECT_0)break;
        if(r!=WAIT_OBJECT_0+2)throw std::runtime_error("Capture ended or source closed");
        Us drainStart=nowUs();
        Us notice=arrived->latch.take();
        CaptureFrame<capture::Direct3D11CaptureFrame> latest;
        auto batch=drainLatest(latest,buffers,notice,[&]{
            return s.running()?cap.pool.TryGetNextFrame():capture::Direct3D11CaptureFrame{nullptr};
        },nowUs);
        Us drainedAt=nowUs();
        auto notices=arrived->latch.count.load(std::memory_order_relaxed);
        auto merged=arrived->latch.merged.load(std::memory_order_relaxed);
        auto wake=[&](Metrics& m){m.notices=notices;m.merged=merged;++m.wakes;};
        if(!batch.count){
            s.count([&](Metrics& m){wake(m);++m.empty;});
            continue; // Empty wakes cannot overwrite previous producer work.
        }
        if(!s.running())break;
        auto size=latest.value.ContentSize();
        if(size.Width!=int(g.w)||size.Height!=int(g.h))throw std::runtime_error("Source resized. Restart capture");
        bool active=focused(s.cfg.target);
        Us stamp=active?wgcUs(latest.value.SystemRelativeTime().count()):0;
        Us now=nowUs();
        CaptureEvidence evidence{stamp>0&&priorRaw?stamp-priorRaw:0,
            active&&priorArrival?now-priorArrival:0,drainStart-waitStart,prior.combined,priorWork,
            drainedAt-drainStart,batch.count,false,source.interrupted};
        evidence.buffers=buffers;
        evidence.callbackDelay=batch.callbackDelay;
        evidence.discardClose=batch.discardClose;
        evidence.priorRelease=prior.release;
        evidence.priorCloseOnly=prior.closeOnly;
        evidence.priorDiscardClose=priorDiscard;
        evidence.priorSkipped=priorSkipped;
        auto decision=active?source.accept(stamp,now):Source::Take::invalid;
        evidence.jumped=active&&source.jumped;
        evidence.delivery=history.observe(evidence,active&&decision!=Source::Take::invalid&&source.trusted,
                                          notice,priorEnd);
        auto recordBatch=[&](Metrics& m){
            wake(m);
            m.multiple+=batch.count>1;m.fullBatch+=batch.count==buffers;
            m.captured+=batch.count;m.drained+=batch.count-1;m.drain.add(evidence.drain/1e3);
            if(batch.callbackDelay>=0)m.callbackDelay.add(batch.callbackDelay/1e3);
            if(batch.count>1)m.discardClose.add(batch.discardClose/1e3);
            m.producerBusy+=evidence.delivery==Delivery::producerBusy;
            m.lateNotice+=evidence.delivery==Delivery::lateNotice;
            m.unclear+=evidence.delivery==Delivery::unclear;
            if(!active){++m.unfocused;return;}
            ++m.evaluated;
            if(stamp>0){
                m.rawAge.add(now-stamp);
                if(priorRaw){m.rawDelta.add(stamp-priorRaw);m.stamps.add(stamp-priorRaw);}
            }
            if(priorArrival){m.arrivalDelta.add(now-priorArrival);m.arrivals.add(now-priorArrival);}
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
        };
        // Merge the buffered batch counters into the next mailbox or completion
        // lock. Keep the control path's original acquisition before Surface().
        if(!buffered)s.count(recordBatch);
        auto complete=[&](Metrics& m){
            priorRaw=stamp>0?stamp:0;priorArrival=active?now:0;
            priorDiscard=batch.discardClose;
            priorSkipped=decision!=Source::Take::frame;
            priorEnd=nowUs();priorWork=priorEnd-drainStart;
            m.producerWork.add(priorWork/1e3);
        };
        if(!active)source.gap();
        if(decision!=Source::Take::frame){
            Us duration=latest.close(nowUs);
            prior={0,duration,duration};
            s.count([&](Metrics& m){
                if(buffered)recordBatch(m);
                m.skippedClose.add(duration/1e3);
                complete(m);
            });
            continue;
        }
        Us surfaceStart=nowUs();
        auto access=latest.value.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
        com_ptr<ID3D11Texture2D> tex;
        hr(access->GetInterface(__uuidof(ID3D11Texture2D),tex.put_void()),"Capture surface");
        g.validateSurface(tex.get());
        Us surfaceEnd=nowUs(),expiry=stamp+maxAge(source.interval);
        CopyTiming timing;
        auto held=owned.publish(tex.get(),{source.serial,stamp,now,source.trusted,evidence},timing,expiry);
        // Only the immutable private copy crosses threads. Drop both surface
        // references before Close, after offering the ordered copy.
        finishCopy([&]{
            if(!held){source.gap();return;}
            bool focusLost=!focused(s.cfg.target);
            {
                std::lock_guard guard(s.mutex);
                auto& m=s.totals;
                if(buffered)recordBatch(m);
                Us offer=nowUs();
                if(focusLost||offer>=expiry||!s.running()){
                    source.gap();
                    if(focusLost)++m.lostFocus;else if(offer>=expiry)++m.expiredCopy;
                    return;
                }
                ++m.accepted;m.age.add((now-stamp)/1e3);m.handoff.add((offer-now)/1e3);
                m.lead+=stamp>now+1000;m.untrusted+=!source.trusted;
                if(s.newest)++m.replaced;
                s.newest=held;
            }
            s.wake.set();
        },[&]{
            prior=retireCapture(latest,[&]{tex=nullptr;access=nullptr;},nowUs);
        });
        Us copied=nowUs();
        if(!held){
            if(!timing.expired&&copied-lastKick>50000)kick();
        }else if(s.cfg.mode==Mode::captureOnly && ++queued==4){kick();queued=0;}
        s.count([&](Metrics& m){
            if(buffered&&!held)recordBatch(m);
            m.surface.add((surfaceEnd-surfaceStart)/1e3);
            m.waitContext.add(timing.enter/1e3);m.queryCall.add(timing.query/1e3);
            if(held)m.copyCall.add(timing.copy/1e3);
            else if(timing.expired)++m.expiredCopy;
            else ++m.busy;
            m.release.add(prior.release/1e3);
            m.closeOnly.add(prior.closeOnly/1e3);
            m.close.add(prior.combined/1e3);
            m.copy.add((copied-now)/1e3);
            complete(m);
        });
    }
}
#include "interop.inl"
#include "output.inl"
