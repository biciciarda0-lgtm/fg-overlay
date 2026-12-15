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
    void wait(Session& s,Plan& p,HANDLE credit,HANDLE timer,Id ready=0){
        auto us=p.sleep(nowUs(),ready);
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
        p.grant();
        Us end=nowUs();
        s.count([&](Metrics& m){
            m.creditProbe+=!direct;
            if(since)(waitingMid?m.creditMid:m.creditReal).add((end-since)/1e3);
        });
        since=0;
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
            trace=std::make_unique<Trace>();
            trace->content.open(g,!s.cfg.marker);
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
    Draw draw(ID3D11Texture2D* src,Id token,Us deadline,Us& submit){
        auto fresh=[&]{return s.running()&&focused(s.cfg.target)&&!s.newer()&&copyBudget(nowUs(),deadline);};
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
            com_ptr<ID3D11Texture2D> back;
            hr(chain->GetBuffer(0,__uuidof(ID3D11Texture2D),back.put_void()),"Swap buffer");
            if(!fresh())return abandonBeforeCopy();
            CopyTiming copyTiming;
            bool copied=false;
            {
                ContextGuard guard(mt.get(),copyTiming);
                if(copyBudget(guard.entered,deadline)&&s.running()){
                    g.ctx->CopyResource(back.get(),src);
                    if(trace&&s.cfg.marker)trace->marker.put(g,back.get(),token);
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
        s.count([&](Metrics& m){m.present.add(qpcUs(end-t,qpcFrequency())/1e3);});
        if(rc==DXGI_ERROR_WAS_STILL_DRAWING){
            s.count([](Metrics& m){++m.drawing;});return Draw::drawing;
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
        wchar_t value[1024]{};GetWindowTextW(h,value,1024);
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
        value<<L"QWFG  |  Submitted/s  "<<fmt(sample.real+sample.mid)<<L"\n"
             <<L"Capture submits/s "<<fmt(sample.real)<<L"  +  FG/s "<<fmt(sample.mid)<<L"\n"
             <<L"WGC/s "<<fmt(sample.capture)<<L"  |  Accepted/s "<<fmt(sample.accepted)<<L"\n"
             <<L"Game FPS N/A  |  Scanout N/A  |  GPU "<<fmt(sample.gpu)<<L" ms";
        if(requested==2)value<<L"\nWorker "<<fmt(sample.submitted)<<L" ms   Copy "<<fmt(sample.copy)
            <<L" ms\nPresent "<<fmt(sample.present)<<L" ms   Credit "<<fmt(sample.credit)
            <<L" ms\nPresent gap "<<fmt(sample.gap)<<L" ms\nJobs "<<sample.jobs<<L"  Late "<<sample.late
            <<L"  Replace "<<sample.replace<<L"\nEarly reject "<<sample.earlyReject<<L"  Abort "<<sample.preSubmitAbort<<L"\nBudget skips "<<sample.budget<<L"  No credit "<<sample.noCredit
            <<L"\nPresent pressure "<<sample.presentPressure<<L"  Probes "<<sample.budgetProbes
            <<L"\nRates are not game FPS  |  HUD: "<<(s.hudPlain?L"F10":L"Ctrl+Shift+F10");
        RECT r{};
        if(FAILED(DwmGetWindowAttribute(s.cfg.target.hwnd,DWMWA_EXTENDED_FRAME_BOUNDS,&r,sizeof(r)))&&
           !GetWindowRect(s.cfg.target.hwnd,&r))return;
        int width=std::min<int>(340,r.right-r.left),height=requested==2?240:89;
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
    Plan p(s.cfg.cap,hz,worker.gpu!=nullptr,true,s.cfg.stable,s.cfg.fastBudget,s.cfg.guardedCadence,s.cfg.balancedCadence,s.cfg.stutterRecovery,s.cfg.clockRecovery);
    auto* slots=display.trace?&display.trace->phase:nullptr;
    report("x2_timing=",p.clockRecovery?"qw_clock":p.a23?"stutter_alpha23":p.a22?"balanced_alpha22":p.a21?"cadence_alpha21":p.a2?"adaptive_alpha2":p.stable?"stable_alpha11":p.enabled?"legacy":"off",
           " phase_limit_us=",p.stable?RealPhase::limit:0," physical_scanout=unknown");
    unsigned earlyProbes=0,guardClamps=0,balancedShifts=0,spikeProbes=0;
    Real previous,current;
    winrt::handle timer(CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS));
    Us start=nowUs(),lastReport=start,lastSuccess=0,nextCheck=0,lastHud=start;
    Metrics lastReportMetrics=s.snapshot(),lastHudMetrics=lastReportMetrics;
    Hud hud;
    unsigned hudMode=0;
    bool active=false;
    Us validFrom=0;
    auto resetFocus=[&](){
        if(slots)slots->focus();
        display.grant.cancelWait(s);
        worker.cancel();validFrom=nowUs();display.hide();hud.hide();p.reset();previous.reset();current.reset();s.take();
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
        auto next=s.take();
        if(next&&!inFocusEpoch(next->frame,validFrom)){
            next.reset();s.count([](Metrics& m){++m.stale;++m.preFocus;});
        }
        auto completion=worker.poll(p,now,slots);
        Id ready=completion.ready;
        if(next&&!show){
            s.state(L"Capture only  /  no presentation");continue;
        }
        if(next){
            bool free=worker.available(p,nowUs(),slots);
            Us admission=nowUs();
            bool replacing=p.pending.id!=0;
            bool expired=admission>=p.expiry,missing=p.creditMissing;
            bool hadMid=p.mid,sentMid=p.afterMid;
            auto decision=p.take(next->frame,admission,free);
            if(decision==Admission::generate&&!display.grant.acquire(display.latency.get())){
                p.deferForCredit(nowUs());
                display.grant.miss(s,false);
                decision=Admission::pressure;
            }
            if(decision!=Admission::stale){
                if(p.guardAdvance>0)++guardClamps;
                if(p.balancedShift!=0)++balancedShifts;
                if(decision==Admission::generate&&std::string_view(p.decision.reason)=="spike_probe")++spikeProbes;
                if(decision==Admission::generate&&std::string_view(p.decision.reason)=="early_probe")++earlyProbes;
                if(slots)slots->begin(p,admission,decision);
                if(replacing)worker.cancel();
                current=next;
                if(decision==Admission::generate)
                    worker.start({previous,current,p.cutoff});
            }
            s.count([&](Metrics& m){
                m.pendingSeen+=replacing;
                if(decision==Admission::stale){++m.stale;m.pendingKept+=replacing;return;}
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
        if(current&&!s.newer()){
            bool wasMid=p.mid;
            Us actionTime=nowUs();
            bool earlyReject=wasMid&&completion.rejected==p.pending.id&&actionTime<p.cutoff;
            auto kind=p.action(actionTime,ready,completion.rejected);
            if(wasMid&&!p.mid){
                if(slots)slots->drop(earlyReject?"rejected":p.creditMissing?"credit_timeout":"cutoff");
                worker.cancel();
                s.count([&](Metrics& m){
                    if(earlyReject)++m.earlyMidReject;
                    else ++m.late;
                    m.midLostCredit+=p.creditMissing;
                });
            }
            if(kind==Kind::expired){
                if(slots)slots->finish("expired");
                s.count([](Metrics& m){++m.stale;++m.expiredReal;});current.reset();
            }else if(kind==Kind::mid||kind==Kind::real){
                bool mid=kind==Kind::mid;
                auto* texture=mid?worker.gpu->result.get():current->tex.get();
                Us submit=0;
                auto drawStart=nowUs();
                auto result=display.draw(texture,current->frame.id*2-(mid?1:0),mid?p.cutoff:p.expiry,submit);
                auto end=nowUs();
                if(result==Draw::ok||result==Draw::drawing)p.samplePresent(end-drawStart,end);
                if(slots)slots->draw(mid,result,submit,end,p.afterMid);
                p.result(kind,result,end);
                if(result==Draw::ok){
                    lastSuccess=end;
                    auto source=mid?(current->frame.source+previous->frame.source)/2:current->frame.source;
                    s.count([&](Metrics& m){
                        if(mid){++m.mid;m.midAge.add((end-source)/1e3);}
                        else{++m.real;m.realAge.add((end-source)/1e3);}
                        if(m.last){
                            Us gap=end-m.last;
                            m.gap.add(gap/1e3);m.presentGaps.add(gap);
                            if(gap<minPresentGap(m.hz)){
                                if(mid)++m.shortToMid;else ++m.shortToReal;
                            }
                        }
                        m.last=end;
                    });
                    if(mid&&display.trace&&display.trace->rows.size()<Trace::limit&&!s.newer())
                        display.trace->content.submit(g,previous->tex.get(),current->tex.get(),texture,
                            current->frame.id*2-1,nowUs());
                    bool clockFallback=!current->frame.trusted||p.skip==Skip::clock;
                    if(!mid)previous=std::move(current);
                    s.state(p.enabled&&clockFallback?L"Real only  /  checking capture clock":
                        p.enabled&&p.skip==Skip::budget?L"Real priority  /  GPU budget":
                        p.enabled&&p.skip==Skip::credit?L"Real priority  /  output busy":
                        p.enabled&&p.skip==Skip::pacing?L"Real priority  /  pacing guard":
                        p.enabled&&p.skip==Skip::presentPressure?L"Real priority  /  slow output":
                        p.enabled?L"Active  /  adaptive X2":
                        s.cfg.mode==Mode::real?L"Active  /  real only":L"Real only  /  refresh below X2 target");
                }else if(result==Draw::late){
                    s.count([&](Metrics& m){if(mid)++m.late;else ++m.stale;});
                    if(mid)worker.cancel();else current.reset();
                    continue;
                }
            }
        }
        const bool credit=p.creditMissing;
        const Us waitBegin=slots?nowUs():0;
        display.grant.wait(s,p,display.latency.get(),timer.get(),ready);
        if(slots)slots->waited(p,waitBegin,nowUs(),credit);
    }
    display.grant.cancelWait(s);worker.cancel();p.stop();display.hide();hud.hide();
    auto end=nowUs();
    if(p.a2)report("a2_early_probes=",earlyProbes);
    if(p.a21)report("a21_deadline_clamps=",guardClamps);
    if(p.a22)report("a22_deadline_clamps=",guardClamps," a22_balanced_adjustments=",balancedShifts);
    if(p.a23)report("a23_spike_probes=",spikeProbes);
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
    HMONITOR mon=MonitorFromWindow(s.cfg.target.hwnd,MONITOR_DEFAULTTONEAREST);
    unsigned hz=refresh(mon);
    bool automatic=s.cfg.cap==0;
    if(automatic)s.cfg.cap=autoCap(hz?hz:120);
    s.count([&](Metrics& m){m.hz=hz;m.frameBytes=uint64_t(g.w)*g.h*4;});
    report("QWFG 1.2.1 start privacy_log=1",
        " adapter=",winrt::to_string(s.cfg.adapter)," dimensions=",g.w,"x",g.h,
        " frame_payload_bytes=",uint64_t(g.w)*g.h*4," cap=",s.cfg.cap," automatic=",automatic," hz=",hz," mode=",s.cfg.mode==Mode::x2?"X2":s.cfg.mode==Mode::preview?"preview":
        s.cfg.mode==Mode::real?"real_only":"capture_only"," qpc_hz=",qpcFrequency()," wgc_tick_ns=100");
    logRefresh(mon);
    report("trace_requested=",s.cfg.trace," marker_requested=",s.cfg.marker," clock_recovery=",s.cfg.clockRecovery," edge_guard_requested=",s.cfg.edgeGuard," game_fps=unknown scanout=unknown");
    Worker worker(s,g);
    if((s.cfg.mode==Mode::x2||s.cfg.mode==Mode::preview)&&doubleRate(s.cfg.cap,hz)){
        worker.gpu=std::make_unique<Interop>();
        worker.gpu->open(g,s.cfg);
        s.count([&](Metrics& m){m.work=worker.gpu->vk.work;m.reduced=worker.gpu->vk.reduced;});
    }
    if(!s.running())return;
    Output display(s,g);
    if(s.cfg.mode!=Mode::captureOnly)display.open(mon);
    // Explicit wake before joins, including constructor or pump failure.
    std::thread producer,compute;
    auto finish=[&]{
        s.stop.set();display.hide();
        if(producer.joinable())producer.join();
        if(compute.joinable())compute.join();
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
    a.reduced=true;a.work=reducedSize(1920,1080);
    a.down.add(0.25);a.engine.add(1.5);a.up.add(0.25);
    Sample interval(a,b,1000000);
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
    require(!pool.publish(src.get(),{},cost,INT64_MAX),"Pool grew past six slots");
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
    // Verify the actual D3D11 shader, in addition to the portable math
    // tests. This is offline-only readback of synthetic color surfaces.
    {
        CapturePool edgePool(g,true);
        auto generated=g.texture(D3D11_BIND_SHADER_RESOURCE);
        auto corrected=g.texture(D3D11_BIND_RENDER_TARGET);
        EdgeGuard guard;
        guard.prepare(g,generated.get(),corrected.get());
        std::vector<uint32_t> pixels(g.w*g.h);
        auto upload=[&](ID3D11Texture2D* tex,uint32_t color){
            std::fill(pixels.begin(),pixels.end(),color);
            g.ctx->UpdateSubresource(tex,0,nullptr,pixels.data(),g.w*4,0);
        };
        auto first=g.texture(),second=g.texture();
        upload(first.get(),0xff000000u);
        upload(second.get(),0xffffffffu);
        CopyTiming t;
        auto aa=edgePool.publish(first.get(),{1,100,100},t,INT64_MAX);
        auto bb=edgePool.publish(second.get(),{2,200,200},t,INT64_MAX);
        require(aa&&bb&&aa->edgeView&&bb->edgeView,"WARP edge leases");
        upload(generated.get(),0xff808080u);
        const qw::edge::Band band(int(g.w),int(g.h));
        auto verifyEdge=[&](bool changed){
            g.ctx->CopyResource(staging.get(),corrected.get());
            D3D11_MAPPED_SUBRESOURCE mapped{};
            hr(g.ctx->Map(staging.get(),0,D3D11_MAP_READ,0,&mapped),"WARP edge readback");
            bool ok=true;
            for(unsigned y=0;y<g.h;++y){
                auto* row=reinterpret_cast<const uint32_t*>(static_cast<const char*>(mapped.pData)+mapped.RowPitch*y);
                for(unsigned x=0;x<g.w;++x){
                    auto dx=std::min(x,g.w-1-x),dy=std::min(y,g.h-1-y);
                    float depth=std::min(float(dx)/band.x,float(dy)/band.y);
                    int expected=128;
                    if(changed&&depth<1.f)expected=int(std::lround(128.f+127.f*.25f*(1.f-depth)));
                    uint32_t rgba=row[x];
                    if(!changed||depth>=1.f)ok&=rgba==0xff808080u;
                    else ok&=(rgba>>24)==255&&
                        std::abs(int(rgba&255)-expected)<=1&&
                        std::abs(int((rgba>>8)&255)-expected)<=1&&
                        std::abs(int((rgba>>16)&255)-expected)<=1;
                }
            }
            g.ctx->Unmap(staging.get(),0);
            require(ok,"WARP edge shader output mismatch");
        };
        g.ctx->CopyResource(corrected.get(),generated.get());
        require(guard.draw(Job{aa,bb,nowUs()+5'000'000}),"WARP edge pass submitted");
        verifyEdge(true);
        g.ctx->CopyResource(corrected.get(),generated.get());
        require(guard.draw(Job{aa,aa,nowUs()+5'000'000}),"WARP static pass submitted");
        verifyEdge(false);
        g.ctx->CopyResource(corrected.get(),generated.get());
        require(!guard.draw(Job{aa,bb,nowUs()-1}),"WARP expired pass submitted");
        verifyEdge(false);
        report("WARP edge shader verified: tapered strips, unchanged center/static/expired");
    }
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
    require(data.find(",16,FG,31,")!=std::string::npos&&data.find(",0,,,,,,,\n")!=std::string::npos&&
            data.find(",1,0,7,0,7,0,0,31")!=std::string::npos,"Trace attempt or ID fields");
    report("WARP trace capture/FG marker and CSV passed");
    auto& probe=trace.content;
    probe.open(g,true);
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
    auto edge=probe.rows.back().edges;
    require(edge.pixels==ContentProbe::edgeTiles*ContentProbe::tile*ContentProbe::tile&&
            edge.mean(edge.ab)==200&&edge.mean(edge.ag)==100&&edge.mean(edge.bg)==100,
            "WARP peripheral sample mismatch");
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
    reportFailure(FailureStage::session,-1);
    endSessionLog(true,trace.save());
    beginSessionLog(root);
    auto second=sessionFolder;second+=".zip";
    report("warp_session_two");
    endSessionLog(false,true);
    auto full=archive::read(first,archive::maxPayload);
    auto plain=archive::read(second,archive::maxPayload);
    require(first!=second&&full.find("warp_session_one")!=std::string::npos&&
            full.find("stop_error=session_failed hresult=-1")!=std::string::npos&&
            full.find("unix_s=")==std::string::npos&&full.find("distinct_sample")!=std::string::npos&&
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
        auto copied=consumeOutput(other.get(),pass?nullptr:destination.get(),remote.get(),reader.get());
        require((copied>=0)==(pass==0),"Cancelled output copied");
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
    report("WARP copy, bounded pool and simulated credit passed");
}
