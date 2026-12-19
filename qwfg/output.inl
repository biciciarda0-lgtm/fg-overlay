// SPDX-License-Identifier: MIT
// Only this thread owns the swap chain, latency handle and prepared ticket.
struct Grant {
    bool held=false;
    Us since=0;
    bool waitingMid=false;
    void miss(Session& s,bool mid){
        since=nowUs();waitingMid=mid;
        s.count([&](Metrics& m){
            ++m.noCredit;
            if(mid)++m.noCreditMid;else ++m.noCreditReal;
        });
    }
    void cancelWait(Session& s){
        if(since)s.count([](Metrics& m){++m.creditCanceled;});
        since=0; // An already consumed grant belongs to the chain.
    }
    bool acquire(HANDLE credit){
        if(held)return true;
        DWORD r=WaitForSingleObject(credit,0);
        require(r==WAIT_OBJECT_0||r==WAIT_TIMEOUT,"Swap-chain credit failed");
        return held=(r==WAIT_OBJECT_0);
    }
    void received(Session& s,Plan& p,bool probed){
        p.grant();
        Us end=nowUs();
        s.count([&](Metrics& m){
            m.creditProbe+=probed;
            if(since)(waitingMid?m.creditMid:m.creditReal).add((end-since)/1e3);
        });
        since=0;
    }
    void wait(Session& s,Plan& p,HANDLE credit,HANDLE timer,Id ready=0,const SyncEngine* engine=nullptr){
        auto us=engine?engine->sleepUs(p,nowUs(),ready):p.sleep(nowUs(),ready);
        LARGE_INTEGER due{};due.QuadPart=-10*us;
        bool armed=timer&&SetWaitableTimer(timer,&due,0,nullptr,nullptr,FALSE);
        HANDLE handles[]={s.stop.h.get(),s.wake.h.get(),nullptr,nullptr};
        DWORD n=2;
        bool useCredit=credit&&p.creditMissing&&!held;
        if(useCredit)handles[n++]=credit;
        if(armed)handles[n++]=timer;
        auto r=MsgWaitForMultipleObjectsEx(n,handles,armed?INFINITE:DWORD((us+999)/1000),
                                         QS_ALLINPUT,MWMO_INPUTAVAILABLE);
        require(r!=WAIT_FAILED,"Output wait failed");
        if(!useCredit||r==WAIT_OBJECT_0)return; // stop wins even with simultaneous signals
        // A producer wake has the lower index. Latch a simultaneous grant
        // before admission sees stale creditMissing. A direct wait already
        // consumed its grant and must never probe a second time.
        bool direct=r==WAIT_OBJECT_0+2;
        if(direct)held=true;
        else if(!s.running()||!acquire(credit))return;
        received(s,p,!direct);
    }
};
LRESULT CALLBACK overlayProc(HWND h,UINT msg,WPARAM w,LPARAM l){
    if(msg==WM_NCHITTEST)return HTTRANSPARENT;
    if(msg==WM_MOUSEACTIVATE)return MA_NOACTIVATE;
    if(msg==WM_ERASEBKGND)return 1;
    if(msg==WM_CLOSE){PostQuitMessage(0);return 0;}
    return DefWindowProcW(h,msg,w,l);
}
#include "trace.inl"
struct Output {
    std::unique_ptr<Trace> trace;
    Session& s;
    Graphics& g;
    HWND window{};
    HMONITOR monitor{};
    RECT rect{};
    com_ptr<IDXGISwapChain1> chain;
    com_ptr<ID3D11Texture2D> back;
    com_ptr<ID3D11Multithread> mt;
    com_ptr<IDCompositionDevice> composition;
    com_ptr<IDCompositionTarget> root;
    com_ptr<IDCompositionVisual> visual;
    com_ptr<IDCompositionScaleTransform> scale;
    winrt::handle latency;
    Grant grant;
    bool visible=false;
    Id prepared=0;
    Output(Session& session,Graphics& graphics):s(session),g(graphics){}
    ~Output(){
        hide();
        if(root)root->SetRoot(nullptr);
        if(composition)composition->Commit();
        if(window)DestroyWindow(window);
    }
    void hide(){
        if(visible)ShowWindow(window,SW_HIDE);
        if(trace)trace->history.reset();
        visible=false;prepared=0; // credit is chain-owned across cancellation
    }
    void place(){
        auto src=s.cfg.target.hwnd;
        require(MonitorFromWindow(src,MONITOR_DEFAULTTONEAREST)==monitor,"Display changed. Restart capture");
        RECT r{};
        if(FAILED(DwmGetWindowAttribute(src,DWMWA_EXTENDED_FRAME_BOUNDS,&r,sizeof(r))))
            require(GetWindowRect(src,&r)!=0,"Window bounds unavailable");
        if(s.cfg.mode==Mode::preview){
            LONG width=std::min<LONG>(640,(r.right-r.left)/2);
            LONG height=LONG(width*double(g.h)/g.w);
            r.right-=16;r.left=r.right-width;r.top+=40;r.bottom=r.top+height;
        }
        if(EqualRect(&r,&rect))return;
        int w=r.right-r.left,h=r.bottom-r.top;
        require(w>0&&h>0,"Invalid source bounds");
        require(SetWindowPos(window,HWND_TOPMOST,r.left,r.top,w,h,SWP_NOACTIVATE|SWP_NOOWNERZORDER)!=0,
                "Cannot position output");
        hr(scale->SetScaleX(float(w)/g.w),"Scale X");
        hr(scale->SetScaleY(float(h)/g.h),"Scale Y");
        hr(composition->Commit(),"Composition commit");
        rect=r;
    }
    void open(HMONITOR mon){
        if(s.cfg.trace){
            trace=std::make_unique<Trace>(s.cfg.workerPhases);
            trace->content.open(g);
        }
        monitor=mon;
        mt=g.ctx.as<ID3D11Multithread>();
        WNDCLASSW wc{};wc.lpfnWndProc=overlayProc;wc.hInstance=GetModuleHandleW(nullptr);
        wc.lpszClassName=L"QWFG.Output.1";
        require(RegisterClassW(&wc)||GetLastError()==ERROR_CLASS_ALREADY_EXISTS,"Overlay class");
        window=CreateWindowExW(WS_EX_LAYERED|WS_EX_TRANSPARENT|WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW|WS_EX_TOPMOST,
            wc.lpszClassName,L"QWFG Output",WS_POPUP,0,0,1,1,nullptr,nullptr,wc.hInstance,nullptr);
        require(window&&SetLayeredWindowAttributes(window,0,255,LWA_ALPHA),"Click-through output unavailable");
        // WGC selects a different HWND. Affinity is secondary isolation only.
        report("overlay_capture_exclusion=",SetWindowDisplayAffinity(window,WDA_EXCLUDEFROMCAPTURE)!=0);
        DXGI_SWAP_CHAIN_DESC1 sd{};
        sd.Width=g.w;sd.Height=g.h;sd.Format=DXGI_FORMAT_B8G8R8A8_UNORM;sd.SampleDesc.Count=1;
        sd.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;sd.BufferCount=3;
        sd.Scaling=DXGI_SCALING_STRETCH;sd.AlphaMode=DXGI_ALPHA_MODE_IGNORE;
        sd.SwapEffect=DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        sd.Flags=DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
        hr(g.factory->CreateSwapChainForComposition(g.dev.get(),&sd,nullptr,chain.put()),"Composition swap chain");
        // D3D11 rotates the flip-chain buffers behind buffer zero. This
        // chain never resizes and the reference dies before the chain.
        hr(chain->GetBuffer(0,__uuidof(ID3D11Texture2D),back.put_void()),"Swap buffer");
        auto c=chain.as<IDXGISwapChain2>();
        hr(c->SetMaximumFrameLatency(2),"Set latency");
        UINT configured=0;
        hr(c->GetMaximumFrameLatency(&configured),"Read latency");
        s.count([&](Metrics& m){m.latency=configured;});
        report("swap_buffers=",sd.BufferCount," max_frame_latency=",configured);
        latency.attach(c->GetFrameLatencyWaitableObject());
        require(bool(latency),"Missing swap-chain credit");
        auto dx=g.dev.as<IDXGIDevice>();
        hr(DCompositionCreateDevice(dx.get(),__uuidof(IDCompositionDevice),composition.put_void()),"DComp device");
        hr(composition->CreateTargetForHwnd(window,TRUE,root.put()),"Output target");
        hr(composition->CreateVisual(visual.put()),"Visual");
        hr(composition->CreateScaleTransform(scale.put()),"Scale");
        hr(visual->SetContent(chain.get()),"Swap content");
        hr(visual->SetTransform(scale.get()),"Transform");
        hr(root->SetRoot(visual.get()),"Visual root");
        place();
    }
    Draw draw(ID3D11Texture2D* src,Id token,Us deadline,Us& submit,Us commitUntil,Id epoch){
        auto fresh=[&]{
            // 2.8 protects the prepared real only. In 2.9 both copies and
            // retries must still belong to the same active focus epoch.
            const bool committed=!s.cfg.pipeline29&&s.cfg.dynamic28&&!(token&1)&&prepared==token&&nowUs()<commitUntil;
            return s.running()&&focused(s.cfg.target)&&(committed||s.ticketValid(epoch))&&copyBudget(nowUs(),deadline);
        };
        auto abandonBeforeCopy=[&]{
            if(prepared!=token)s.count([](Metrics& m){++m.backAvoided;});
            return Draw::late;
        };
        if(!fresh())return abandonBeforeCopy();
        if(!grant.acquire(latency.get())){
            grant.miss(s,(token&1)!=0);return Draw::credit;
        }
        if(prepared!=token){
            Us t=nowUs();
            CopyTiming copyTiming;
            bool copied=false;
            {
                ContextGuard guard(mt.get(),copyTiming);
                if(copyBudget(guard.entered,deadline)&&s.running()&&s.ticketValid(epoch)){
                    g.ctx->CopyResource(back.get(),src);
                    if(trace)trace->marker.put(g,back.get(),token);
                    copied=true;
                }
            }
            if(!copied){
                s.count([&](Metrics& m){m.backContext.add(copyTiming.enter/1e3);});
                return abandonBeforeCopy();
            }
            prepared=token;
            s.count([&](Metrics& m){
                m.backContext.add(copyTiming.enter/1e3);
                m.backcopy.add((nowUs()-t)/1e3);
            });
        }
        if(!fresh())return Draw::late;
        auto t=ticksNow();
        HRESULT rc=chain->Present(1,DXGI_PRESENT_DO_NOT_WAIT);
        auto end=ticksNow();
        if(trace)submit=qpcUs(t,qpcFrequency());
        if(trace)trace->record(chain.get(),token,t,end,rc);
        const double presentMs=qpcUs(end-t,qpcFrequency())/1e3;
        s.count([&](Metrics& m){
            m.present.add(presentMs);
            m.presentBlock.add(presentMs);
        });
        if(rc==DXGI_ERROR_WAS_STILL_DRAWING){
            s.count([](Metrics& m){++m.drawing;++m.repeatedFrames;});return Draw::drawing;
        }
        grant.held=false;prepared=0;
        hr(rc,"Present");
        if(rc!=S_OK){hide();return Draw::late;}
        if(!visible&&focused(s.cfg.target)&&s.running()){
            ShowWindow(window,SW_SHOWNOACTIVATE);visible=true;
        }
        return Draw::ok;
    }
};

