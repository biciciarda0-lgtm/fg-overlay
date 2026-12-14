// SPDX-License-Identifier: MIT
// Windows-only experimental generated-frame preview, not a game overlay.
// D3D11 <-> Vulkan transfers are GPU-to-GPU, no staging texture or pixel readback.
namespace capture = winrt::Windows::Graphics::Capture;
namespace directx = winrt::Windows::Graphics::DirectX;
using winrt::com_ptr;

struct Apartment {
    Apartment(){winrt::init_apartment(winrt::apartment_type::multi_threaded);}
    ~Apartment(){winrt::uninit_apartment();}
};
void hr(HRESULT result,const char* op) {
    if (FAILED(result)) throw std::runtime_error(std::string(op)+" HRESULT="+std::to_string(uint32_t(result)));
}
void mutexWait(IDXGIKeyedMutex* mutex,uint64_t key) {
    HRESULT rc=mutex->AcquireSync(key,2000);
    // WAIT_TIMEOUT and WAIT_ABANDONED are nonnegative HRESULT values.
    require(rc==S_OK,"Keyed mutex acquire failed or timed out: "+std::to_string(uint32_t(rc)));
}
constexpr VkFormat sharedFormat=VK_FORMAT_B8G8R8A8_UNORM;
constexpr auto handleType=VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;
struct SharedImage {
    Bench& b;
    com_ptr<ID3D11Texture2D> tex;
    com_ptr<IDXGIKeyedMutex> mutex;
    VkImage image{};
    VkDeviceMemory mem{};
    explicit SharedImage(Bench& bench):b(bench){}
    ~SharedImage(){
        if(image)b.api.vkDestroyImage(b.device,image,nullptr);
        if(mem)b.api.vkFreeMemory(b.device,mem,nullptr);
    }
    SharedImage(const SharedImage&)=delete;
    SharedImage& operator=(const SharedImage&)=delete;
    void create(ID3D11Device* dev,VkImageUsageFlags usage) {
        VkPhysicalDeviceExternalImageFormatInfo ext{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO};
        ext.handleType=handleType;
        VkPhysicalDeviceImageFormatInfo2 info{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,&ext};
        info.format=sharedFormat;info.type=VK_IMAGE_TYPE_2D;info.tiling=VK_IMAGE_TILING_OPTIMAL;info.usage=usage;
        VkExternalImageFormatProperties ep{VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};
        VkImageFormatProperties2 props{VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2,&ep};
        check(b.api.vkGetPhysicalDeviceImageFormatProperties2(b.gpu.id,&info,&props),"D3D11 external image format");
        require((ep.externalMemoryProperties.externalMemoryFeatures&VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT)!=0,
                "BGRA external memory is not importable on this adapter");
        require(props.imageFormatProperties.maxExtent.width>=b.w && props.imageFormatProperties.maxExtent.height>=b.h,
                "External image dimensions unsupported");
        D3D11_TEXTURE2D_DESC d{};
        d.Width=b.w;d.Height=b.h;d.MipLevels=d.ArraySize=1;d.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
        d.SampleDesc.Count=1;d.Usage=D3D11_USAGE_DEFAULT;
        d.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET;
        d.MiscFlags=D3D11_RESOURCE_MISC_SHARED_NTHANDLE|D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
        hr(dev->CreateTexture2D(&d,nullptr,tex.put()),"Create shared DX11 texture");
        mutex=tex.as<IDXGIKeyedMutex>();
        auto res=tex.as<IDXGIResource1>();
        HANDLE handle=nullptr;
        hr(res->CreateSharedHandle(nullptr,DXGI_SHARED_RESOURCE_READ|DXGI_SHARED_RESOURCE_WRITE,nullptr,&handle),"CreateSharedHandle");
        struct Close {HANDLE h;~Close(){if(h)CloseHandle(h);}} close{handle};
        VkExternalMemoryImageCreateInfo external{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
        external.handleTypes=handleType;
        VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,&external};
        ci.imageType=VK_IMAGE_TYPE_2D;ci.format=sharedFormat;ci.extent={b.w,b.h,1};
        ci.mipLevels=ci.arrayLayers=1;ci.samples=VK_SAMPLE_COUNT_1_BIT;ci.tiling=VK_IMAGE_TILING_OPTIMAL;ci.usage=usage;
        check(b.api.vkCreateImage(b.device,&ci,nullptr,&image),"Create imported image");
        VkMemoryRequirements req{};
        b.api.vkGetImageMemoryRequirements(b.device,image,&req);
        VkMemoryWin32HandlePropertiesKHR hp{VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR};
        check(b.api.vkGetMemoryWin32HandlePropertiesKHR(b.device,handleType,handle,&hp),"Shared handle memory properties");
        uint32_t allowed=req.memoryTypeBits&hp.memoryTypeBits;
        VkPhysicalDeviceMemoryProperties mp{};b.api.vkGetPhysicalDeviceMemoryProperties(b.gpu.id,&mp);
        uint32_t index=mp.memoryTypeCount;
        for(uint32_t i=0;i<mp.memoryTypeCount;++i)if((allowed&(1u<<i))&&(mp.memoryTypes[i].propertyFlags&VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)){index=i;break;}
        require(index<mp.memoryTypeCount,"No device-local shared image memory");
        VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
        dedicated.image=image;
        VkImportMemoryWin32HandleInfoKHR imp{VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR,&dedicated};
        imp.handleType=handleType;imp.handle=handle;
        VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,&imp};alloc.allocationSize=req.size;alloc.memoryTypeIndex=index;
        check(b.api.vkAllocateMemory(b.device,&alloc,nullptr,&mem),"Import shared DX11 texture");
        check(b.api.vkBindImageMemory(b.device,image,mem,0),"Bind imported image");
    }
    void acquire(VkImageLayout layout,VkAccessFlags access,bool discard=false){
        VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        barrier.image=image;barrier.subresourceRange=color;
        barrier.oldLayout=discard?VK_IMAGE_LAYOUT_UNDEFINED:VK_IMAGE_LAYOUT_GENERAL;barrier.newLayout=layout;
        barrier.srcQueueFamilyIndex=VK_QUEUE_FAMILY_EXTERNAL;barrier.dstQueueFamilyIndex=b.gpu.family;
        barrier.dstAccessMask=access;
        b.api.vkCmdPipelineBarrier(b.cmd,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,1,&barrier);
    }
    void release(VkImageLayout layout,VkAccessFlags access){
        VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        barrier.image=image;barrier.subresourceRange=color;
        barrier.oldLayout=layout;barrier.newLayout=VK_IMAGE_LAYOUT_GENERAL;
        barrier.srcQueueFamilyIndex=b.gpu.family;barrier.dstQueueFamilyIndex=VK_QUEUE_FAMILY_EXTERNAL;
        barrier.srcAccessMask=access;
        b.api.vkCmdPipelineBarrier(b.cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,0,nullptr,0,nullptr,1,&barrier);
    }
};
struct WindowChoice { HWND hwnd; std::wstring title; };
BOOL CALLBACK collectWindows(HWND window,LPARAM param) {
    if(!IsWindowVisible(window)||IsIconic(window)||GetWindow(window,GW_OWNER))return TRUE;
    DWORD pid=0;GetWindowThreadProcessId(window,&pid);
    if(pid==GetCurrentProcessId()||window==GetConsoleWindow())return TRUE;
    wchar_t title[512]{};
    if(GetWindowTextW(window,title,512)>0)
        reinterpret_cast<std::vector<WindowChoice>*>(param)->push_back({window,title});
    return TRUE;
}
HWND chooseWindow(){
    std::vector<WindowChoice> windows;
    EnumWindows(collectWindows,reinterpret_cast<LPARAM>(&windows));
    require(!windows.empty(),"No visible windows found");
    std::wcout<<L"Select the source window by number (not the console):\n";
    for(size_t i=0;i<windows.size();++i)std::wcout<<i<<L": "<<windows[i].title<<L"\n";
    std::cout<<"Window number: "<<std::flush;
    unsigned n=0;require(bool(std::cin>>n)&&n<windows.size(),"Invalid window choice");
    require(IsWindow(windows[n].hwnd)&&!IsIconic(windows[n].hwnd),"Source window is gone or minimized");
    return windows[n].hwnd;
}
LRESULT CALLBACK previewProc(HWND hwnd,UINT msg,WPARAM w,LPARAM l) {
    if(msg==WM_KEYDOWN&&w==VK_ESCAPE){DestroyWindow(hwnd);return 0;}
    if(msg==WM_DESTROY){PostQuitMessage(0);return 0;}
    return DefWindowProcW(hwnd,msg,w,l);
}
struct PreviewWindow{
    HWND hwnd{};
    ~PreviewWindow(){if(hwnd&&IsWindow(hwnd))DestroyWindow(hwnd);}
    void open(unsigned width,unsigned height){
        WNDCLASSW wc{};wc.lpfnWndProc=previewProc;wc.hInstance=GetModuleHandleW(nullptr);
        wc.lpszClassName=L"LarpFGZeroFGPreview020";wc.hCursor=LoadCursor(nullptr,IDC_ARROW);
        require(RegisterClassW(&wc)!=0,"Register preview class failed");
        double scale=std::min({1.0,960.0/width,720.0/height});
        constexpr DWORD style=WS_OVERLAPPED|WS_CAPTION|WS_SYSMENU|WS_MINIMIZEBOX;
        RECT r{0,0,LONG(width*scale),LONG(height*scale)};
        AdjustWindowRect(&r,style,FALSE);
        hwnd=CreateWindowExW(0,wc.lpszClassName,L"LarpFG ZeroFG - generated frame preview (Esc to stop)",style,
                             CW_USEDEFAULT,CW_USEDEFAULT,r.right-r.left,r.bottom-r.top,nullptr,nullptr,wc.hInstance,nullptr);
        require(hwnd!=nullptr,"Create preview window failed");
        // Capture a specific source HWND, not a display. Affinity is additional protection.
        if(!SetWindowDisplayAffinity(hwnd,0x11))report("preview_affinity=unavailable (window-only capture)");
        ShowWindow(hwnd,SW_SHOWNOACTIVATE);
    }
    bool pump(){
        MSG m{};
        while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)){
            if(m.message==WM_QUIT)return false;
            TranslateMessage(&m);DispatchMessageW(&m);
        }
        return IsWindow(hwnd)!=FALSE;
    }
};
struct CaptureSession{
    capture::Direct3D11CaptureFramePool pool{nullptr};
    capture::GraphicsCaptureSession session{nullptr};
    ~CaptureSession(){try{if(session)session.Close();if(pool)pool.Close();}catch(...){}}
};
void runLive(Bench& b){
    Apartment apt;
    require(capture::GraphicsCaptureSession::IsSupported(),"Windows Graphics Capture is unsupported");
    HWND source=chooseWindow();
    auto factory=winrt::get_activation_factory<capture::GraphicsCaptureItem,IGraphicsCaptureItemInterop>();
    capture::GraphicsCaptureItem item{nullptr};
    hr(factory->CreateForWindow(source,winrt::guid_of<capture::GraphicsCaptureItem>(),winrt::put_abi(item)),"CreateForWindow");
    auto size=item.Size();
    require(size.Width>=64&&size.Height>=64&&size.Width<=3840&&size.Height<=2160,"Supported preview size: 64x64 to 3840x2160");
    b.w=unsigned(size.Width);b.h=unsigned(size.Height);
    VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 p{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,&id};
    b.api.vkGetPhysicalDeviceProperties2(b.gpu.id,&p);
    require(id.deviceLUIDValid,"Vulkan device LUID unavailable");
    com_ptr<IDXGIFactory2> dxgi;
    hr(CreateDXGIFactory1(__uuidof(IDXGIFactory2),dxgi.put_void()),"CreateDXGIFactory");
    com_ptr<IDXGIAdapter1> adapter;
    for(UINT i=0;;++i){
        com_ptr<IDXGIAdapter1> candidate;
        HRESULT rc=dxgi->EnumAdapters1(i,candidate.put());
        if(rc==DXGI_ERROR_NOT_FOUND)break;
        hr(rc,"EnumAdapters1");
        DXGI_ADAPTER_DESC1 desc{};hr(candidate->GetDesc1(&desc),"GetDesc1");
        if(std::memcmp(&desc.AdapterLuid,id.deviceLUID,VK_LUID_SIZE)==0){adapter=candidate;break;}
    }
    require(bool(adapter),"No matching DXGI adapter; refusing cross-adapter copy");
    com_ptr<ID3D11Device> d3d;
    com_ptr<ID3D11DeviceContext> ctx;
    hr(D3D11CreateDevice(adapter.get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        nullptr,0,D3D11_SDK_VERSION,d3d.put(),nullptr,ctx.put()),"D3D11CreateDevice");
    auto multithread=ctx.as<ID3D11Multithread>();
    multithread->SetMultithreadProtected(TRUE);
    uint32_t familyCount=0;
    b.api.vkGetPhysicalDeviceQueueFamilyProperties(b.gpu.id,&familyCount,nullptr);
    std::vector<VkQueueFamilyProperties> families(familyCount);
    b.api.vkGetPhysicalDeviceQueueFamilyProperties(b.gpu.id,&familyCount,families.data());
    bool hasBlitQueue=false;
    for(uint32_t i=0;i<familyCount;++i)if((families[i].queueFlags&(VK_QUEUE_GRAPHICS_BIT|VK_QUEUE_COMPUTE_BIT))==
        (VK_QUEUE_GRAPHICS_BIT|VK_QUEUE_COMPUTE_BIT)){
        b.gpu.family=i;b.gpu.bits=families[i].timestampValidBits;hasBlitQueue=true;
        if(b.gpu.bits)break;
    }
    require(hasBlitQueue,"Live preview needs a graphics+compute queue for format conversion");
    report("live_queue=",b.gpu.family," timestamp_bits=",b.gpu.bits);
    b.prepareDevice(true);
    VkFormatProperties bp{},fp{};
    b.api.vkGetPhysicalDeviceFormatProperties(b.gpu.id,sharedFormat,&bp);
    b.api.vkGetPhysicalDeviceFormatProperties(b.gpu.id,format,&fp);
    require((bp.optimalTilingFeatures&(VK_FORMAT_FEATURE_BLIT_SRC_BIT|VK_FORMAT_FEATURE_BLIT_DST_BIT))==
        (VK_FORMAT_FEATURE_BLIT_SRC_BIT|VK_FORMAT_FEATURE_BLIT_DST_BIT),"BGRA blit unavailable");
    require((fp.optimalTilingFeatures&VK_FORMAT_FEATURE_BLIT_DST_BIT)!=0,"RGB10 blit unavailable");
    b.texture(b.frames[0],false);b.texture(b.frames[1],false);b.texture(b.out,true);b.prepareEngine();
    SharedImage input(b),output(b);
    input.create(d3d.get(),VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    output.create(d3d.get(),VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    PreviewWindow window;window.open(b.w,b.h);
    DXGI_SWAP_CHAIN_DESC1 sd{};sd.Width=b.w;sd.Height=b.h;sd.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count=1;sd.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;sd.BufferCount=2;
    sd.Scaling=DXGI_SCALING_STRETCH;sd.SwapEffect=DXGI_SWAP_EFFECT_FLIP_DISCARD;sd.AlphaMode=DXGI_ALPHA_MODE_IGNORE;
    com_ptr<IDXGISwapChain1> swap;
    hr(dxgi->CreateSwapChainForHwnd(d3d.get(),window.hwnd,&sd,nullptr,nullptr,swap.put()),"Preview swap chain");
    dxgi->MakeWindowAssociation(window.hwnd,DXGI_MWA_NO_ALT_ENTER);
    auto dxdev=d3d.as<IDXGIDevice>();
    com_ptr<IInspectable> inspectable;
    hr(CreateDirect3D11DeviceFromDXGIDevice(dxdev.get(),inspectable.put()),"WinRT D3D11 device");
    auto wdevice=inspectable.as<directx::Direct3D11::IDirect3DDevice>();
    CaptureSession cap;
    cap.pool=capture::Direct3D11CaptureFramePool::CreateFreeThreaded(wdevice,directx::DirectXPixelFormat::B8G8R8A8UIntNormalized,2,size);
    cap.session=cap.pool.CreateCaptureSession(item);
    cap.session.StartCapture();
    report("live_preview dimensions=",b.w,"x",b.h," same_adapter_luid=OK pixel_readback=none generated_only=1");
    uint64_t captured=0,generated=0,presented=0,seq=0;
    double elapsedCapture=0,elapsedSubmit=0,elapsedPresent=0;
    std::vector<double> times;times.reserve(120);
    auto start=Clock::now(),lastFrame=start,lastReport=start;
    auto duration=[](Clock::time_point a,Clock::time_point z){return std::chrono::duration<double,std::milli>(z-a).count();};
    auto summary=[&](){
        if(!generated)return;
        report("live_summary captured=",captured," generated=",generated," presented=",presented,
           " mean_capture_copy_cpu_ms=",elapsedCapture/captured,
           " mean_submit_wait_ms=",elapsedSubmit/captured," mean_present_cpu_ms=",elapsedPresent/generated);
        if(!times.empty()){auto [m,q]=stats(times);report("live_flow_gpu_ms median=",m," p95=",q," samples=",times.size());times.clear();}
    };
    bool havePrevious=false;
    unsigned write=0;
    while(window.pump()&&IsWindow(source)&&!IsIconic(source)){
        auto t0=Clock::now();
        auto frame=cap.pool.TryGetNextFrame();
        if(!frame){
            if(duration(lastFrame,Clock::now())>10000){report("live_stop=no_new_capture_frames");break;}
            Sleep(1);continue;
        }
        auto current=frame.ContentSize();
        if(current.Width!=size.Width||current.Height!=size.Height){report("live_stop=source_resized; restart preview");break;}
        auto access=frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
        com_ptr<ID3D11Texture2D> capturedTexture;
        hr(access->GetInterface(__uuidof(ID3D11Texture2D),capturedTexture.put_void()),"Capture texture");
        D3D11_TEXTURE2D_DESC desc{};capturedTexture->GetDesc(&desc);
        require(desc.Width>=b.w&&desc.Height>=b.h&&desc.Format==DXGI_FORMAT_B8G8R8A8_UNORM,"Unexpected capture texture");
        mutexWait(input.mutex.get(),0);
        D3D11_BOX box{0,0,0,b.w,b.h,1};
        ctx->CopySubresourceRegion(input.tex.get(),0,0,0,0,capturedTexture.get(),0,&box);
        ctx->Flush();
        hr(input.mutex->ReleaseSync(1),"Release capture mutex");
        const auto now=Clock::now();
        if(duration(lastFrame,now)>100&&havePrevious){havePrevious=false;seq+=3;}
        lastFrame=now;
        ++captured;elapsedCapture+=duration(t0,now);
        b.begin();
        VkMemoryBarrier reuse{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        reuse.srcAccessMask=VK_ACCESS_MEMORY_WRITE_BIT;reuse.dstAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
        b.api.vkCmdPipelineBarrier(b.cmd,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,1,&reuse,0,nullptr,0,nullptr);
        auto& dest=b.frames[write].desc;
        input.acquire(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,VK_ACCESS_TRANSFER_READ_BIT);
        b.transition(dest,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkImageBlit blit{};blit.srcSubresource=blit.dstSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
        blit.srcOffsets[1]=blit.dstOffsets[1]={int32_t(b.w),int32_t(b.h),1};
        b.api.vkCmdBlitImage(b.cmd,input.image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,dest.image,dest.layout,1,&blit,VK_FILTER_NEAREST);
        input.release(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,VK_ACCESS_TRANSFER_READ_BIT);
        b.transition(dest,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        if(havePrevious){
            b.transition(b.out.desc,VK_IMAGE_LAYOUT_GENERAL);
            auto prev=b.frames[write^1].desc,next=dest;prev.sequence=seq;next.sequence=seq+1;
            if(b.queries){
                b.api.vkCmdResetQueryPool(b.cmd,b.queries,0,2);
                b.api.vkCmdWriteTimestamp(b.cmd,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,b.queries,0);
            }
            check(b.engine->Interpolate(b.cmd,0,prev,next,0.5f,b.out.desc),"Live interpolate");
            if(b.queries)b.api.vkCmdWriteTimestamp(b.cmd,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,b.queries,1);
            b.transition(b.out.desc,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            output.acquire(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_ACCESS_TRANSFER_WRITE_BIT,generated==0);
            b.api.vkCmdBlitImage(b.cmd,b.out.desc.image,b.out.desc.layout,output.image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&blit,VK_FILTER_NEAREST);
            output.release(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_ACCESS_TRANSFER_WRITE_BIT);
        }
        VkDeviceMemory memories[]={input.mem,output.mem};
        uint64_t acquireKeys[]={1,0},releaseKeys[]={0,1};uint32_t timeouts[]={2000,2000};
        VkWin32KeyedMutexAcquireReleaseInfoKHR keyed{VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR};
        keyed.acquireCount=keyed.releaseCount=havePrevious?2:1;
        keyed.pAcquireSyncs=keyed.pReleaseSyncs=memories;keyed.pAcquireKeys=acquireKeys;keyed.pReleaseKeys=releaseKeys;
        keyed.pAcquireTimeouts=timeouts;
        double host=b.submit(&keyed,5'000'000'000ull);elapsedSubmit+=host;
        frame.Close();
        if(havePrevious){
            ++generated;
            uint64_t ticks[2]{};
            if(b.queries&&b.api.vkGetQueryPoolResults(b.device,b.queries,0,2,sizeof(ticks),ticks,sizeof(uint64_t),VK_QUERY_RESULT_64_BIT)==VK_SUCCESS){
                double ms=elapsed(ticks[0],ticks[1],b.gpu.bits,b.gpu.prop.limits.timestampPeriod,host);
                if(ms>0&&times.size()<1024)times.push_back(ms);
            }
            auto t=Clock::now();
            mutexWait(output.mutex.get(),1);
            {com_ptr<ID3D11Texture2D> back;hr(swap->GetBuffer(0,__uuidof(ID3D11Texture2D),back.put_void()),"Get preview back buffer");
             ctx->CopyResource(back.get(),output.tex.get());}
            ctx->Flush();hr(output.mutex->ReleaseSync(0),"Release output mutex");
            hr(swap->Present(1,0),"Preview present");++presented;elapsedPresent+=duration(t,Clock::now());
            ++seq;
        }
        havePrevious=true;write^=1;
        if(duration(lastReport,Clock::now())>=5000){summary();lastReport=Clock::now();}
    }
    summary();
    report("live_finished captured=",captured," generated=",generated," presented=",presented," (generated preview only; no game FPS)");
    require(generated>0,"No generated frames were presented");
}
