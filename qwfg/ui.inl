// SPDX-License-Identifier: MIT
// GUI state is owned by the message thread. Window titles never enter Session or logs.
namespace skin {
constexpr COLORREF bg=RGB(12,21,31),panel=RGB(22,35,48),edge=RGB(47,67,80);
constexpr COLORREF ink=RGB(233,244,247),muted=RGB(160,184,196),mint=RGB(99,232,193);
constexpr COLORREF amber=RGB(255,183,114),blue=RGB(126,192,255);
}
struct App {
    HWND window{},targets{},devices{},modes{},rates{},options{},timing{},camWarp{},toggle{},reload{};
    int dpi=96;
    HFONT normal{},bold{},large{},numbers{};
    HBRUSH brush=CreateSolidBrush(skin::panel),bgBrush=CreateSolidBrush(skin::bg);
    std::vector<Target> choices;
    struct Device {std::wstring name;LUID luid;};
    std::vector<Device> adapters;
    std::shared_ptr<Session> session;
    std::thread thread;
    std::wstring status=L"Choose an SDR window, start, then return to the game. FG adds delay.";
    Metrics last;
    bool closing=false,disabled=false,bad=false,hudKey=false,hudLegacy=false;
    ~App(){
        if(session)session->stop.set();
        if(thread.joinable())thread.join();
        for(auto f:{normal,bold,large,numbers})if(f)DeleteObject(f);
        DeleteObject(brush);DeleteObject(bgBrush);
    }
    int px(int n)const{return MulDiv(n,dpi,96);}
    RECT box(int x,int y,int w,int h)const{return {px(x),px(y),px(x+w),px(y+h)};}
    HFONT font(int size,int weight){
        return CreateFontW(-px(size),0,0,0,weight,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,
                           CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,L"Segoe UI");
    }
    HWND control(int id,int x,int y,int w,int h,bool button=false){
        DWORD style=WS_CHILD|WS_VISIBLE|WS_TABSTOP;
        style|=button?BS_OWNERDRAW:CBS_DROPDOWNLIST|CBS_HASSTRINGS|CBS_OWNERDRAWFIXED|WS_VSCROLL;
        auto child=CreateWindowExW(0,button?L"BUTTON":L"COMBOBOX",nullptr,style,px(x),px(y),
            px(w),px(button?h:360),window,reinterpret_cast<HMENU>(INT_PTR(id)),GetModuleHandleW(nullptr),nullptr);
        require(child!=nullptr,"Control creation failed");
        SendMessageW(child,WM_SETFONT,WPARAM(normal),TRUE);
        if(!button){
            SendMessageW(child,CB_SETITEMHEIGHT,WPARAM(-1),px(h-6));
            SendMessageW(child,CB_SETITEMHEIGHT,0,px(31));
        }
        return child;
    }
    static void add(HWND combo,const wchar_t* name){
        SendMessageW(combo,CB_ADDSTRING,0,LPARAM(name));
    }
    static int selected(HWND combo){return int(SendMessageW(combo,CB_GETCURSEL,0,0));}
    static BOOL CALLBACK collect(HWND hwnd,LPARAM arg){
        auto& ui=*reinterpret_cast<App*>(arg);
        DWORD pid=0;
        if(!GetWindowThreadProcessId(hwnd,&pid)||pid==GetCurrentProcessId()||
           GetWindow(hwnd,GW_OWNER)||!IsWindowVisible(hwnd)||IsIconic(hwnd))return TRUE;
        DWORD cloaked=0;
        DwmGetWindowAttribute(hwnd,DWMWA_CLOAKED,&cloaked,sizeof(cloaked));
        wchar_t title[512]{};
        if(!cloaked&&GetWindowTextW(hwnd,title,512)>0){
            ui.choices.push_back({hwnd,pid});add(ui.targets,title);
        }
        return TRUE;
    }
    void refreshList(){
        choices.clear();adapters.clear();
        SendMessageW(targets,CB_RESETCONTENT,0,0);
        SendMessageW(devices,CB_RESETCONTENT,0,0);
        add(targets,L"Select a visible game window");
        EnumWindows(collect,reinterpret_cast<LPARAM>(this));
        SendMessageW(targets,CB_SETCURSEL,0,0);
        auto factory=dxFactory();
        size_t best=0,maxMemory=0;
        for(UINT i=0;;++i){
            com_ptr<IDXGIAdapter1> a;
            auto rc=factory->EnumAdapters1(i,a.put());
            if(rc==DXGI_ERROR_NOT_FOUND)break;
            hr(rc,"DXGI enumeration");
            DXGI_ADAPTER_DESC1 d{};hr(a->GetDesc1(&d),"Adapter name");
            if(d.Flags&DXGI_ADAPTER_FLAG_SOFTWARE)continue;
            if(d.DedicatedVideoMemory>maxMemory){best=adapters.size();maxMemory=d.DedicatedVideoMemory;}
            adapters.push_back({d.Description,d.AdapterLuid});add(devices,d.Description);
        }
        SendMessageW(devices,CB_SETCURSEL,best,0);
        bad=adapters.empty();
        status=bad?L"No hardware DXGI device found.":L"Choose an SDR window, start, then return to the game. FG adds delay.";
    }
    void init(){
        normal=font(15,400);bold=font(15,600);large=font(31,700);numbers=font(26,600);
        targets=control(1,32,126,508,40);
        reload=control(2,552,126,116,40,true);
        devices=control(3,32,207,636,40);
        modes=control(4,32,288,396,40);
        rates=control(5,442,288,226,40);
        options=control(7,32,337,396,39);
        for(auto name:{L"System WGC",L"Paced WGC",
                       L"System WGC + trace and marker",L"Paced WGC + trace and marker",
                       L"System WGC + trace, marker and worker phases"})add(options,name);
        SendMessageW(options,CB_SETCURSEL,0,0);
        timing=control(8,442,337,226,39);
        add(timing,L"X2 timing / Legacy");
        add(timing,L"X2 stable / Alpha 1.1");
        add(timing,L"X2 adaptive / Alpha 2");
        add(timing,L"X2 cadence / Alpha 2.1");
        add(timing,L"X2 balanced / Alpha 2.2");
        add(timing,L"X2 stutter / Alpha 2.3");
        add(timing,L"X2 recovery / Alpha 2.7");
        add(timing,L"X2 dynamic / Alpha 2.8");
        add(timing,L"X2 pipeline / Alpha 3.1");
        add(timing,L"X2 real priority / 4.0 C");
        add(timing,L"Stability / Alpha 4.1");
        add(timing,L"Adaptive / Alpha 5.1");
        add(timing,L"QW locked / Alpha 5.1");
        SendMessageW(timing,CB_SETCURSEL,11,0);
        camWarp=CreateWindowExW(0,L"BUTTON",L"Camera Warp (Experimental)  \x2014  global motion compensation (off by default)",
            WS_CHILD|WS_VISIBLE|WS_TABSTOP|BS_AUTOCHECKBOX,px(32),px(384),px(636),px(24),
            window,reinterpret_cast<HMENU>(INT_PTR(9)),GetModuleHandleW(nullptr),nullptr);
        require(camWarp!=nullptr,"Checkbox creation failed");
        SendMessageW(camWarp,WM_SETFONT,WPARAM(normal),TRUE);
        SendMessageW(camWarp,BM_SETCHECK,BST_UNCHECKED,0);
        toggle=control(6,32,628,636,51,true);
        for(auto name:{L"FG   /   Game overlay   /   Native",L"FG   /   Corner preview   /   Native",
                       L"Real only   /   Game overlay",L"Capture only   /   No output",
                       L"FG   /   Game overlay   /   Half FG",L"FG   /   Corner preview   /   Half FG",
                       L"FG   /   Game overlay   /   Balanced 75%",L"FG   /   Corner preview   /   Balanced 75%",
                       L"FG   /   Game overlay   /   Adaptive FG",L"FG   /   Corner preview   /   Adaptive FG",L"Real diagnostic / No FG source cap"})add(modes,name);
        for(auto name:{L"Dynamic 2x (Default)",L"Dynamic 3x (Experimental)",L"Dynamic 4x (Experimental)"})add(rates,name);
        SendMessageW(modes,CB_SETCURSEL,0,0);SendMessageW(rates,CB_SETCURSEL,0,0);
        SetWindowTextW(toggle,L"Start capture");SetWindowTextW(reload,L"Refresh");
        refreshList();
        require(SetTimer(window,1,350,nullptr)!=0,"UI timer");
    }
    void controls(bool enable){
        for(auto w:{targets,devices,modes,rates,options,timing,camWarp,reload})EnableWindow(w,enable);
        SetWindowTextW(toggle,enable?L"Start capture":L"Stop capture   ·   Ctrl + Shift + F11");
        EnableWindow(toggle,!disabled);
        InvalidateRect(window,nullptr,FALSE);
    }
    void stop(){
        if(session){session->stop.set();EnableWindow(toggle,FALSE);}
    }
    static Mode outputMode(int index){
        if(index==10)return Mode::realDiagnostic;
        return index>=4?(index%2?Mode::preview:Mode::x2):Mode(index);
    }
    std::wstring profileKey()const{
        const int index=selected(targets)-1;
        if(index<0||size_t(index)>=choices.size())return {};
        winrt::handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,choices[index].pid));
        if(!process)return {};
        std::wstring path(32768,L'\0');DWORD size=DWORD(path.size());
        if(!QueryFullProcessImageNameW(process.get(),0,path.data(),&size)||!size)return {};
        path.resize(size);
        // Stable local executable identity. Never put paths/window titles into telemetry.
        uint64_t hash=14695981039346656037ULL;
        for(auto c:path){if(c>=L'A'&&c<=L'Z')c+=L'a'-L'A';hash=(hash^uint64_t(c))*1099511628211ULL;}
        return L"app_"+std::to_wstring(hash);
    }
    void profile(bool save){
        auto key=profileKey();if(key.empty())return;
        auto path=logPath("profiles50.ini");
        const wchar_t* names[]={L"mode",L"rate",L"wgc",L"timing"};
        HWND combos[]={modes,rates,options,timing};
        for(unsigned i=0;i<4;++i){
            if(save){
                const auto value=std::to_wstring(selected(combos[i]));
                WritePrivateProfileStringW(key.c_str(),names[i],value.c_str(),path.c_str());
            }else{
                const auto value=GetPrivateProfileIntW(key.c_str(),names[i],-1,path.c_str());
                const auto count=UINT(SendMessageW(combos[i],CB_GETCOUNT,0,0));
                if(value<count)SendMessageW(combos[i],CB_SETCURSEL,value,0);
                else if(i==1&&value!=UINT(-1))SendMessageW(combos[i],CB_SETCURSEL,0,0); // Alpha 4.1 Stable 30/45/60 -> Dynamic 2x
            }
        }
        if(save){
            const auto cw=SendMessageW(camWarp,BM_GETCHECK,0,0)==BST_CHECKED?L"1":L"0";
            WritePrivateProfileStringW(key.c_str(),L"cam_warp",cw,path.c_str());
        }else{
            const auto cw=GetPrivateProfileIntW(key.c_str(),L"cam_warp",0,path.c_str());
            SendMessageW(camWarp,BM_SETCHECK,cw==1?BST_CHECKED:BST_UNCHECKED,0);
        }
    }
    void start(){
        if(session||disabled)return;
        int src=selected(targets)-1,dev=selected(devices),mode=selected(modes),rate=selected(rates);
        require(src>=0&&size_t(src)<choices.size()&&exists(choices[src]),"Select a visible game window. Refresh if it changed.");
        require(dev>=0&&size_t(dev)<adapters.size()&&mode>=0&&mode<11&&rate>=0&&rate<3,"Select an adapter, mode and multiplier");
        int option=selected(options);
        require(option>=0&&option<5,"Choose a WGC mode");
        if(mode!=10)profile(true); // do not overwrite game settings with diagnostic mode
        auto selectedDevice=adapters[dev];
        Config cfg{choices[src],outputMode(mode),0,selectedDevice.luid,
            selectedDevice.name,bool(option&1),option>=2,selected(timing)==1,selected(timing)==2,
            selected(timing)==3,selected(timing)==4,selected(timing)>=5,option==4,
            mode==10?Scale::native:mode>=8?Scale::adaptive:mode>=6?Scale::balanced:mode>=4?Scale::half:Scale::native,
            selected(timing)>=6,selected(timing)>=7,selected(timing)>=8||mode==10,
            mode==10||(selected(timing)>=9&&mode!=3),false,selected(timing)>=10,selected(timing)>=11};
        cfg.autoBackend=selected(timing)!=12;
        cfg.multiplier=MultiplierMode(rate);
        cfg.experimentalCameraWarp=(SendMessageW(camWarp,BM_GETCHECK,0,0)==BST_CHECKED);
        auto run=std::make_shared<Session>(std::move(cfg));
        require(RegisterHotKey(window,11,MOD_CONTROL|MOD_SHIFT|MOD_NOREPEAT,VK_F11)!=0,
                "Ctrl + Shift + F11 is already in use. Capture did not start.");
        run->hudPlain=RegisterHotKey(window,10,MOD_NOREPEAT,VK_F10)!=0;
        hudLegacy=RegisterHotKey(window,12,MOD_CONTROL|MOD_SHIFT|MOD_NOREPEAT,VK_F10)!=0;
        hudKey=run->hudPlain||hudLegacy;
        try{
            thread=std::thread([run,key=hudKey]{
                run->protect([&]{
                    beginSessionLog(logPath("logs"));
                    report("QWFG 1.1.0 Alpha 5.1 hud_hotkey=",run->hudPlain?"F10":key?"Ctrl+Shift+F10":"unavailable");
                    runSession(*run);
                });
                if(!run->error.empty())report("stop_error=",run->error);
                try{endSessionLog(run->traceWritten,run->filesOK);}
                catch(const std::exception& e){run->fail(e.what());}
                run->done=true;
            });
        }catch(...){
            UnregisterHotKey(window,11);
            if(run->hudPlain)UnregisterHotKey(window,10);
            if(hudLegacy)UnregisterHotKey(window,12);
            hudKey=hudLegacy=false;throw;
        }
        last={};bad=false;session=run;controls(false);
    }
    void tick(){
        if(!session)return;
        {
            std::lock_guard guard(session->mutex);
            last=session->totals;
            status=session->running()?session->status:L"Stopping...";
        }
        if(session->done){
            thread.join();UnregisterHotKey(window,11);
            if(session->hudPlain)UnregisterHotKey(window,10);
            if(hudLegacy)UnregisterHotKey(window,12);
            hudKey=hudLegacy=false;
            bad=!session->error.empty();
            status=bad?std::wstring(winrt::to_hstring(session->error)):L"Stopped   /   ZIP saved under logs";
            if(!bad&&session->cfg.mode==Mode::realDiagnostic&&last.recommendedCap)
                status=L"Recommended game cap: "+std::to_wstring(last.recommendedCap)+L" FPS / set manually";
            disabled=session->quarantined;
            if(disabled)status=L"GPU timeout. Close and restart QWFG.";
            session.reset();controls(true);
            if(closing){DestroyWindow(window);return;}
        }
        InvalidateRect(window,nullptr,FALSE);
    }
    void fill(HDC dc,RECT r,COLORREF color){
        SetDCBrushColor(dc,color);FillRect(dc,&r,(HBRUSH)GetStockObject(DC_BRUSH));
    }
    void text(HDC dc,RECT r,const std::wstring& value,HFONT face,COLORREF color,UINT align=DT_LEFT){
        auto old=SelectObject(dc,face);SetTextColor(dc,color);SetBkMode(dc,TRANSPARENT);
        DrawTextW(dc,value.c_str(),-1,&r,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS|DT_NOPREFIX|align);
        SelectObject(dc,old);
    }
    void owner(DRAWITEMSTRUCT& d){
        using namespace skin;
        auto dc=d.hDC;
        bool primary=d.CtlID==6,button=d.CtlType==ODT_BUTTON;
        bool active=(d.itemState&ODS_SELECTED)!=0;
        auto color=primary?(session?amber:mint):active?edge:panel;
        if(d.itemState&ODS_DISABLED)color=edge;
        fill(dc,d.rcItem,color);
        wchar_t value[640]{};
        if(button)GetWindowTextW(d.hwndItem,value,640);
        else if(d.itemID!=UINT(-1))SendMessageW(d.hwndItem,CB_GETLBTEXT,d.itemID,LPARAM(value));
        RECT r=d.rcItem;InflateRect(&r,-px(8),0);
        text(dc,r,value,button?bold:normal,(d.itemState&ODS_DISABLED)?muted:primary?bg:ink,button?DT_CENTER:DT_LEFT);
        if(d.itemState&ODS_FOCUS)DrawFocusRect(dc,&r);
    }
    void paint(){
        using namespace skin;
        PAINTSTRUCT ps{};auto dest=BeginPaint(window,&ps);
        RECT r;GetClientRect(window,&r);
        auto dc=CreateCompatibleDC(dest);
        auto image=CreateCompatibleBitmap(dest,r.right,r.bottom);
        auto old=SelectObject(dc,image);
        fill(dc,r,bg);
        for(int i=0;i<3;i++)fill(dc,box(32+i*10,29+i*4,6,30-i*4),i==1?blue:mint);
        text(dc,box(75,16,160,54),L"QWFG",large,ink);
        text(dc,box(234,25,220,36),L"1.1.0 Alpha 5.1",bold,muted);
        text(dc,box(449,25,219,36),session?L"●   SESSION ON":L"○   IDLE",bold,session?mint:muted,DT_RIGHT);
        fill(dc,box(32,80,636,1),edge);
        text(dc,box(32,97,636,23),L"Source window",bold,muted);
        text(dc,box(32,178,636,23),L"Graphics adapter   /   same-device capture and compute",bold,muted);
        text(dc,box(32,258,388,23),L"Output mode",bold,muted);
        text(dc,box(442,258,226,23),L"FG multiplier",bold,muted);

        fill(dc,box(32,414,636,142),panel);
        auto cell=[&](int col,int y,const wchar_t* name,std::wstring value,COLORREF c){
            text(dc,box(51+col*208,y,192,22),name,normal,muted);
            text(dc,box(51+col*208,y+20,192,35),value,numbers,c);
        };
        cell(0,424,L"WGC received",std::to_wstring(last.captured),ink);
        cell(1,424,L"Real submits",std::to_wstring(last.real),blue);
        cell(2,424,L"FG submits",std::to_wstring(last.mid),mint);
        auto ms=[](Average metric){
            if(!metric.n)return std::wstring(L"—");
            std::wostringstream line;line<<std::fixed<<std::setprecision(2)<<metric.mean()<<L" ms";return line.str();
        };
        cell(0,491,L"Capture copy  ·  CPU",ms(last.copy),ink);
        cell(1,491,L"Interpolation  ·  GPU",ms(last.flow),ink);
        cell(2,491,L"Present call  ·  CPU",ms(last.present),ink);
        text(dc,box(32,565,636,25),status,bold,bad?amber:mint);
        std::wstring display=last.hz?std::to_wstring(last.hz)+L" Hz   /   ":L"";
        text(dc,box(32,592,636,24),display+L"Session counts and means   \x00b7   Presents may include identical images",normal,muted);
        text(dc,box(32,689,636,29),
             session&&!hudKey?L"HUD hotkey unavailable   ·   Ctrl+Shift+F11: Stop":
             session&&!session->hudPlain?L"Ctrl+Shift+F10: HUD   ·   Ctrl+Shift+F11: Stop":
             L"F10: HUD   ·   Ctrl+Shift+F11: Stop   ·   Local metrics",normal,muted,DT_CENTER);
        BitBlt(dest,0,0,r.right,r.bottom,dc,0,0,SRCCOPY);
        SelectObject(dc,old);DeleteObject(image);DeleteDC(dc);EndPaint(window,&ps);
    }
    static LRESULT CALLBACK proc(HWND hwnd,UINT m,WPARAM w,LPARAM l){
        auto a=reinterpret_cast<App*>(GetWindowLongPtrW(hwnd,GWLP_USERDATA));
        if(m==WM_NCCREATE){
            a=static_cast<App*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
            SetWindowLongPtrW(hwnd,GWLP_USERDATA,LONG_PTR(a));a->window=hwnd;
        }
        if(!a)return DefWindowProcW(hwnd,m,w,l);
        try{
            switch(m){
            case WM_ERASEBKGND:return 1;
            case WM_MEASUREITEM:reinterpret_cast<MEASUREITEMSTRUCT*>(l)->itemHeight=a->px(32);return TRUE;
            case WM_DRAWITEM:a->owner(*reinterpret_cast<DRAWITEMSTRUCT*>(l));return TRUE;
            case WM_CTLCOLORLISTBOX:return LRESULT(a->brush);
            case WM_CTLCOLORSTATIC:case WM_CTLCOLORBTN:{
                auto hdc=reinterpret_cast<HDC>(w);
                SetTextColor(hdc,skin::ink);SetBkColor(hdc,skin::bg);
                return LRESULT(a->bgBrush);
            }
            case WM_PAINT:a->paint();return 0;
            case WM_COMMAND:
                if(LOWORD(w)==6){if(a->session)a->stop();else a->start();}
                if(LOWORD(w)==2&&!a->session)a->refreshList();
                if(LOWORD(w)==1&&HIWORD(w)==CBN_SELCHANGE&&!a->session)a->profile(false);
                if(LOWORD(w)==5&&HIWORD(w)==CBN_SELCHANGE&&!a->session){
                    const int r=selected(a->rates);
                    a->status=r==0?L"Dynamic 2x: default adaptive generation.":r==1?L"Dynamic 3x (Experimental): up to 2 generated frames per interval.":L"Dynamic 4x (Experimental): up to 3 generated frames per interval.";
                }
                InvalidateRect(hwnd,nullptr,FALSE);return 0;
            case WM_TIMER:a->tick();return 0;
            case WM_HOTKEY:
                if(w==11)a->stop();
                else if((w==10||w==12)&&a->session){
                    auto mode=nextHudMode(a->session->hud.load(),w==10);
                    a->session->hud.store(mode);a->session->wake.set();
                    report("hud_mode=",mode);
                }
                return 0;
            case WM_CLOSE:
                if(a->session){a->closing=true;a->stop();}else DestroyWindow(hwnd);
                return 0;
            case WM_DESTROY:PostQuitMessage(0);return 0;
            }
        }catch(const std::exception& e){
            a->bad=true;a->status=winrt::to_hstring(e.what());InvalidateRect(hwnd,nullptr,FALSE);
        }
        return DefWindowProcW(hwnd,m,w,l);
    }
};
int gui(bool test=false){
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    Apartment apartment;
    App app;
    try{
        WNDCLASSW wc{};wc.lpfnWndProc=App::proc;wc.hInstance=GetModuleHandleW(nullptr);
        wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);wc.lpszClassName=L"QWFG.Control.1";
        require(RegisterClassW(&wc)!=0,"Window class failed");
        app.dpi=GetDpiForSystem();
        RECT area{};
        if(SystemParametersInfoW(SPI_GETWORKAREA,0,&area,0)){
            auto usable=std::min<LONG>(area.right-area.left-30,area.bottom-area.top-72);
            app.dpi=std::clamp(int(usable*96/736),72,app.dpi);
        }
        RECT r=app.box(0,0,700,736);
        DWORD style=WS_OVERLAPPED|WS_CAPTION|WS_SYSMENU|WS_MINIMIZEBOX;
        AdjustWindowRectExForDpi(&r,style,FALSE,0,app.dpi);
        auto h=CreateWindowExW(0,wc.lpszClassName,L"QWFG 1.1.0 Alpha 5.1   /   External frame generation",
            style,CW_USEDEFAULT,CW_USEDEFAULT,r.right-r.left,r.bottom-r.top,nullptr,nullptr,wc.hInstance,&app);
        require(h!=nullptr,"Cannot open control panel");
        app.init();
        if(test){
            bool defaults=App::selected(app.targets)==0&&App::selected(app.modes)==0&&
                App::selected(app.timing)==11&&SendMessageW(app.timing,CB_GETCOUNT,0,0)==13&&SendMessageW(app.rates,CB_GETCOUNT,0,0)==3&&
                App::selected(app.options)==0&&SendMessageW(app.options,CB_GETCOUNT,0,0)==5&&
                App::selected(app.rates)==0&&SendMessageW(app.modes,CB_GETCOUNT,0,0)==11&&
                SendMessageW(app.camWarp,BM_GETCHECK,0,0)==BST_UNCHECKED&&!app.session&&
                App::outputMode(0)==Mode::x2&&App::outputMode(4)==Mode::x2&&
                App::outputMode(1)==Mode::preview&&App::outputMode(5)==Mode::preview&&
                App::outputMode(6)==Mode::x2&&App::outputMode(7)==Mode::preview&&
                App::outputMode(8)==Mode::x2&&App::outputMode(9)==Mode::preview&&
                App::outputMode(10)==Mode::realDiagnostic;
            DestroyWindow(h);
            report("Hidden UI startup test, source unselected, no capture");
            return defaults?0:1;
        }
        ShowWindow(h,SW_SHOW);
        MSG msg{};
        while(GetMessageW(&msg,nullptr,0,0)>0){
            if(!IsDialogMessageW(h,&msg)){TranslateMessage(&msg);DispatchMessageW(&msg);}
        }
        return 0;
    }catch(const std::exception& e){if(!test)MessageBoxA(nullptr,e.what(),"QWFG startup",MB_ICONERROR);return 1;}
}