// Optional diagnostics use a separate low-rate, click-through window. No
// image readback, no capture of the game's pixels, no additional GPU copy.
LRESULT CALLBACK hudProc(HWND h,UINT msg,WPARAM w,LPARAM l){
    if(msg==WM_PAINT){
        PAINTSTRUCT ps{};auto dc=BeginPaint(h,&ps);
        RECT r{};GetClientRect(h,&r);
        FillRect(dc,&r,reinterpret_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        SetBkMode(dc,TRANSPARENT);SetTextColor(dc,RGB(160,240,218));
        auto old=SelectObject(dc,GetStockObject(DEFAULT_GUI_FONT));
        wchar_t value[2048]{};GetWindowTextW(h,value,2048);
        InflateRect(&r,-9,-6);DrawTextW(dc,value,-1,&r,DT_LEFT|DT_TOP|DT_NOPREFIX);
        SelectObject(dc,old);EndPaint(h,&ps);return 0;
    }
    return overlayProc(h,msg,w,l);
}
struct Hud {
    HWND window{};
    ~Hud(){if(window)DestroyWindow(window);}
    void hide(){if(window)ShowWindow(window,SW_HIDE);}
    void update(Session& s,const Output& out,const Sample& sample,unsigned requested){
        if(!requested){hide();return;}
        if(!window){
            WNDCLASSW wc{};wc.lpfnWndProc=hudProc;wc.hInstance=GetModuleHandleW(nullptr);wc.lpszClassName=L"QWFG.Metrics.1";
            if(!RegisterClassW(&wc)&&GetLastError()!=ERROR_CLASS_ALREADY_EXISTS)return;
            window=CreateWindowExW(WS_EX_LAYERED|WS_EX_TRANSPARENT|WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW|WS_EX_TOPMOST,
                wc.lpszClassName,L"",WS_POPUP,0,0,1,1,nullptr,nullptr,wc.hInstance,nullptr);
            if(!window)return;
            if(!SetLayeredWindowAttributes(window,0,230,LWA_ALPHA)){
                DestroyWindow(window);window=nullptr;return;
            }
            SetWindowDisplayAffinity(window,WDA_EXCLUDEFROMCAPTURE);
        }
        auto fmt=[](double v){
            if(v<0)return std::wstring(L"N/A");
            std::wostringstream o;o<<std::fixed<<std::setprecision(1)<<v;return o.str();
        };
        std::wostringstream value;
        value<<L"QWFG  |  Present FPS "<<fmt(sample.real+sample.mid)<<L"\n"
             <<L"Source present "<<fmt(sample.real)<<L"  +  Generated "<<fmt(sample.mid)<<L"  FPS\n"
             <<L"WGC FPS "<<fmt(sample.capture)<<L"  |  Accepted "<<fmt(sample.accepted)<<L"\n"
             <<L"GPU span "<<fmt(sample.gpu)<<L" ms  |  Fence wait "<<fmt(sample.fence)<<L" ms\n"
             <<L"Game FPS N/A  |  Scanout N/A";
        if(s.cfg.stability41){
            if(s.cfg.mode==Mode::realDiagnostic){
                const auto rec=s.snapshot().recommendedCap;
                value<<L"\nProfile estimate: "<<(rec?std::to_wstring(rec)+L" FPS":L"measuring / insufficient headroom");
            }else if(s.cfg.explicitCap)value<<L"\nSet in-game cap to "<<s.cfg.cap<<L" FPS (manual)";
        }
        if(requested==2)value<<L"\nWorker "<<fmt(sample.submitted)<<L" ms   Copy "<<fmt(sample.copy)
            <<L" ms\nPresent "<<fmt(sample.present)<<L" ms   Block "<<fmt(sample.presentBlock)
            <<L" ms\nDeadline misses "<<sample.deadlineMisses<<L"   Credit "<<fmt(sample.credit)
            <<L" ms\nSubmit/budget "<<(sample.queuePressureValid?fmt(sample.queuePressure*100.0)+L"%":L"N/A")<<L"   Gen ratio "<<fmt(sample.actualGenRatio)
            <<L"\nActual "<<fmt(sample.real>0?1.+sample.mid/sample.real:-1.)<<L"x / req "<<sample.requestedMultiplier<<L"x   Phase "<<fmt(sample.lastPhase)
            <<L"\nCam active N/A  "<<winrt::to_hstring(cameraWarpStateName(sample.cameraWarpState)).c_str()
            <<L" ("<<winrt::to_hstring(cameraWarpFallbackName(sample.cameraWarpFallback)).c_str()<<L")"
            <<L"\n"<<(sample.qwEngineActive?L"QW":sample.overloadFallback?L"4.1 deadline":sample.qwEngineFailed?L"4.1 init":L"QW off")
            <<L" prep "<<sample.prepCount<<L" synth "<<sample.synthCount<<L" pair "<<sample.pairSynth
            <<L"\nCamRed "<<fmt(sample.camReduceMs)<<L" ms   CamWarp "<<fmt(sample.camWarpMs)<<L" ms"
            <<L"\nPrep "<<fmt(sample.motionEstMs)<<L" ms (reuse "<<sample.motionReuseHits
            <<L")  Synth "<<fmt(sample.synthesisMs)<<L" ms"
            <<L"\nQW proc "<<sample.qwProcW<<L"x"<<sample.qwProcH<<L" ("<<fmt(sample.qwProcScale*100.0)<<L"% sw "<<sample.qwResSwitches<<L")"
            <<L"\nBackend "<<winrt::to_hstring(sample.backendSwitchReason).c_str()<<L" (c:"<<sample.backendSwitchesToCompat<<L" q:"<<sample.backendSwitchesToQw<<L")"
            <<L"\nGap P50/P95/P99 "<<fmt(sample.gapP50Ms)<<L"/"<<fmt(sample.gapP95Ms)<<L"/"<<fmt(sample.gapP99Ms)<<L" ms"
            <<L"\nGaps <8/12/17/34/+ ms "<<sample.gaps[0]<<L"/"<<sample.gaps[1]<<L"/"<<sample.gaps[2]<<L"/"<<sample.gaps[3]<<L"/"<<sample.gaps[4]
            <<L"\nGen reject "<<winrt::to_hstring(genRejectReasonName(sample.lastRejectReason)).c_str()
            <<L"\nGPU prio "<<winrt::to_hstring(gpuPriorityStateName(sample.gpuPriorityState)).c_str()
            <<L"   Repeated "<<sample.repeatedFrames
            <<L"\nPresent gap "<<fmt(sample.gap)<<L" ms  |  Paired "<<fmt(sample.pairedPct)<<L"%"
            <<L"\nWGC interval "<<fmt(sample.sourceInterval)<<L" ms  |  Cap skips "<<sample.limited
            <<L"\nDrained "<<sample.extra<<L"  Invalid "<<sample.invalid<<L"  Pool busy "<<sample.busy
            <<L"\nMailbox lost "<<sample.mailbox<<L"  Copy expired "<<sample.expiredCopy
            <<L"\nReal expired "<<sample.expiredReal<<L"  Late draw "<<sample.lateReal<<L"  Job misses "<<sample.deadlineMisses
            <<L"\nJobs "<<sample.jobs<<L"  Late "<<sample.late
            <<L"  Replace "<<sample.replace<<L"\nEarly reject "<<sample.earlyReject<<L"  Abort "<<sample.preSubmitAbort<<L"\nBudget skips "<<sample.budget<<L"  No credit "<<sample.noCredit
            <<L"\nPresent pressure "<<sample.presentPressure<<L"  Probes "<<sample.budgetProbes
            <<L"\nHold GPU / request "<<sample.gpuHolds<<L" / "<<sample.requestHolds
            <<L"  Estimate / floor "<<sample.estimateSkips<<L" / "<<sample.windowSkips
            <<L"\nGaps >=50 / 100 ms "<<sample.gap50<<L" / "<<sample.gap100
            <<L"  Residual "<<fmt(sample.fenceResidual)<<L" ms"
            <<L"\nFG size "<<sample.work.w<<L"x"<<sample.work.h
            <<L"  Request "<<fmt(sample.requestCost)<<L" ms"
            <<L"\nAdmit gen/cad/prs/bdg/stl "<<sample.admitGenerate<<L"/"<<sample.admitCadence
            <<L"/"<<sample.admitPressure<<L"/"<<sample.admitBudget<<L"/"<<sample.admitStale
            <<L"\nQueue pk/coal/wait "<<sample.bufferPeak<<L"/"<<sample.coalesced<<L"/"<<sample.bufferedWaits
            <<L"  Preempt "<<sample.preemptCapture
            <<L"\nFG "<<(sample.work.w?(sample.reduced?(sample.activeHalf?L"half":L"bal"):L"nat"):L"off")
            <<L"  Sw "<<sample.scaleSwitches<<L"  Admit "<<fmt(sample.admitDelay)<<L" ms  Stall "<<sample.stallRecoveries
            <<L"\nDrops cut/late/cred/rej/rty "<<sample.dropCutoff<<L"/"<<sample.dropLateGpu
            <<L"/"<<sample.dropCreditTimeout<<L"/"<<sample.dropRejected<<L"/"<<sample.dropRetryLimit
            <<L"\nRates are not game FPS  |  HUD: "<<(s.hudPlain?L"F10":L"Ctrl+Shift+F10");
        RECT r{};
        if(FAILED(DwmGetWindowAttribute(s.cfg.target.hwnd,DWMWA_EXTENDED_FRAME_BOUNDS,&r,sizeof(r)))&&
           !GetWindowRect(s.cfg.target.hwnd,&r))return;
        int width=std::min<int>(420,r.right-r.left),height=(requested==2?725:105)+(s.cfg.stability41?24:0);
        if(width<=0)return;
        int y=r.top+12;
        if(s.cfg.mode==Mode::preview)y=out.rect.bottom+8;
        SetWindowTextW(window,value.str().c_str());
        SetWindowPos(window,HWND_TOPMOST,r.right-width-8,y,width,height,SWP_NOACTIVATE|SWP_NOOWNERZORDER|SWP_SHOWWINDOW);
        InvalidateRect(window,nullptr,FALSE);
    }
};
void pump(Session& s,Graphics& g,Worker& worker,Output& display,unsigned hz){
    bool show=s.cfg.mode!=Mode::captureOnly;
    Plan p(s.cfg.cap,hz,worker.gpu!=nullptr,true,s.cfg.stable,s.cfg.fastBudget,s.cfg.guardedCadence,
           s.cfg.balancedCadence,s.cfg.stutterRecovery,s.cfg.recovery27,s.cfg.dynamic28,s.cfg.pipeline29);
    p.paced31=p.a29&&s.cfg.paced;
    p.priority40=s.cfg.priority40;
    p.stability41=s.cfg.stability41;
    p.alpha50=s.cfg.alpha50&&worker.gpu&&p.priority40;
    p.requestedMultiplier=p.alpha50?s.cfg.multiplier:MultiplierMode::dynamic2x;
    p.maxGeneratedPerInterval=maxGeneratedForMode(p.requestedMultiplier);
    auto* slots=display.trace?&display.trace->phase:nullptr;
    report("x2_timing=",s.cfg.mode==Mode::realDiagnostic?"real_diagnostic":p.alpha50?"adaptive_alpha52":s.cfg.stability41?"stability_alpha41":s.cfg.priority40?"priority_alpha40":p.paced31?"pipeline_alpha31":p.a29?"pipeline_alpha30":p.a28?"dynamic_alpha28":p.a27?"recovery_alpha27":p.a23?"stutter_alpha23":p.a22?"balanced_alpha22":p.a21?"cadence_alpha21":p.a2?"adaptive_alpha2":p.stable?"stable_alpha11":p.enabled?"legacy":"off",
           " paced31=",p.paced31," priority40=",p.priority40," explicit_cap=",s.cfg.explicitCap," recovery27=",p.a27," phase_limit_us=",p.stable?RealPhase::limit:0," physical_scanout=unknown");
    unsigned earlyProbes=0,guardClamps=0,balancedShifts=0,spikeProbes=0,boundedProbes=0;
    Real previous,current;
    winrt::handle timer(CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS));
    Us start=nowUs(),lastReport=start,lastSuccess=0,nextCheck=0,lastHud=start;
    Metrics lastReportMetrics=s.snapshot(),lastHudMetrics=lastReportMetrics;
    Hud hud;
    unsigned hudMode=0;
    bool active=false;
    Us validFrom=0;
    Id epoch=s.focusEpoch.load();
    SyncEngine sync;
    auto resetFocus=[&](){
        if(s.cfg.priority40){sync.onFocusReset();s.count([&](Metrics& m){m.sync=sync.counters;});}
        if(s.cfg.alpha50){
            if(auto dx=g.dev.try_as<IDXGIDevice>()){
                std::lock_guard priorityLock(s.priorityMutex);
                if(!s.gpuPriority.restore([&](int orig){return SUCCEEDED(dx->SetGPUThreadPriority(orig));})){
                    report("gpu_priority_focus_restore_failed=1 applied=",s.gpuPriority.appliedDxgiPriority,
                           " retries=",s.gpuPriority.restoreRetries);
                }
                s.count([&](Metrics& m){m.gpuPriorityState=s.gpuPriority.appliedState;});
            }
        }
        if(p.a29){
            epoch=++s.focusEpoch;
            if(p.mid)s.count([](Metrics& m){++m.cancelFocus;});
        }
        if(slots)slots->focus();
        display.grant.cancelWait(s);
        s.terminal(current,Outcome::focus,nowUs());
        worker.cancel();validFrom=nowUs();display.hide();hud.hide();p.reset();previous.reset();current.reset();
        if(p.a29)s.clearBuffer();else s.take();
        lastSuccess=0;
        s.count([](Metrics& m){m.last=0;++m.paused;++m.focusReset;});
    };
    while(s.running()){
        MSG msg{};
        while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){
            if(msg.message==WM_QUIT){s.stop.set();break;}
            TranslateMessage(&msg);DispatchMessageW(&msg);
        }
        if(!s.running())break;
        Us now=nowUs();
        if(display.trace)display.trace->content.poll(g,now);
        if(now-lastReport>=5000000){
            auto m=s.snapshot();
            intervalLog(Sample(m,lastReportMetrics,now-lastReport),s.hud.load());
            lastReportMetrics=m;lastReport=now;
        }
        if(now>=nextCheck){
            nextCheck=now+100000;
            require(exists(s.cfg.target),"Source closed or minimized. Restart capture");
            hr(g.dev->GetDeviceRemovedReason(),"D3D device lost");
            if(show){
                display.place();
                require(refresh(display.monitor)==hz,"Refresh rate changed. Restart capture");
            }
        }
        if(p.a29&&active&&epoch!=s.focusEpoch.load()){resetFocus();active=false;}
        if(!focused(s.cfg.target)){
            if(active){resetFocus();active=false;}
            s.state(L"Paused  /  focus the selected window");
            display.grant.wait(s,p,nullptr,timer.get());continue;
        }
        if(!active){active=true;validFrom=nowUs();lastHud=now;lastHudMetrics=s.snapshot();s.state(L"Active  /  waiting for source");}
        unsigned requested=s.hud.load();
        if(requested!=hudMode){
            hudMode=requested;hud.hide();lastHudMetrics=s.snapshot();lastHud=now;
        }
        if(hudMode&&now-lastHud>=250000){
            auto m=s.snapshot();
            hud.update(s,display,Sample(m,lastHudMetrics,now-lastHud),hudMode);
            lastHudMetrics=m;lastHud=now;
        }
        now=nowUs();
        // Hiding a stalled surface is not a focus epoch change. In particular,
        // never throw away the first fresh lease waiting after a long stall.
        if(hideIdle(lastSuccess,now)){
            display.hide();lastSuccess=0;
            s.count([](Metrics& m){++m.idleHide;});
            s.state(L"Output hidden  /  waiting for fresh frames");
        }
        // Leave waiting leases in the bounded FIFO while a ticket owns
        // output. Do not spin on a nonempty queue when waiting for DXGI.
        auto next=(s.cfg.priority40?sync.acceptsCapture(p):p.acceptsCapture())?s.take():Real{};
        if(next&&!inFocusEpoch(next->frame,validFrom)){
            s.terminal(next,Outcome::preFocus,nowUs());
            next.reset();s.count([](Metrics& m){++m.stale;++m.preFocus;});
        }
        Worker::Snapshot ws{};
        Completion completion{};
        if(s.cfg.priority40){
            if(worker.gpu)ws=worker.snapshot(p,now,slots);
            completion={ws.ready,ws.rejected};
        }else if(worker.gpu){
            completion=worker.poll(p,now,slots);
        }
        Id ready=completion.ready;
        if(next&&!show){
            s.state(L"Capture only  /  no presentation");continue;
        }
        if(next){
            bool free=s.cfg.priority40?(ws.hasGpu&&!ws.busy):(worker.gpu&&worker.available(p,nowUs(),slots));
            // A grant may arrive between a producer wake and admission.
            // Consume it once and account the wait before testing pressure.
            if(p.a28&&p.creditMissing&&display.grant.acquire(display.latency.get()))
                display.grant.received(s,p,true);
            Us admission=nowUs();
            bool replacing=p.pending.id!=0;
            bool expired=admission>=p.expiry,missing=p.creditMissing;
            bool hadMid=p.mid,sentMid=p.afterMid;
            Admission decision=Admission::stale;
            bool noLaunchCredit=false;
            if(s.cfg.priority40){
                const bool hasCredit=display.grant.acquire(display.latency.get());
                auto syncAdmit=sync.admit(p,next->frame,admission,epoch,free,s.newer(),hasCredit,ws.activeId,ws.activeEpoch);
                decision=syncAdmit.decision;
                if(syncAdmit.preempted)++s.audit.preempted;
                if(syncAdmit.creditJustGranted)display.grant.received(s,p,true);
                if(syncAdmit.noLaunchCredit){noLaunchCredit=true;display.grant.miss(s,true);}
            }else{
                decision=p.take(next->frame,admission,free);
                if(decision==Admission::generate)
                    noLaunchCredit=!display.grant.acquire(display.latency.get());
                if(decision==Admission::generate&&p.creditMissing&&!noLaunchCredit)
                    display.grant.received(s,p,true);
                if(noLaunchCredit&&p.a29&&!p.creditMissing){
                    // Wait for credit and worker completion concurrently. A grant
                    // is latched by the chain and survives a dropped midpoint.
                    p.creditMissing=true;
                    display.grant.miss(s,true);
                }
            }
            if(decision==Admission::stale)s.terminal(next,Outcome::stale,admission);
            if(noLaunchCredit&&p.needsLaunchCredit()){
                p.deferForCredit(nowUs());
                display.grant.miss(s,false);
                decision=Admission::pressure;
            }
            if(decision!=Admission::stale){
                if(p.guardAdvance>0)++guardClamps;
                if(p.balancedShift!=0)++balancedShifts;
                if(decision==Admission::generate&&std::string_view(p.decision.reason)=="spike_probe")++spikeProbes;
                if(decision==Admission::generate&&std::string_view(p.decision.reason)=="early_probe")++earlyProbes;
                if(decision==Admission::generate&&std::string_view(p.decision.reason)=="bounded_probe")++boundedProbes;
                auto* phases=slots?slots->begin(p,admission,decision):nullptr;
                if(replacing)worker.cancel();
                current=next;
                if(decision==Admission::generate){
                    require(previous&&p.pairMatches(previous->frame.id,current->frame.id),"Invalid interpolation pair");
                    worker.start({previous,current,p.cutoff,phases,0,epoch,p.activePhase,p.schedule50.cursor,p.cameraWarpAllowed});
                    if(s.cfg.priority40){ws.busy=true;ws.activeId=current->frame.id;ws.activeEpoch=epoch;ws.activeSlot=p.schedule50.cursor;ws.ready=0;ws.rejected=0;}
                }
            }
            s.count([&](Metrics& m){
                if(s.cfg.priority40)m.sync=sync.counters;
                m.pendingSeen+=replacing;
                if(decision==Admission::stale){++m.stale;m.pendingKept+=replacing;return;}
                if(p.a29){
                    m.schedulingDelay.add((admission-next->frame.arrival)/1e3);
                    m.fgWithoutCredit+=noLaunchCredit;
                    if(decision==Admission::budget&&admission<p.budget29.until){
                        if(p.budget29.gpuOverload())++m.gpuHolds;
                        else ++m.requestHolds;
                    }else if(decision==Admission::budget){
                        if(std::string_view(p.decision.reason)=="window_floor")++m.windowSkips;
                        else ++m.estimateSkips;
                    }
                }
                if(replacing){
                    ++m.abandoned;
                    m.replaceExpired+=expired;
                    m.replaceMissing+=missing;
                    if(hadMid)++m.replaceMid;
                    else if(sentMid)++m.replaceAfter;
                    else ++m.replaceOnly;
                }
                if(decision==Admission::generate){++m.jobs;m.paceDelayed+=p.midDelayed;m.budgetProbes+=p.recoveryProbe;}
                else if(decision==Admission::seed)++m.seeds;
                else if(p.skip!=Skip::none){++m.skipped;++m.skip[size_t(p.skip)];}
            });
        }
        if(current&&s.ticketValid(epoch)){
            if(p.alpha50&&p.mid&&p.schedule50.cursor>0&&!s.newer()&&previous&&p.pairMatches(previous->frame.id,current->frame.id)&&
               p.schedule50.hasActiveSlot()&&ws.hasGpu&&!ws.busy&&
               ws.ready!=current->frame.id&&ws.rejected!=current->frame.id){
                worker.start({previous,current,p.cutoff,nullptr,0,epoch,p.activePhase,p.schedule50.cursor,p.cameraWarpAllowed});
                s.count([](Metrics& m){++m.jobs;});
                ws.busy=true;ws.activeId=current->frame.id;ws.activeEpoch=epoch;ws.activeSlot=p.schedule50.cursor;ws.ready=0;ws.rejected=0;
            }
            if(p.a29&&s.newer())s.count([](Metrics& m){++m.bufferedWaits;});
            bool wasMid=p.mid;
            Us actionTime=nowUs();
            Kind kind=Kind::wait;
            if(s.cfg.priority40){
                // A published phase must match before the scheduler can authorize a draw.
                const bool mismatch=ws.ready&&(ws.resultId!=ws.ready||
                    (p.alpha50&&ws.resultSlot!=p.schedule50.cursor));
                auto ev=sync.evaluate(p,actionTime,epoch,s.newer(),mismatch?0:ws.ready,
                    mismatch?ws.ready:ws.rejected,ws.resultEpoch,ws.busy,ws.activeId,ws.activeEpoch);
                ready=ev.cancelWorker||!p.mid||ws.resultId!=ws.ready||(p.alpha50&&ws.resultSlot!=p.schedule50.cursor)||ws.resultEpoch!=epoch?0:ws.ready;
                if(ev.preempted)++s.audit.preempted;
                if(ev.cancelWorker){
                    worker.cancel(); // discard publication only, drain submitted work
                    if(slots&&ev.dropReason)slots->drop(ev.dropReason);
                }
                if(ev.dropKind!=SyncDropKind::none){
                    const bool earlyReject=(ev.dropKind==SyncDropKind::rejected);
                    const bool lostCredit=(ev.dropKind==SyncDropKind::creditTimeout);
                    const bool countDrop=(ev.dropKind==SyncDropKind::rejected||ev.dropKind==SyncDropKind::creditTimeout||ev.dropKind==SyncDropKind::cutoff);
                    s.count([&](Metrics& m){
                        m.sync=sync.counters;
                        if(countDrop){
                            if(earlyReject)++m.cancelReject;
                            else ++m.cancelCutoff;
                            if(earlyReject)++m.earlyMidReject;
                            else ++m.late;
                            m.midLostCredit+=lostCredit;
                        }
                    });
                }
                kind=ev.action;
            }else{
                wasMid=p.mid;
                bool earlyReject=wasMid&&completion.rejected==p.pending.id&&actionTime<p.cutoff;
                kind=p.action(actionTime,ready,completion.rejected);
                if(wasMid&&!p.mid){
                    if(slots)slots->drop(earlyReject?"rejected":p.creditMissing?"credit_timeout":"cutoff");
                    worker.cancel();
                    s.count([&](Metrics& m){
                        if(earlyReject)++m.cancelReject;
                        else ++m.cancelCutoff;
                        if(earlyReject)++m.earlyMidReject;
                        else ++m.late;
                        m.midLostCredit+=p.creditMissing;
                    });
                }
            }
            if(kind==Kind::expired){
                s.terminal(current,Outcome::expired,actionTime);
                if(slots)slots->finish("expired");
                s.count([&](Metrics& m){if(s.cfg.priority40)m.sync=sync.counters;++m.stale;++m.expiredReal;});current.reset();
            }else if(kind==Kind::mid||kind==Kind::real){
                bool mid=kind==Kind::mid;
                if(mid)require(previous&&p.pairMatches(previous->frame.id,current->frame.id),"Obsolete midpoint");
                auto* texture=mid?(s.cfg.alpha50?worker.resultTexture(ws.resultSlot):worker.gpu->result.get()):current->tex.get();
                Us submit=0;
                const float drawPhase=p.activePhase;
                auto drawStart=nowUs();
                const uint64_t phaseSlot=mid?std::clamp<uint64_t>(ws.resultSlot?ws.resultSlot:1u,1u,3u):0u;
                const uint64_t uniqueFrameId=mid?(current->frame.id*4u-(4u-phaseSlot)):(current->frame.id*4u);
                auto result=display.draw(texture,uniqueFrameId,mid?p.cutoff:p.expiry,submit,
                                         p.realDue+p.minMidGap,epoch);
                auto end=nowUs();
                if(!s.cfg.priority40&&(result==Draw::ok||(!p.a29&&result==Draw::drawing)))p.samplePresent(end-drawStart,end);
                if(p.a29)s.count([&](Metrics& m){
                    (mid?m.midDelay:m.realDelay).add((drawStart-(mid?p.midDue:p.realDue))/1e3);
                });
                if(slots)slots->draw(mid,result,submit,end,p.afterMid);
                bool paired=false;
                bool retryLimitDrop=false;
                if(s.cfg.priority40){
                    auto dr=sync.recordDraw(p,kind,result,drawStart,end);
                    paired=dr.paired;
                    retryLimitDrop=dr.retryLimitDrop;
                }else{
                    paired=!mid&&p.afterMid;
                    p.result(kind,result,end);
                    retryLimitDrop=p.a29&&mid&&result==Draw::drawing&&!p.mid;
                }
                if(retryLimitDrop){
                    worker.cancel();
                    if(slots)slots->drop("retry_limit");
                    s.count([&](Metrics& m){if(s.cfg.priority40)m.sync=sync.counters;++m.midRetryDrops;++m.late;});
                    continue;
                }
                if(result==Draw::ok){
                    if(!mid)s.terminal(current,Outcome::shown,end);
                    lastSuccess=end;
                    auto source=mid?previous->frame.source+Us((current->frame.source-previous->frame.source)*double(drawPhase)):current->frame.source;
                    s.count([&](Metrics& m){
                        if(s.cfg.priority40)m.sync=sync.counters;
                        if(s.cfg.alpha50){m.requestedMultiplier=multiplierFactor(p.requestedMultiplier);m.effectiveMultiplier=p.effectiveMultiplier+1;if(mid)m.lastPhase=drawPhase;m.lastRejectReason=p.lastRejectReason;}
                        if(mid){++m.mid;m.midAge.add((end-source)/1e3);}
                        else{++m.real;m.paired+=paired;m.realAge.add((end-source)/1e3);}
                        if(m.last){
                            Us gap=end-m.last;
                            m.gap.add(gap/1e3);
                            m.frameIntervals.addUs(gap);
                            ++m.gaps[gap<8000?0:gap<12000?1:gap<17000?2:gap<34000?3:4];
                            m.gap50+=gap>=50000;m.gap100+=gap>=100000;
                            if(gap<minPresentGap(m.hz)){
                                if(mid)++m.shortToMid;else ++m.shortToReal;
                            }
                        }
                        m.last=end;
                    });
                    if((s.cfg.stability41||s.cfg.alpha50)&&mid){worker.cancel();ready=0;} // consumed result, no late-GPU count
                    if(mid&&display.trace&&display.trace->rows.size()<Trace::limit&&!s.newer())
                        display.trace->content.submit(g,previous->tex.get(),current->tex.get(),texture,
                            uniqueFrameId,nowUs());
                    // Collect fresh worker and capture state before launching the next phase.
                    if(mid&&p.alpha50&&p.mid)continue;
                    bool clockFallback=!current->frame.trusted||p.skip==Skip::clock;
                    if(!mid)previous=std::move(current);
                    s.state(p.enabled&&clockFallback?L"Real only  /  checking capture clock":
                        p.enabled&&p.skip==Skip::budget?L"Real priority  /  GPU budget":
                        p.enabled&&p.skip==Skip::credit?L"Real priority  /  output busy":
                        p.enabled&&p.skip==Skip::pacing?L"Real priority  /  pacing guard":
                        p.enabled&&p.skip==Skip::presentPressure?L"Real priority  /  slow output":
                        p.enabled?L"Active  /  adaptive FG":
                        s.cfg.mode==Mode::realDiagnostic?L"Active  /  real diagnostic":s.cfg.mode==Mode::real?L"Active  /  real only":L"Real only  /  refresh below X2 target");
                }else if(result==Draw::late){
                    s.count([&](Metrics& m){if(s.cfg.priority40)m.sync=sync.counters;if(mid){++m.late;++m.cancelLate;}else{++m.stale;++m.lateReal;}});
                    if(mid)worker.cancel();else{s.terminal(current,Outcome::late,end);current.reset();}
                    continue;
                }
            }
        }
        // Event notifications coalesce. Consume any waiting successor now
        // instead of sleeping for an event already spent on the active real.
        if(p.a29&&(s.cfg.priority40?sync.acceptsCapture(p):p.acceptsCapture())&&s.newer())continue;
        const bool credit=p.creditMissing;
        const Us waitBegin=slots?nowUs():0;
        display.grant.wait(s,p,display.latency.get(),timer.get(),ready,s.cfg.priority40?&sync:nullptr);
        if(slots)slots->waited(p,waitBegin,nowUs(),credit);
    }
    if(s.cfg.priority40){
        sync.onStop(p.mid);
        s.count([&](Metrics& m){m.sync=sync.counters;if(p.mid)++m.cancelStop;});
    }else if(p.a29&&p.mid)s.count([](Metrics& m){++m.cancelStop;});
    s.terminal(current,Outcome::stopped,nowUs());
    display.grant.cancelWait(s);worker.cancel();p.stop();display.hide();hud.hide();
    auto end=nowUs();
    if(p.a2)report("a2_early_probes=",earlyProbes);
    if(p.a21)report("a21_deadline_clamps=",guardClamps);
    if(p.a22)report("a22_deadline_clamps=",guardClamps," a22_balanced_adjustments=",balancedShifts);
    if(p.a23)report("a23_spike_probes=",spikeProbes," a27_bounded_probes=",boundedProbes);
    if(s.cfg.stability41)report("recommended_stable_cap=",s.snapshot().recommendedCap," external_game_cap=manual");
    if(end>lastReport)intervalLog(Sample(s.snapshot(),lastReportMetrics,end-lastReport),s.hud.load());
}

