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
Us nowUs(){
    static const auto freq=[](){LARGE_INTEGER f;QueryPerformanceFrequency(&f);return f.QuadPart;}();
    LARGE_INTEGER t; QueryPerformanceCounter(&t);
    return t.QuadPart/freq*1000000+(t.QuadPart%freq)*1000000/freq;
}
struct Event {
    winrt::handle h;
    explicit Event(bool manual=false):h(CreateEventW(nullptr,manual,FALSE,nullptr)){
        require(bool(h),"CreateEvent failed");
    }
    void set()const{SetEvent(h.get());}
    bool signaled()const{return WaitForSingleObject(h.get(),0)==WAIT_OBJECT_0;}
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
struct Metrics {
    uint64_t captured=0,accepted=0,limited=0,invalid=0,busy=0,replaced=0;
    uint64_t jobs=0,completed=0,real=0,mid=0,late=0,skipped=0,stale=0,abandoned=0;
    uint64_t noCredit=0,drawing=0,cached=0,paused=0;
    Average age,copy,flush,outputFlush,captureFlush,worker,flow,submit,backcopy,present,gap,realAge,midAge;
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
    Event stop{true},wake;
    std::atomic<bool> done=false,quarantined=false;
    std::mutex mutex;
    Metrics totals;
    Real newest;
    std::wstring status=L"Preparing capture";
    std::string error;
    explicit Session(Config c):cfg(std::move(c)){}
    bool running()const{return !stop.signaled();}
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
    report(std::fixed,std::setprecision(3),label," seconds=",(nowUs()-start)/1e6,
        " hz=",m.hz," WGC=",m.captured," accepted=",m.accepted," limited=",m.limited,
        " invalid_stamp=",m.invalid," pool_busy=",m.busy," mailbox_replaced=",m.replaced,
        " jobs=",m.jobs," completed=",m.completed," cached_A=",m.cached,
        " real_present=",m.real," generated_present=",m.mid," late_mid=",m.late,
        " admission_skip=",m.skipped," stale=",m.stale," replaced_real=",m.abandoned,
        " no_credit=",m.noCredit," still_drawing=",m.drawing," pauses=",m.paused,
        " [n/mean/peak_ms] WGC_age=",m.age," capture_copy_host=",m.copy," shared_flush=",m.flush,
        " output_flush=",m.outputFlush," capture_flush=",m.captureFlush," worker=",m.worker," interpolate_gpu=",m.flow," submit_fence_host=",m.submit,
        " back_copy_host=",m.backcopy," Present_host=",m.present," gap=",m.gap,
        " real_age=",m.realAge," mid_age=",m.midAge);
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
    void copy(ID3D11Texture2D* dst,ID3D11Texture2D* src){
        D3D11_TEXTURE2D_DESC d{};src->GetDesc(&d);
        require(d.Width>=w&&d.Height>=h&&d.Format==DXGI_FORMAT_B8G8R8A8_UNORM&&
                d.SampleDesc.Count==1&&d.ArraySize==1,"Unexpected WGC texture");
        D3D11_BOX box{0,0,0,w,h,1};
        ctx->CopySubresourceRegion(dst,0,0,0,0,src,0,&box);
    }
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
    explicit CapturePool(Graphics& gfx):g(gfx){
        for(auto& p:slots){
            p.tex=g.texture();
            D3D11_QUERY_DESC q{D3D11_QUERY_EVENT,0};
            hr(g.dev->CreateQuery(&q,p.copied.put()),"Copy completion");
        }
    }
    Real publish(ID3D11Texture2D* src,Frame frame){
        for(auto& slot:slots){
            if(!slot.lease.expired())continue;
            if(slot.pending){
                HRESULT r=g.ctx->GetData(slot.copied.get(),nullptr,0,D3D11_ASYNC_GETDATA_DONOTFLUSH);
                if(r==S_FALSE)continue;
                hr(r,"Capture completion");
            }
            g.copy(slot.tex.get(),src);
            g.ctx->End(slot.copied.get());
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
void captureLoop(Session& s,Graphics& g,capture::GraphicsCaptureItem item){
    CapturePool owned(g);
    auto dx=g.dev.as<IDXGIDevice>();
    com_ptr<IInspectable> inspectable;
    hr(CreateDirect3D11DeviceFromDXGIDevice(dx.get(),inspectable.put()),"WinRT D3D11");
    auto device=inspectable.as<directx::Direct3D11::IDirect3DDevice>();
    CaptureSession cap;
    cap.pool=capture::Direct3D11CaptureFramePool::CreateFreeThreaded(device,
        directx::DirectXPixelFormat::B8G8R8A8UIntNormalized,3,{int(g.w),int(g.h)});
    auto arrived=std::make_shared<Event>(),closed=std::make_shared<Event>(true);
    // No callback touches session memory or the D3D context.
    auto onFrame=cap.pool.FrameArrived(winrt::auto_revoke,[arrived](auto const&,auto const&){arrived->set();});
    auto onClose=item.Closed(winrt::auto_revoke,[closed](auto const&,auto const&){closed->set();});
    cap.session=cap.pool.CreateCaptureSession(item);
    // Keep the WGC default capture border. No borderless-access request.
    cap.session.StartCapture();
    HANDLE waits[]={s.stop.h.get(),closed->h.get(),arrived->h.get()};
    Source source(s.cfg.cap);
    Us lastKick=0;
    auto kick=[&]{
        auto t=nowUs();g.ctx->Flush();lastKick=nowUs();
        s.count([&](Metrics& m){m.captureFlush.add((lastKick-t)/1e3);});
    };
    while(s.running()){
        DWORD r=WaitForMultipleObjects(3,waits,FALSE,500);
        if(r==WAIT_TIMEOUT)continue;
        if(r==WAIT_OBJECT_0)break;
        require(r==WAIT_OBJECT_0+2,"Capture ended or source closed");
        capture::Direct3D11CaptureFrame f{nullptr};
        unsigned drained=0;
        for(unsigned i=0;i<3;++i){
            auto next=cap.pool.TryGetNextFrame();
            if(!next)break;
            if(f)f.Close();
            f=std::move(next);++drained;
        }
        if(!f)continue;
        s.count([&](Metrics& m){m.captured+=drained;});
        auto size=f.ContentSize();
        require(size.Width==int(g.w)&&size.Height==int(g.h),"Source resized. Restart capture");
        if(!focused(s.cfg.target)){source.gap();f.Close();continue;}
        Us stamp=f.SystemRelativeTime().count()/10, now=nowUs();
        auto decision=source.accept(stamp,now);
        if(decision!=Source::Take::frame){
            f.Close();
            s.count([&](Metrics& m){if(decision==Source::Take::limited)++m.limited;else ++m.invalid;});
            continue;
        }
        auto access=f.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
        com_ptr<ID3D11Texture2D> tex;
        hr(access->GetInterface(__uuidof(ID3D11Texture2D),tex.put_void()),"Capture surface");
        auto held=owned.publish(tex.get(),{source.serial,stamp,now});
        f.Close();
        Us copied=nowUs();
        if(!held){
            source.gap();s.count([](Metrics& m){++m.busy;});
            if(now-lastKick>50000){kick();}
            continue;
        }
        // No Present to progress copies in capture-only. Batch one kick
        // per four copies to avoid measuring a stalled pool.
        if(s.cfg.mode==Mode::captureOnly && source.serial%4==0){
            kick();
        }
        {
            std::lock_guard guard(s.mutex);
            auto& m=s.totals;
            ++m.accepted;m.age.add((now-stamp)/1e3);m.copy.add((copied-now)/1e3);
            if(s.newest)++m.replaced;
            s.newest=std::move(held);
        }
        s.wake.set();
    }
}
#include "interop.inl"
#include "output.inl"