void runSession(Session& s){
    auto start=nowUs();
    require(capture::GraphicsCaptureSession::IsSupported(),"Windows Graphics Capture unavailable");
    require(exists(s.cfg.target),"Source no longer available");
    auto factory=winrt::get_activation_factory<capture::GraphicsCaptureItem,IGraphicsCaptureItemInterop>();
    capture::GraphicsCaptureItem item{nullptr};
    hr(factory->CreateForWindow(s.cfg.target.hwnd,winrt::guid_of<capture::GraphicsCaptureItem>(),winrt::put_abi(item)),
       "Select capture window");
    auto size=item.Size();
    require(size.Width>=64&&size.Height>=64&&size.Width<=3840&&size.Height<=2160,"Use a 64x64 to 3840x2160 SDR window");
    Graphics g;
    g.w=size.Width;g.h=size.Height;g.open(s.cfg);
    if(auto dx=g.dev.try_as<IDXGIDevice>()){
        INT origPrio=0;
        if(SUCCEEDED(dx->GetGPUThreadPriority(&origPrio)))s.gpuPriority.recordOriginal(origPrio);
    }
    struct GpuPriorityRestorer {
        Session& s;
        Graphics& g;
        ~GpuPriorityRestorer(){
            if(!s.cfg.alpha50)return;
            if(auto dx=g.dev.try_as<IDXGIDevice>()){
                std::lock_guard priorityLock(s.priorityMutex);
                if(!s.gpuPriority.restore([&](int orig){return SUCCEEDED(dx->SetGPUThreadPriority(orig));})){
                    report("gpu_priority_guard_restore_failed=1 applied=",s.gpuPriority.appliedDxgiPriority,
                           " retries=",s.gpuPriority.restoreRetries);
                }
                s.count([&](Metrics& m){m.gpuPriorityState=s.gpuPriority.appliedState;});
            }
        }
    } priorityGuard{s,g};
    HMONITOR mon=MonitorFromWindow(s.cfg.target.hwnd,MONITOR_DEFAULTTONEAREST);
    unsigned hz=refresh(mon);
    bool automatic=s.cfg.cap==0;
    s.cfg.explicitCap=!automatic;
    // Keep the 3.1 timestamp lead tolerance. A full-Hz clock here would
    // reject valid WGC stamps leading QPC by 4-6 ms at 144 Hz.
    if(s.cfg.mode==Mode::realDiagnostic)s.cfg.cap=autoCap(hz?hz:120);
    else if(automatic)s.cfg.cap=autoCap(hz?hz:120);
    s.count([&](Metrics& m){m.hz=hz;m.frameBytes=uint64_t(g.w)*g.h*4;});
    report(QWFG_VERSION_STR " start unix_s=",std::chrono::system_clock::to_time_t(std::chrono::system_clock::now()),
        " adapter=",winrt::to_string(s.cfg.adapter)," dimensions=",g.w,"x",g.h,
        " frame_payload_bytes=",uint64_t(g.w)*g.h*4," cap=",s.cfg.cap," automatic=",automatic," explicit_cap=",s.cfg.explicitCap," hz=",hz," mode=",s.cfg.mode==Mode::x2?"X2":s.cfg.mode==Mode::preview?"preview":
        s.cfg.mode==Mode::realDiagnostic?"real_diagnostic":s.cfg.mode==Mode::real?"real_only":"capture_only"," qpc_hz=",qpcFrequency()," wgc_tick_ns=100");
    logRefresh(mon);
    report("priority40=",s.cfg.priority40," explicit_cap=",s.cfg.explicitCap," source_cap_disabled=",s.cfg.mode==Mode::realDiagnostic," stability41=",s.cfg.stability41," game_cap_control=manual");
    report("trace_requested=",s.cfg.trace," worker_phases_requested=",s.cfg.workerPhases,
           " game_fps=unknown scanout=unknown");
    Worker worker(s,g);
    if((s.cfg.mode==Mode::x2||s.cfg.mode==Mode::preview)&&doubleRate(s.cfg.cap,hz)){
        worker.gpu=std::make_unique<Interop>();
        worker.gpu->open(g,s.cfg);
        s.count([&](Metrics& m){
            m.work=worker.gpu->vk.work;m.reduced=worker.gpu->vk.reduced;m.activeHalf=worker.gpu->vk.activeHalf;
            m.requestedMultiplier=multiplierFactor(s.cfg.multiplier);
            m.qwEngineActive=worker.gpu->vk.useQwEngine;
            m.qwEngineFailed=s.cfg.alpha50&&!worker.gpu->vk.useQwEngine;
        });
    }
    if(!s.running())return;
    Output display(s,g);
    if(s.cfg.mode!=Mode::captureOnly)display.open(mon);
    // Explicit wake before joins, including constructor or pump failure.
    std::thread producer,compute,completion;
    auto finish=[&]{
        s.stop.set();display.hide();
        if(auto dx=g.dev.try_as<IDXGIDevice>()){
            std::lock_guard priorityLock(s.priorityMutex);
            if(!s.gpuPriority.restore([&](int orig){return SUCCEEDED(dx->SetGPUThreadPriority(orig));})){
                report("gpu_priority_shutdown_restore_failed=1 applied=",s.gpuPriority.appliedDxgiPriority,
                       " retries=",s.gpuPriority.restoreRetries);
            }
            s.count([&](Metrics& m){m.gpuPriorityState=s.gpuPriority.appliedState;});
        }
        if(producer.joinable())producer.join();
        if(compute.joinable())compute.join();
        if(completion.joinable()){
            worker.completions.close();
            completion.join();
        }
        if(s.cfg.priority40){
            s.clearBuffer(true);
            s.audit.close(nowUs());
            std::lock_guard guard(logMutex);
            s.audit.write(file,start);
        }
        summary(s,start,"session");
        if(display.trace){
            display.trace->content.poll(g,nowUs(),true); // never wait for a final sample
            worker.collect(nullptr,0,&display.trace->phase);
            display.trace->phase.finish("stop");
            s.traceWritten=true;
            s.filesOK=false;
            s.filesOK=display.trace->save();
        }
    };
    try{
        if(worker.gpu&&s.cfg.pipeline29)
            completion=std::thread([&]{s.protect([&]{worker.drain();});});
        if(worker.gpu)compute=std::thread([&]{s.protect([&]{worker.loop();});});
        producer=std::thread([&]{s.protect([&]{captureLoop(s,g,item);});});
        pump(s,g,worker,display,hz);
    }catch(...){finish();throw;}
    finish();
}

void warpTest(unsigned width,unsigned height){
    Metrics a,b;
    b.real=8;b.mid=4;b.captured=12;b.accepted=10;b.flow.add(4);
    a=b;a.real+=60;a.mid+=30;a.captured+=68;a.accepted+=65;a.flow.add(2);
    a.workerSubmitted.add(3);++a.earlyMidReject;++a.workerPreSubmitAbort;
    a.requestCost.add(4);a.requestBudget.add(5);++a.budgetProbes;++a.skip[size_t(Skip::presentPressure)];
    a.frameBytes=1048576;
    a.copyCall.add(1);a.inputCopies+=2;a.outputFlush.add(1);a.backcopy.add(1);
    ++a.inputAvoided;++a.backAvoided;++a.cacheReuseAfterCancel;
    ++a.skip[size_t(Skip::pacing)];a.paceDelayed+=2;++a.shortToMid;a.shortToReal+=3;
    a.reduced=true;a.activeHalf=true;a.work=reducedSize(1920,1080);
    a.down.add(0.25);a.engine.add(1.5);a.up.add(0.25);
    a.paired=29;a.busy=3;a.replaced=4;a.abandoned=2;a.deadlineMisses=1;
    a.fence.add(3);a.sourceInterval.add(16);a.overwriteAge.add(5);
    b.gap50=1;a.gap50=4;a.gap100=1;a.gpuHolds=2;a.requestHolds=3;a.estimateSkips=4;a.windowSkips=5;
    Sample interval(a,b,1000000);
    require(interval.gap50==3&&interval.gap100==1&&interval.gpuHolds==2&&interval.requestHolds==3&&
            interval.estimateSkips==4&&interval.windowSkips==5,"Pipeline diagnostics delta");
    require(interval.pairedPct==2900./60&&interval.busy==3&&interval.mailbox==4&&
            interval.replace==2&&interval.deadlineMisses==1&&interval.fence==3&&
            interval.sourceInterval==16&&interval.overwriteAge==5,"Capture and Present deltas");
    require(interval.reduced&&interval.work.w==960&&interval.work.h==540&&
            interval.down==0.25&&interval.engine==1.5&&interval.up==0.25,"Reduced timing delta failed");
    require(interval.real==60&&interval.mid==30&&interval.capture==68&&interval.accepted==65&&
            interval.coverage==50&&interval.gpu==2&&interval.worker==-1&&interval.submitted==3&&
            interval.earlyReject==1&&interval.preSubmitAbort==1&&
            interval.requestCost==4&&interval.requestBudget==5&&interval.presentPressure==1&&interval.budgetProbes==1&&
            interval.copies.total()==5&&interval.logicalCopyMiBs==5&&interval.avoided==2&&interval.reused==1&&
            interval.paceSkip==1&&interval.paceDelayed==2&&interval.shortToMid==1&&interval.shortToReal==3,
            "Interval delta failed");
    Graphics g;g.w=width;g.h=height;
    hr(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        nullptr,0,D3D11_SDK_VERSION,g.dev.put(),nullptr,g.ctx.put()),"WARP device");
    g.ctx.as<ID3D11Multithread>()->SetMultithreadProtected(TRUE);
    auto src=g.texture();
    std::vector<uint32_t> pattern(g.w*g.h);
    for(unsigned i=0;i<pattern.size();i++)pattern[i]=0xff000000|(i*7919&0x00ffffff);
    g.ctx->UpdateSubresource(src.get(),0,nullptr,pattern.data(),g.w*4,0);
    CapturePool pool(g);
    CopyTiming cost;
    require(!pool.publish(src.get(),{},cost,nowUs()-1)&&cost.expired,"Expired copy submitted");
    cost={};
    std::array<Real,6> held;
    for(unsigned i=0;i<6;++i)held[i]=pool.publish(src.get(),{i+1,100,100},cost,INT64_MAX);
    cost={};
    require(!pool.publish(src.get(),{},cost,INT64_MAX)&&cost.leased==6&&!cost.pending,
            "Leased pool pressure");
    // Offline-only WARP readback verifies the same bounded capture copy.
    D3D11_TEXTURE2D_DESC d{};src->GetDesc(&d);
    d.Usage=D3D11_USAGE_STAGING;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    com_ptr<ID3D11Texture2D> staging;
    hr(g.dev->CreateTexture2D(&d,nullptr,staging.put()),"WARP staging");
    g.ctx->CopyResource(staging.get(),held[0]->tex.get());
    D3D11_MAPPED_SUBRESOURCE view{};
    hr(g.ctx->Map(staging.get(),0,D3D11_MAP_READ,0,&view),"WARP map");
    bool same=true;
    for(unsigned y=0;y<g.h;++y)same&=!memcmp(static_cast<char*>(view.pData)+view.RowPitch*y,
        pattern.data()+y*g.w,4*g.w);
    g.ctx->Unmap(staging.get(),0);
    require(same,"Capture copy mismatch");
    Trace trace;
    auto marked=g.texture();
    for(Id token:{Id(31),Id(32)}){
        g.ctx->CopyResource(marked.get(),held[0]->tex.get());
        trace.marker.put(g,marked.get(),token);
        g.ctx->CopyResource(staging.get(),marked.get());
        hr(g.ctx->Map(staging.get(),0,D3D11_MAP_READ,0,&view),"WARP marker map");
        for(unsigned y=0;y<g.h;++y){
            auto row=reinterpret_cast<const uint32_t*>(static_cast<char*>(view.pData)+view.RowPitch*y);
            for(unsigned x=0;x<g.w;++x){
                unsigned u=x-(g.w-markWidth)/2,v=y-(g.h-markHeight-8);
                auto expected=u<markWidth&&v<markHeight?markerPixel(token,u,v):pattern[y*g.w+x];
                same&=row[x]==expected;
            }
        }
        g.ctx->Unmap(staging.get(),0);
        require(same,"WARP trace marker extent or contents");
    }
    trace.record(nullptr,31,100,101,DXGI_ERROR_WAS_STILL_DRAWING);
    trace.rows.push_back({102,104,31,S_OK,S_OK,S_OK,7,true});
    trace.rows.back().stats.PresentCount=7;trace.rows.back().match=31;
    std::ostringstream csv;trace.csv(csv);
    auto data=csv.str();
    require(data.rfind("chain_token,qpc_hz,",0)==0&&data.find(",16,FG,31,")!=std::string::npos&&
            data.find(",0,,,,,,,\n")!=std::string::npos&&
            data.find(",1,0,7,0,7,0,0,31")!=std::string::npos,"Trace attempt or ID fields");
    report("WARP trace capture/FG marker and CSV passed");
    auto& probe=trace.content;
    probe.open(g);
    require(probe.enabled,"WARP content probe resources");
    auto imageA=g.texture(), imageB=g.texture(), imageG=g.texture();
    std::vector<uint32_t> colorPixels(g.w*g.h,0xff000000u);
    auto uploadSolid=[&](ID3D11Texture2D* dst,uint32_t color){
        std::fill(colorPixels.begin(),colorPixels.end(),color);
        g.ctx->UpdateSubresource(dst,0,nullptr,colorPixels.data(),g.w*4,0);
    };
    uploadSolid(imageA.get(),0xff000000u);
    uploadSolid(imageB.get(),0xffc8c8c8u);
    uploadSolid(imageG.get(),0xff646464u);
    auto readSample=[&](ID3D11Texture2D* gen,Id token,size_t expected){
        auto t=nowUs()+Us(expected)*ContentProbe::interval;
        probe.submit(g,imageA.get(),imageB.get(),gen,token,t);
        require(probe.pending==token,"WARP content probe request");
        g.ctx->Flush(); // test only; the live probe never flushes
        auto until=nowUs()+2000000;
        while(probe.pending&&nowUs()<until){probe.poll(g,nowUs(),true);if(probe.pending)Sleep(1);}
        require(probe.rows.size()==expected&&probe.rows.back().token==token,"WARP content probe completion");
        return probe.rows.back().stats;
    };
    auto mixed=readSample(imageG.get(),31,1);
    require(mixed.pixels==ContentProbe::tiles*ContentProbe::tile*ContentProbe::tile&&
            mixed.mean(mixed.ab)==200&&mixed.mean(mixed.ag)==100&&mixed.mean(mixed.bg)==100&&
            std::string_view(mixed.category())=="distinct_sample","WARP content difference");
    auto endpoint=readSample(imageA.get(),33,2);
    require(endpoint.ag==0&&endpoint.mean(endpoint.bg)==200&&
            std::string_view(endpoint.category())=="near_endpoint_sample","WARP endpoint classification");
    report("WARP sparse content sample, exact token and endpoint passed");
    // Exercise the GUI log lifecycle twice in a private test directory.
    // The independent ZIP test covers decoding. Here check the actual
    // WARP payloads and isolation across two starts in the same process.
    auto root=archive::reserve(std::filesystem::temp_directory_path());
    beginSessionLog(root);
    auto first=sessionFolder;first+=".zip";
    report("warp_session_one");
    endSessionLog(true,trace.save());
    beginSessionLog(root);
    auto second=sessionFolder;second+=".zip";
    report("warp_session_two");
    endSessionLog(false,true);
    auto full=archive::read(first,archive::maxPayload);
    auto plain=archive::read(second,archive::maxPayload);
    require(first!=second&&full.find("warp_session_one")!=std::string::npos&&
            full.find("distinct_sample")!=std::string::npos&&
            full.find("budget_reason")!=std::string::npos&&full.find("present_hr")!=std::string::npos&&
            plain.find("warp_session_two")!=std::string::npos&&plain.find("warp_session_one")==std::string::npos&&
            plain.find(".csv")==std::string::npos,"WARP session ZIP contents");
    std::filesystem::remove(first);std::filesystem::remove(second);std::filesystem::remove(root);
    report("WARP trace, phase, content and session log isolation passed");
    held[0].reset();
    require(bool(pool.publish(src.get(),{},cost,INT64_MAX)),"Completed slot was not recycled");
    // Two independent WARP devices exercise the actual NT-handle and
    // keyed output consumer. No physical D3D11/Vulkan interop is implied.
    com_ptr<ID3D11Device> peer;
    com_ptr<ID3D11DeviceContext> other;
    hr(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        nullptr,0,D3D11_SDK_VERSION,peer.put(),nullptr,other.put()),"Second WARP device");
    D3D11_TEXTURE2D_DESC sd{};src->GetDesc(&sd);
    sd.MiscFlags=D3D11_RESOURCE_MISC_SHARED_NTHANDLE|D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
    sd.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
    com_ptr<ID3D11Texture2D> shared,remote;
    hr(g.dev->CreateTexture2D(&sd,nullptr,shared.put()),"WARP keyed texture");
    HANDLE raw=nullptr;
    hr(shared.as<IDXGIResource1>()->CreateSharedHandle(nullptr,
        DXGI_SHARED_RESOURCE_READ|DXGI_SHARED_RESOURCE_WRITE,nullptr,&raw),"WARP share");
    winrt::handle nt(raw);
    hr(peer.as<ID3D11Device1>()->OpenSharedResource1(nt.get(),__uuidof(ID3D11Texture2D),remote.put_void()),"WARP open");
    auto writer=shared.as<IDXGIKeyedMutex>(),reader=remote.as<IDXGIKeyedMutex>();
    com_ptr<ID3D11Texture2D> destination,verify;
    src->GetDesc(&sd);
    hr(peer->CreateTexture2D(&sd,nullptr,destination.put()),"WARP private result");
    hr(peer->CreateTexture2D(&d,nullptr,verify.put()),"WARP result readback");
    for(int pass=0;pass<2;++pass){
        require(writer->AcquireSync(0,1000)==S_OK,"WARP key 0");
        g.ctx->CopyResource(shared.get(),src.get());g.ctx->Flush();
        hr(writer->ReleaseSync(1),"WARP release 1");
        require(reader->AcquireSync(1,1000)==S_OK,"WARP key 1");
        WorkerPhases phases;
        // Exercise the checked copy gate on the canceled pass as well as
        // the original helper. Rejecting the copy must still return key 0.
        auto copied=pass?consumeOutputChecked(other.get(),reader.get(),&phases,[]{return false;}):
            consumeOutput(other.get(),destination.get(),remote.get(),reader.get(),&phases);
        require((copied>=0)==(pass==0)&&phases.outputFlush==copied&&
                (phases.outputCopy>=0)==(pass==0)&&phases.outputRelease>=0,"Keyed output copy/drain phases");
        // Replacing the shared bytes must not change the private result.
        if(!pass){
            std::vector<uint32_t> blank(pattern.size());
            g.ctx->UpdateSubresource(src.get(),0,nullptr,blank.data(),g.w*4,0);
        }
    }
    other->CopyResource(verify.get(),destination.get());
    hr(other->Map(verify.get(),0,D3D11_MAP_READ,0,&view),"WARP result map");
    for(unsigned y=0;y<g.h;++y)same&=!memcmp(static_cast<char*>(view.pData)+view.RowPitch*y,
        pattern.data()+y*g.w,4*g.w);
    other->Unmap(verify.get(),0);
    require(same,"Keyed output stale or overwritten");
    report("WARP two-device keyed output and cancellation passed");
    // A canceled input transaction has written B and returned key 0, but
    // never submitted interpolation. The next reader acquires key 0 and
    // sees those exact bytes without a second copy into the shared image.
    auto changed=pattern;
    for(auto& pixel:changed)pixel^=0x00ffffffu;
    g.ctx->UpdateSubresource(src.get(),0,nullptr,changed.data(),g.w*4,0);
    require(writer->AcquireSync(0,1000)==S_OK,"WARP cancelled input key 0");
    g.ctx->CopyResource(shared.get(),src.get());g.ctx->Flush();
    hr(writer->ReleaseSync(0),"WARP retain cancelled input");
    require(reader->AcquireSync(0,1000)==S_OK,"WARP reuse cancelled input key 0");
    require(consumeOutput(other.get(),destination.get(),remote.get(),reader.get())>=0,"WARP reuse copy");
    other->CopyResource(verify.get(),destination.get());
    hr(other->Map(verify.get(),0,D3D11_MAP_READ,0,&view),"WARP reused input map");
    same=true;
    for(unsigned y=0;y<g.h;++y)same&=!memcmp(static_cast<char*>(view.pData)+view.RowPitch*y,
        changed.data()+y*g.w,4*g.w);
    other->Unmap(verify.get(),0);
    require(same,"Cancelled input contents not preserved");
    report("WARP cancelled input key-0 reuse and payload deltas passed");
    Session session(Config{});
    Plan p(60,144,true);
    Event credit;
    Grant grant;
    p.pending.id=1;p.expiry=nowUs()+50000;
    p.result(Kind::real,Draw::credit,nowUs());grant.miss(session,false);
    credit.set();session.wake.set();
    grant.wait(session,p,credit.h.get(),nullptr);
    require(grant.held&&!p.creditMissing&&!credit.signaled()&&!session.wake.signaled(),
            "Simultaneous producer and grant not serviced");
    // A retry with an existing credit must not consume another signal.
    credit.set();
    require(grant.acquire(credit.h.get())&&credit.signaled(),"Consumed grant twice");
    grant.held=false;
    p.result(Kind::mid,Draw::credit,nowUs());grant.miss(session,true);
    session.wake.set();
    grant.wait(session,p,credit.h.get(),nullptr);
    require(!grant.held&&p.creditMissing,"Fabricated credit");
    credit.set();
    grant.wait(session,p,credit.h.get(),nullptr);
    auto m=session.snapshot();
    require(grant.held&&!p.creditMissing&&!credit.signaled()&&m.creditProbe==1&&
            m.creditReal.n==1&&m.creditMid.n==1&&m.noCredit==2,"Grant accounting failed");
    grant.held=false;p.creditMissing=true;
    session.stop.set();session.wake.set();credit.set();
    grant.wait(session,p,credit.h.get(),nullptr);
    require(!grant.held&&p.creditMissing&&credit.signaled(),"Stop lost priority");
    Config config{};
    config.cap=72;config.pipeline29=true;
    Session buffered(config);
    auto epoch=buffered.focusEpoch.load();
    buffered.buffer.push(held[1],nowUs());
    buffered.buffer.push(held[2],nowUs());
    buffered.mailboxFull=true;
    require(buffered.newer()&&buffered.ticketValid(epoch),"Successor canceled active ticket");
    ++buffered.focusEpoch;
    require(!buffered.ticketValid(epoch),"Focus change retained old ticket");
    buffered.clearBuffer();
    require(!buffered.newer()&&!buffered.take(),"Lease survived focus reset");
    Plan pipeline(72,144,true,true,false,false,false,false,true,true,true,true);
    Grant pending;
    Event available;
    const Us t=nowUs();
    pipeline.last={1,t-pipeline.step,t-pipeline.step};
    pipeline.lastRealPresent=t-pipeline.step;
    require(!pending.acquire(available.h.get())&&pipeline.take({2,t,t},t,true)==Admission::generate,
            "Missing launch credit blocked optional work");
    pipeline.result(Kind::mid,Draw::credit,t);
    pending.miss(buffered,true);
    buffered.wake.set();available.set();
    pending.wait(buffered,pipeline,available.h.get(),nullptr);
    require(pending.held&&!pipeline.creditMissing&&!available.signaled(),"Concurrent credit lost");
    report("WARP copy, bounded pool and simulated credit passed");
}
