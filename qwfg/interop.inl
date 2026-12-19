// SPDX-License-Identifier: MIT
constexpr VkFormat sharedFormat=format;
constexpr auto handleType=VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;
struct SharedImage {
    Bench& b;
    com_ptr<ID3D11Texture2D> tex;
    com_ptr<IDXGIKeyedMutex> mutex;
    VkImage image{};
    zerofg::Image desc{};
    bool written=false;
    VkDeviceMemory mem{};
    SharedImage(Bench& bench):b(bench){}
    ~SharedImage(){
        if(desc.view)b.api.vkDestroyImageView(b.device,desc.view,nullptr);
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
        auto caps=ep.externalMemoryProperties;
        auto limits=props.imageFormatProperties;
        Import support{(caps.externalMemoryFeatures&VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT)!=0,
            (caps.compatibleHandleTypes&handleType)!=0,(limits.sampleCounts&VK_SAMPLE_COUNT_1_BIT)!=0,
            limits.maxExtent.width,limits.maxExtent.height};
        require(support.accepts(b.w,b.h),"Unsupported BGRA NT-handle configuration");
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
        VkPhysicalDeviceMemoryProperties mp{};b.api.vkGetPhysicalDeviceMemoryProperties(b.gpu.id,&mp);
        uint32_t local=0;
        for(uint32_t i=0;i<mp.memoryTypeCount;++i)
            if(mp.memoryTypes[i].propertyFlags&VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)local|=1u<<i;
        int index=memoryIndex(req.memoryTypeBits,hp.memoryTypeBits,local);
        require(index>=0,"No device-local shared image memory");
        VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
        dedicated.image=image;
        VkImportMemoryWin32HandleInfoKHR imp{VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR,&dedicated};
        imp.handleType=handleType;imp.handle=handle;
        VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,&imp};alloc.allocationSize=req.size;alloc.memoryTypeIndex=index;
        check(b.api.vkAllocateMemory(b.device,&alloc,nullptr,&mem),"Import shared DX11 texture");
        check(b.api.vkBindImageMemory(b.device,image,mem,0),"Bind imported image");
        desc.image=image;desc.width=b.w;desc.height=b.h;desc.format=sharedFormat;
        desc.usage=usage;desc.creation_facts_known=true;
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image=image;vi.format=format;vi.viewType=VK_IMAGE_VIEW_TYPE_2D;vi.subresourceRange=color;
        check(b.api.vkCreateImageView(b.device,&vi,nullptr,&desc.view),"External view");
    }
    VkImageMemoryBarrier ownership(bool acquire,bool output){
        VkImageMemoryBarrier mb{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        mb.image=image;mb.subresourceRange=color;
        auto local=output?b.outputLayout():b.inputLayout();
        auto access=output?VK_ACCESS_TRANSFER_WRITE_BIT:
            (b.reduced&&!b.useQwEngine?VK_ACCESS_TRANSFER_READ_BIT:VK_ACCESS_SHADER_READ_BIT);
        desc.layout=local;
        // D3D11 implies GENERAL externally, including the first real. Only
        // the first output is allowed to discard undefined contents.
        mb.oldLayout=acquire?(output&&!written?VK_IMAGE_LAYOUT_UNDEFINED:VK_IMAGE_LAYOUT_GENERAL):local;
        mb.newLayout=acquire?local:VK_IMAGE_LAYOUT_GENERAL;
        mb.srcQueueFamilyIndex=acquire?VK_QUEUE_FAMILY_EXTERNAL:b.gpu.family;
        mb.dstQueueFamilyIndex=acquire?b.gpu.family:VK_QUEUE_FAMILY_EXTERNAL;
        if(acquire)mb.dstAccessMask=access;else mb.srcAccessMask=access;
        written=true;
        return mb;
    }
    void lock(uint64_t key){
        auto r=mutex->AcquireSync(key,100);
        require(r==S_OK,"DXGI shared acquire failed "+std::to_string(uint32_t(r)));
    }
    void unlock(uint64_t key){hr(mutex->ReleaseSync(key),"DXGI shared release");}
};
// All accesses to a shared texture are bracketed by the keyed mutex.
// Flush submits the read on the D3D queue. The keyed handoff, not Flush,
// orders the next writer. Only the worker may execute this transaction.
template<class Copy>
Us consumeOutputChecked(ID3D11DeviceContext* ctx,IDXGIKeyedMutex* mutex,WorkerPhases* phases,Copy copy){
    Us cost=-1;
    Us start=phases?nowUs():0;
    if(copy()){
        Us t=nowUs();ctx->Flush();cost=nowUs()-t;
        if(phases){phases->outputCopy=t-start;phases->outputFlush=cost;}
    }
    Us releaseStart=phases?nowUs():0;
    hr(mutex->ReleaseSync(0),"Output key release");
    if(phases)phases->outputRelease=nowUs()-releaseStart;
    return cost;
}
Us consumeOutput(ID3D11DeviceContext* ctx,ID3D11Texture2D* dst,ID3D11Texture2D* shared,IDXGIKeyedMutex* mutex,
                 WorkerPhases* phases=nullptr){
    return consumeOutputChecked(ctx,mutex,phases,[&]{
        if(!dst)return false;
        ctx->CopyResource(dst,shared);
        return true;
    });
}
struct Job {Real a,b;Us deadline;WorkerPhases* phases=nullptr;Us enqueued=0;Id epoch=0;float phase=0.5f;unsigned slotIndex=0;bool allowCameraWarp=true;};
// Only value data crosses the submit/retire boundary. The Win32 key
// arrays, barrier context and callbacks all expire at QueueSubmit return.
struct Flight {
    Job job;
    Id id;
    Us picked;
    Id inputAId=0;
    Us releasedInputs=0;
    bool cached=false,cachedB=false,privateA=false;
    bool sharedAValid=false,sharedBValid=false;
    unsigned slotA=0,slotB=1;
    Bench::Sample sample{};
    Us key=0,flush=0,context=0;
    bool reuseCanceled=false;
    unsigned flightSlot=0;
    bool hasFlightSlot=false;
    float phase=0.5f;
    unsigned slotIndex=0;
    void recordInputs(Metrics& m)const{
        m.keyIn.add(key/1e3);m.flush.add(flush/1e3);m.inputContext.add(context/1e3);
        m.inputCopies+=cachedB?0:(cached?1:2);
        m.cacheReuseAfterCancel+=reuseCanceled;
    }
};
struct Interop {
    Bench vk;
    SharedImage input[2]{{vk},{vk}};
    SharedImage output{vk};
    com_ptr<ID3D11Texture2D> result;
    std::array<com_ptr<ID3D11Texture2D>,3> resultRing{};
    InputCache cache;
    BackendRecovery recovery;
    Id pairEpoch=0;
    SubmitReserve reserve;
    double lastGpuMs=0;
    BoundedFlightRing<1> flightRing{};
    SubmissionTiming lastSubmission{};
    // QW-04: bound how many consecutive deadline misses adaptive resolution may defer Compat fallback.
    static constexpr unsigned kMaxAdaptiveDeferredMisses = 6;
    unsigned adaptiveDeferredMisses = 0;
    com_ptr<ID3D11Multithread> mt;
    void open(Graphics& g,const Config& cfg){
        vk.open();
        Options options; options.list=true;
        vk.select(options);
        bool found=false;
        for(auto& adapter:vk.adapters){
            VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
            VkPhysicalDeviceProperties2 p{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,&id};
            vk.api.vkGetPhysicalDeviceProperties2(adapter.id,&p);
            if(adapter.hardware()&&compatibleLuid(id.deviceLUIDValid,&cfg.luid,id.deviceLUID)){
                require(adapter.reason.empty(),adapter.reason);
                vk.gpu=adapter;found=true;break;
            }
        }
        require(found,"Vulkan and D3D11 device LUID mismatch");
        vk.configure(g.w,g.h,cfg.scale);vk.prepareDevice(true);
        require(vk.api.vkGetMemoryWin32HandlePropertiesKHR!=nullptr,"Win32 import entry point missing");
        for(auto& i:input)i.create(g.dev.get(),VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT|
            (vk.reduced?VK_IMAGE_USAGE_TRANSFER_SRC_BIT:0));
        output.create(g.dev.get(),VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
        if(!cfg.alpha50)result=g.texture();
        if(cfg.alpha50)for(auto& rt:resultRing)rt=g.texture();
        mt=g.ctx.as<ID3D11Multithread>();
        recovery.missesToFallback=3;
        recovery.minQwDwellUs=2000000;
        if(cfg.alpha50){
            qw::QwEngineConfig qwCfg{};
            qwCfg.multiplier=cfg.multiplier;
            qwCfg.experimentalCameraWarp=cfg.experimentalCameraWarp;
            if(vk.prepareQwEngine(qwCfg,logPath("shaders"))){
                report("qw_engine_active=1 multiplier=",multiplierModeName(cfg.multiplier),
                       " camera_warp=",cfg.experimentalCameraWarp);
            }else{
                require(cfg.autoBackend,"Locked QW backend unavailable");
                report("qw_engine_init_failed=1 reason=missing_or_invalid_qw_shaders_or_device fallback=alpha41_zerofg");
            }
        }
        vk.prepareEngine();
        report("Vulkan=",vk.gpu.prop.deviceName," driver_raw=",vk.gpu.prop.driverVersion,
            " queue=",vk.gpu.family," timestamp_bits=",vk.gpu.bits,
            " LUID_match=1 D3D11_TEXTURE dedicated=1 mode=ReallyZero/Compat + cleanup barrier interop_barriers=batched");
    }
    struct Transfer {
        Bench& vk;
        SharedImage &a,&b,&out;
        Keys keys;
        void barriers(bool acquire){
            VkImageMemoryBarrier images[3]{};
            if(!keys.first)images[0]=a.ownership(acquire,false);
            images[1]=b.ownership(acquire,false);
            images[2]=out.ownership(acquire,true);
            auto reuse=Bench::scratchReuse();
            vk.api.vkCmdPipelineBarrier(vk.cmd,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,acquire?1u:0u,
                acquire?&reuse:nullptr,0,nullptr,keys.count(),images+keys.first);
        }
        static void release(void* arg){static_cast<Transfer*>(arg)->barriers(false);}
    };
    bool launch(Session& s,Graphics& g,Flight& flight,const Publication& pub){
        auto& job=flight.job;
        auto* phases=job.phases;
        const Id id=job.b->frame.id;
        flight.inputAId=job.a->frame.id;
        auto fresh=[&](Us margin){
            return pub.accepts(id)&&s.running()&&focused(s.cfg.target)&&
                   s.ticketValid(job.epoch)&&copyBudget(nowUs(),job.deadline,margin);
        };
        const Us remaining=s.cfg.dynamic28?reserve.margin(nowUs(),job.deadline-job.enqueued):300;
        const Us beforeCopy=std::max<Us>(500,remaining);
        if(!fresh(beforeCopy))return false;
        // Worker admission is serialized through fence retirement and output release.
        if(s.cfg.alpha50 && (pairEpoch!=job.epoch || job.slotIndex==0)){
            vk.qwEngine.invalidatePair();
            if(pairEpoch!=job.epoch){cache={};pairEpoch=job.epoch;adaptiveDeferredMisses=0;}
            const int64_t probeBudgetUs=std::max<int64_t>(0,job.deadline-job.enqueued);
            if(recovery.probe(job.slotIndex,nowUs(),probeBudgetUs)){
                vk.useQwEngine=true;
                reserve={};
                adaptiveDeferredMisses=0;
                report("backend=qw reason=healthy_compat_probe");
            }
        }
        unsigned slotA=cache.front,slotB=cache.front^1;
        bool exactPairCached=false;
        if(s.cfg.alpha50 && cache.hitPair(job.a->frame.id,id,job.epoch)){
            cache.slotOf(job.a->frame.id,job.epoch,slotA);
            cache.slotOf(id,job.epoch,slotB);
            exactPairCached=(slotA!=slotB);
        }
        auto& a=input[slotA];auto& b=input[slotB];
        const bool privateA=!vk.useQwEngine&&s.cfg.dynamic28&&vk.hasScaledInput(job.a->frame.id);
        const bool sharedHitA=exactPairCached||cache.hitSlot(slotA,job.a->frame.id,job.epoch);
        const bool cached=exactPairCached||privateA||sharedHitA;
        const bool cachedB=exactPairCached;
        // GPT-01: track whether the *shared* textures actually contain frame A / frame B.
        // If privateA is used and sharedHitA is false, input[slotA] was NOT updated and must NOT be stamped.
        const bool sharedAValid=exactPairCached||sharedHitA||!cached;
        const bool sharedBValid=true; // either exactPairCached (already verified) or copied & flushed below
        const bool reuseCanceled=exactPairCached?(cache.slotCanceled[slotA]||cache.slotCanceled[slotB]):(!privateA&&sharedHitA&&cache.slotCanceled[slotA]);
        // Copy only missing slots. When both A and B already match the current
        // (A, B, epoch) pair on an extra phase, skip D3D CopyResource, Flush and mutex waits.
        Us lockStart=nowUs();
        if(!cached)a.lock(0);
        if(!cachedB){
            try{b.lock(0);}catch(...){if(!cached)a.unlock(0);throw;}
        }
        Us lockCost=nowUs()-lockStart;
        if(phases)phases->inputKey=lockCost;
        // The keyed waits can consume the remaining budget. Never submit
        // a pixel copy or flush if the ticket is already obsolete.
        auto abandonUntouched=[&]{
            Us start=phases?nowUs():0;
            if(!cached)a.unlock(0);
            if(!cachedB)b.unlock(0);
            if(phases){phases->inputRelease=nowUs()-start;phases->inputCopies=0;}
            s.count([&](Metrics& m){m.keyIn.add(lockCost/1e3);m.inputAvoided+=cachedB?2:(cached?1:2);++m.inputAbortBeforeCopy;});
        };
        if(!fresh(beforeCopy)){abandonUntouched();return false;}
        CopyTiming copyTiming;
        bool copied=cachedB;
        Us copyStart=nowUs();
        auto before=copyStart,flushed=copyStart;
        if(!cachedB){
            {
                ContextGuard guard(mt.get(),copyTiming);
                // The context lock itself can stall behind capture or Present.
                // Only check the clock, publication and stop here; never take a
                // session mutex or wait for a keyed mutex/GPU while holding it.
                if(copyBudget(guard.entered,job.deadline,beforeCopy)&&pub.accepts(id)&&s.running()&&s.ticketValid(job.epoch)){
                    if(!cached)g.ctx->CopyResource(a.tex.get(),job.a->tex.get());
                    g.ctx->CopyResource(b.tex.get(),job.b->tex.get());
                    copyStart=guard.entered;
                    copied=true;
                }
            }
            if(!copied){
                if(phases)phases->inputContext=copyTiming.enter;
                s.count([&](Metrics& m){m.inputContext.add(copyTiming.enter/1000.);});
                abandonUntouched();return false;
            }
            before=nowUs();
            g.ctx->Flush(); // publish shared writes together before cross-API release
            flushed=nowUs();
        }
        if(phases){
            phases->inputContext=copyTiming.enter;
            phases->inputCopies=cachedB?0:(cached?1:2);
            phases->inputCopy=cachedB?0:(before-copyStart);
            phases->inputFlush=cachedB?0:(flushed-before);
        }
        flight.cached=cached;flight.cachedB=cachedB;flight.privateA=privateA;flight.reuseCanceled=reuseCanceled;
        flight.sharedAValid=sharedAValid;flight.sharedBValid=sharedBValid;
        flight.slotA=slotA;flight.slotB=slotB;
        flight.key=lockCost;flight.flush=flushed-before;flight.context=copyTiming.enter;
        bool submit=fresh(remaining);
        if(submit&&s.cfg.alpha50&&!flightRing.canAcquire()){
            submit=false;
            s.count([](Metrics& m){++m.gpuHolds;});
        }
        Us releaseStart=phases?nowUs():0;
        if(!cached)a.unlock(submit?1:0);
        if(!cachedB)b.unlock(submit?1:0);
        Us releasedInputs=phases?nowUs():0;
        if(phases)phases->inputRelease=releasedInputs-releaseStart;
        if(!submit){
            // Keep copied & flushed slots cached for potential exact pair reuse.
            // GPT-01: never stamp input[slotA] when privateA skipped copying into the shared texture.
            cache.publishPair(slotA,job.a->frame.id,sharedHitA?cache.slotCanceled[slotA]:true,
                              slotB,id,true,job.epoch,
                              sharedAValid,sharedBValid);
            s.count([&](Metrics& m){flight.recordInputs(m);++m.cachedAfterCancel;});
            return false;
        }
        // From here the worker must drain key 1, even after cancellation.
        a.desc.sequence=job.a->frame.id;b.desc.sequence=id;
        vk.begin();
        Transfer transfer{vk,a,b,output,Keys(cached,privateA,cachedB)};
        transfer.barriers(true);
        VkDeviceMemory mem[]={a.mem,b.mem,output.mem};
        auto& keys=transfer.keys;
        uint32_t timeout[]={250,250,250};
        VkWin32KeyedMutexAcquireReleaseInfoKHR k{VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR};
        k.acquireCount=k.releaseCount=keys.count();
        k.pAcquireSyncs=k.pReleaseSyncs=mem+keys.first;
        k.pAcquireKeys=keys.acquire+keys.first;k.pReleaseKeys=keys.release+keys.first;
        k.pAcquireTimeouts=timeout+keys.first;
        // D3D input reads are already flushed and any later slot writes
        // use the same ordered context. Vulkan sees only imported/private
        // images. Release the worker's capture leases during GPU execution.
        Bench::QueuedWork retire{[](void* data) noexcept {
            auto& j=*static_cast<Job*>(data);
            j.a.reset();j.b.reset();
        },&job};
        flight.hasFlightSlot=flightRing.tryAcquire(id,job.epoch,nowUs(),flight.flightSlot);
        require(flight.hasFlightSlot,"GPU flight slot unavailable");
        flight.phase=job.phase;
        flight.slotIndex=job.slotIndex;
        try{
            flight.sample=vk.execute(a.desc,b.desc,output.desc,true,&k,Transfer::release,&transfer,true,
                                     s.cfg.dynamic28?&retire:nullptr,s.cfg.pipeline29,job.phase,job.allowCameraWarp);
        }catch(...){
            if(flight.hasFlightSlot){
                if(!vk.lastSubmitAttempted){
                    flightRing.releaseUnused(flight.flightSlot,id,job.epoch);
                    vk.releaseUnusedCmdSlot();
                }else{
                    flightRing.retire(flight.flightSlot,id,job.epoch,
                        vk.uncertain?FenceRetirementState::timedOut:FenceRetirementState::deviceLost);
                }
                flight.hasFlightSlot=false;
            }
            throw;
        }
        flight.releasedInputs=releasedInputs;
        // Hand off without taking the session metrics lock after submit.
        // finish accounts for these immutable inputs after retirement.
        return true;
    }
    bool finish(Session& s,Graphics& g,Flight& flight,const Publication& pub,bool& changedScale){
        auto& job=flight.job;
        auto* phases=job.phases;
        const Id id=flight.id;
        Bench::Sample duration;
        try{
            duration=s.cfg.pipeline29?vk.retire(flight.sample):flight.sample;
        }catch(...){
            if(flight.hasFlightSlot)
                flightRing.retire(flight.flightSlot,id,job.epoch,
                    vk.uncertain?FenceRetirementState::timedOut:FenceRetirementState::deviceLost);
            throw;
        }
        auto fresh=[&]{
            return pub.accepts(id)&&s.running()&&focused(s.cfg.target)&&
                   s.ticketValid(job.epoch)&&copyBudget(nowUs(),job.deadline);
        };
        // A timestamp outside the full submit/wait interval is not trustworthy.
        lastGpuMs=std::isfinite(duration.gpu_ms)&&duration.gpu_ms>0&&
            duration.gpu_ms<=duration.host_ms+0.25?duration.gpu_ms:0;
        cache.publishPair(flight.slotA,flight.inputAId,false,flight.slotB,id,false,job.epoch,flight.sharedAValid,flight.sharedBValid);
        const double completion=vk.fenceMs+(s.cfg.pipeline29?vk.overlapMs:0.);
        const double gpuMs=s.cfg.pipeline29?lastGpuMs:duration.gpu_ms;
        if(flight.hasFlightSlot){
            flightRing.retire(flight.flightSlot,id,job.epoch,
                vk.uncertain?FenceRetirementState::timedOut:FenceRetirementState::waitedOk);
        }
        Us keyStart=nowUs();
        output.lock(1);
        Us acquired=nowUs();
        // Only expose a normal D3D texture. The presenter never waits on
        // an external mutex and never holds one while calling DXGI.
        bool timely=fresh();
        Us outputUs;
        if(s.cfg.pipeline29&&timely){
            outputUs=consumeOutputChecked(g.ctx.get(),output.mutex.get(),phases,[&]{
                CopyTiming copyTiming;
                ContextGuard guard(mt.get(),copyTiming);
                // Revalidate after potentially waiting for the context.
                // Do not acquire session/keyed locks or flush while holding it.
                timely=copyBudget(guard.entered,job.deadline)&&pub.accepts(id)&&
                       s.running()&&s.ticketValid(job.epoch);
                if(timely){
                    auto* dstTex=s.cfg.alpha50?resultRing[flight.slotIndex%3].get():result.get();
                    g.ctx->CopyResource(dstTex,output.tex.get());
                }
                return timely;
            });
        }else{
            auto* dstTex=s.cfg.alpha50?resultRing[flight.slotIndex%3].get():result.get();
            outputUs=consumeOutput(g.ctx.get(),timely?dstTex:nullptr,output.tex.get(),output.mutex.get(),phases);
        }
        Us released=nowUs();
        if(phases){
            phases->vulkan(keyStart-flight.releasedInputs,vk.queueMs,vk.fenceMs,duration.gpu_ms);
            phases->outputKey=acquired-keyStart;
            phases->resultHost=released-acquired;
        }
        s.count([&](Metrics& m){
            if(s.cfg.pipeline29){
                m.submitToFence.add(vk.overlapMs+vk.fenceMs);
                m.fenceWaitFallback+=!vk.fenceReady;
                m.canceledDrains+=!timely;
            }
            flight.recordInputs(m);
            m.overlap.add(vk.overlapMs);m.fenceReady+=vk.fenceReady;
            m.privateHits+=flight.privateA;m.deadlineMisses+=released>=job.deadline;
            m.keyOut.add((acquired-keyStart)/1e3);
            m.resultHost.add((released-acquired)/1e3);
            m.queue.add(vk.queueMs);m.fence.add(vk.fenceMs);
            if(gpuMs>0)m.fenceResidual.add(std::max(0.,vk.queueMs+completion-gpuMs));
            ++m.completed;m.cached+=flight.cached;
            if(outputUs>=0)m.outputFlush.add(outputUs/1000.);
            m.submit.add(duration.host_ms);
            if(gpuMs>0)m.flow.add(gpuMs);
            if(vk.useQwEngine){
                m.qwEngineActive=true;
                m.overloadFallback=false;
                ++m.synthCount;
                if(!duration.motion_reused){++m.prepCount;m.pairSynth=0;}
                ++m.pairSynth;
                m.pairB=id;
                m.qwEngineFailed=false;
                if(!duration.motion_reused&&gpuMs>0&&duration.motion_ms>0.0)m.motionEst.add(duration.motion_ms);
                if(gpuMs>0&&duration.synth_ms>0.0)m.synthesis.add(duration.synth_ms);
                m.motionReuseHits+=duration.motion_reused;
                m.lastPhase=flight.phase;
                m.cameraWarpRequested=vk.qwEngine.config.experimentalCameraWarp;
                m.cameraWarpDispatched=duration.cam_warp_dispatched;
                m.cameraWarpState=duration.cam_warp_state;
                m.cameraWarpFallback=duration.cam_warp_fallback;
                if(duration.cam_warp_dispatched){
                    ++m.camWarpDispatchedCount;
                    if(gpuMs>0&&duration.cam_reduce_ms>0.0)m.camReduce.add(duration.cam_reduce_ms);
                    if(gpuMs>0&&duration.cam_warp_ms>0.0)m.camWarp.add(duration.cam_warp_ms);
                }else if(m.cameraWarpRequested){
                    ++m.camWarpFallbackCount;
                }
            }else if(s.cfg.alpha50){
                m.qwEngineActive=false;
                m.overloadFallback=recovery.fallback;
                m.qwEngineFailed=!recovery.fallback;
                m.cameraWarpRequested=s.cfg.experimentalCameraWarp;
                m.cameraWarpDispatched=false;
                m.cameraWarpState=s.cfg.experimentalCameraWarp?CameraWarpState::fallback:CameraWarpState::off;
                m.cameraWarpFallback=!s.cfg.experimentalCameraWarp?CameraWarpFallbackReason::disabled:
                    recovery.fallback?CameraWarpFallbackReason::gpuOverload:CameraWarpFallbackReason::unavailable;
            }
            m.downscales+=duration.shrinks;
            m.upscales+=vk.reduced&&!vk.useQwEngine;
            m.work=vk.work;m.activeHalf=vk.activeHalf;
            if(vk.useQwEngine){
                m.qwProcW=vk.qwEngine.processingWidth();
                m.qwProcH=vk.qwEngine.processingHeight();
                m.qwProcScale=vk.qwEngine.processingScale();
                m.qwResSwitches=vk.qwEngine.resolutionSwitchCount;
                m.qwResReason=vk.qwAdaptiveRes.lastReason;
            }
            m.backendSwitchReason=recovery.lastSwitchReason;
            m.backendSwitchesToCompat=recovery.switchToCompatCount;
            m.backendSwitchesToQw=recovery.switchToQwCount;
            if(vk.reduced&&!vk.useQwEngine){if(vk.activeHalf)++m.halfJobs;else ++m.balancedJobs;}
            if(vk.reduced&&!vk.useQwEngine&&gpuMs>0){
                m.down.add(duration.down);m.engine.add(duration.core);m.up.add(duration.up);
            }
        });
        const bool delivered=timely&&fresh();
        lastSubmission=SubmissionTiming::fromMeasured(
            flight.picked-job.enqueued,vk.queueMs,
            s.cfg.pipeline29?vk.overlapMs:0.0,vk.fenceMs,gpuMs,
            released-keyStart,vk.fenceReady,
            vk.uncertain?FenceRetirementState::timedOut:FenceRetirementState::waitedOk);
        if(s.cfg.alpha50){
            const Us bdgUs=job.deadline-job.enqueued;
            const bool qpValid=lastSubmission.gpuComputeValid&&lastSubmission.queueDelayValid&&bdgUs>0;
            const double qp=qpValid?std::clamp(double(lastSubmission.gpuComputeUs+lastSubmission.queueDelayUs)/double(bdgUs),0.0,1.0):-1.0;
            s.count([&](Metrics& m){
                m.queuePressureValid=qpValid;
                m.queuePressure=qp;
            });
            std::lock_guard priorityLock(s.priorityMutex);
            if(s.running()&&s.ticketValid(job.epoch)&&s.cfg.gpuPriorityMode!=GpuPriorityMode::normal){
                if(auto dx=g.dev.try_as<IDXGIDevice>()){
                    const bool ok=s.gpuPriority.applyIfNeeded(
                        released,lastSubmission.gpuComputeValid,gpuMs,vk.fenceMs,qp,qpValid,
                        [&](int target){return SUCCEEDED(dx->SetGPUThreadPriority(target));});
                    if(!ok){
                        report("gpu_priority_apply_failed=1 requested=",s.gpuPriority.requestedDxgiPriority,
                               " applied=",s.gpuPriority.appliedDxgiPriority,
                               " state=",gpuPriorityStateName(s.gpuPriority.appliedState));
                    }
                    s.count([&](Metrics& m){m.gpuPriorityState=s.gpuPriority.appliedState;});
                }
            }
        }
        if(s.cfg.dynamic28)reserve.observe(Us(completion*1000),released);
        // Alpha 5.2 Rev 2: allow QW Adaptive Resolution to step down before falling back to Compat,
        // unless the current job timed out / is uncertain or we are already at the lowest tier (0.50x).
        bool qwSteppedDown=false;
        const bool missedDeadline=(released>=job.deadline);
        if(vk.useQwEngine){
            const int64_t qUs=std::max<int64_t>(0,static_cast<int64_t>((completion-gpuMs)*1000.0));
            const int64_t gUs=gpuMs>0.0?static_cast<int64_t>(gpuMs*1000.0):0;
            const int64_t bUs=std::max<int64_t>(0,job.deadline-job.enqueued);
            recovery.recordQwCost(gUs,qUs,bUs);
        }
        if(vk.useQwEngine && vk.scale==Scale::adaptive && vk.qwEngine.isAvailable() && !vk.uncertain){
            const double request=(released-job.enqueued)/1000.,budget=(job.deadline-job.enqueued)/1000.;
            const size_t prevTier=vk.qwAdaptiveRes.tier;
            // QW-R5: pass motion_reused so cheap reused synthesis phases do not inflate recovery headroom.
            if(vk.qwAdaptiveRes.observe(gpuMs,completion,request,budget,delivered,released,duration.motion_reused)){
                const float nextScale=vk.qwAdaptiveRes.currentScale();
                if(vk.qwEngine.setProcessingScale(nextScale)){
                    qwSteppedDown=(vk.qwAdaptiveRes.tier>prevTier);
                    reserve={};
                    changedScale=true;
                    if(qwSteppedDown){
                        // Give the newly lowered QW resolution a clean dwell window before backend fallback.
                        recovery.misses=0;
                        recovery.lastSwitchAtUs=released;
                        adaptiveDeferredMisses=0;
                    }
                    s.count([&](Metrics& m){
                        ++m.scaleSwitches;
                        m.qwProcW=vk.qwEngine.processingWidth();
                        m.qwProcH=vk.qwEngine.processingHeight();
                        m.qwProcScale=vk.qwEngine.processingScale();
                        m.qwResSwitches=vk.qwEngine.resolutionSwitchCount;
                        m.qwResReason=vk.qwAdaptiveRes.lastReason;
                    });
                    report("qw_adaptive_scale=",nextScale,
                           " proc=",vk.qwEngine.processingWidth(),"x",vk.qwEngine.processingHeight(),
                           " out=",vk.qwEngine.outputWidth(),"x",vk.qwEngine.outputHeight(),
                           " reason=",vk.qwAdaptiveRes.lastReason,
                           " fence_ms=",vk.fenceMs," gpu_ms=",gpuMs);
                }
            }
        }
        // QW-04: never let adaptive resolution indefinitely block Compat fallback.
        // Only defer when a step-down just occurred OR valid GPU timestamps exist and
        // consecutive deferred misses remain below kMaxAdaptiveDeferredMisses.
        bool deferFallbackForAdaptive=false;
        if(vk.useQwEngine && vk.scale==Scale::adaptive && !vk.uncertain){
            if(qwSteppedDown){
                deferFallbackForAdaptive=true;
                adaptiveDeferredMisses=0;
            }else if(!missedDeadline){
                adaptiveDeferredMisses=0;
            }else if(gpuMs>0.0 &&
                     vk.qwAdaptiveRes.hasEffectiveLowerTier(
                         vk.qwEngine.outputWidth(), vk.qwEngine.outputHeight(),
                         vk.qwEngine.config.useFixedPixelBudget, vk.qwEngine.config.motionPixelBudget) &&
                     adaptiveDeferredMisses<kMaxAdaptiveDeferredMisses){
                ++adaptiveDeferredMisses;
                deferFallbackForAdaptive=true;
            }
        }
        const bool residualDominated=(gpuMs>0.0 && (completion-gpuMs)>gpuMs);
        const char* fallbackReason=vk.uncertain?"qw_fence_timeout":
            (gpuMs<=0.0)?"qw_deadlines_invalid_timestamp":
            residualDominated?"qw_completion_residual_high":
            vk.qwAdaptiveRes.canStepDown()?"qw_deadlines_deferred_exhausted":
            "qw_deadlines_exhausted_at_min_scale";
        if(s.cfg.alpha50 && s.cfg.autoBackend && vk.qwEngine.isAvailable() &&
           s.running() && s.ticketValid(job.epoch) && !deferFallbackForAdaptive &&
           recovery.retire(missedDeadline,released,vk.uncertain,fallbackReason)){
            // A missed result cannot publish. Keep both graphs alive until shutdown.
            vk.useQwEngine=false;
            vk.qwEngine.invalidatePair();
            reserve={};
            adaptiveDeferredMisses=0;
            changedScale=true; // reset the previous backend's cost history
            report("backend=alpha41 reason=",recovery.lastSwitchReason,
                   " backoff_level=",recovery.backoffLevel,
                   " retry_after_us=",recovery.retryAt,
                   " cooldown_us=",recovery.cooldownRemainingUs(released));
            return false;
        }
        if(vk.useQwEngine)return delivered;
        if(vk.scale!=Scale::adaptive)return delivered;
        const double request=(released-job.enqueued)/1000.,budget=(job.deadline-job.enqueued)/1000.;
        const bool change=s.cfg.dynamic28?
            vk.load.observeDynamic(gpuMs,completion,request,budget,delivered,released,s.cfg.pipeline29,s.cfg.stability41):
            vk.load.observe(duration.gpu_ms,vk.fenceMs,request,budget,delivered);
        if(change){
            reserve={};
            vk.selectHalf(vk.load.half);changedScale=true;
            s.count([&](Metrics& m){++m.scaleSwitches;m.work=vk.work;m.activeHalf=vk.activeHalf;});
            report("adaptive_scale_switch=",vk.path()," work=",vk.work.w,"x",vk.work.h,
                " reason=",vk.load.reason," fence_ms=",vk.fenceMs," gpu_ms=",duration.gpu_ms);
        }
        return delivered;
    }
};

// One admission across dispatch, GPU execution and output key return.
// CompletionSlot transfers exclusive ownership, never an extra GPU job.
// Publication under lock orders the result copy before presenter access.
struct Worker {
    Session& s;
    Graphics& g;
    std::unique_ptr<Interop> gpu;
    Event request;
    std::mutex lock;
    std::optional<Job> job;
    CompletionSlot<Flight> completions;
    bool busy=false;
    Publication pub;
    WorkerSample observed{};
    Id observedEpoch=0;
    Id activeId=0,activeEpoch=0,resultId=0,resultEpoch=0;
    unsigned activeSlot=0,resultSlot=0;
    // Called by the presenter under lock or after join. Only submitted
    // requests enter the estimator, including cancelled GPU work.
    void collect(Plan* plan,Us now,PhaseTrace* trace){
        if(!observed.id)return;
        if(plan&&plan->a29)now=nowUs(); // sampled under worker lock
        if(trace)trace->completed(observed,plan&&trace->tracks(observed.id)?nowUs():0);
        if(plan&&(!plan->a29||observedEpoch==s.focusEpoch.load())){
            if(observed.submitted)
                plan->sample(observed.duration,now,observed.budget,
                             observed.published,observed.finished,observed.changedScale,observed.stages);
            else if(plan->a2){
                plan->recovery={};
                if(plan->a23)plan->spikeRecovery.clear();
                if(plan->a27)plan->recovery27.aborted();
                if(plan->a28)plan->frameBudget={};
            }
        }
        observed={};
    }
    Worker(Session& session,Graphics& graphics):s(session),g(graphics){}
    ~Worker(){
        if(gpu&&gpu->vk.uncertain){
            // No safe Vulkan destruction after an unconfirmed fence. Do not
            // restart or issue new work. Process teardown reclaims this graph.
            s.quarantined=true;
            (void)gpu.release();
        }
    }
    bool available(Plan& plan,Us now,PhaseTrace* trace){
        std::lock_guard guard(lock);
        collect(&plan,now,trace);
        return gpu&&!busy;
    }
    void cancel(){
        std::lock_guard guard(lock);pub.cancel();resultId=0;resultEpoch=0; // Keep the cost of submitted work, even if publication was cancelled.
    }
    struct Snapshot {
        Id ready=0,rejected=0,activeId=0,activeEpoch=0,resultId=0,resultEpoch=0;
        unsigned activeSlot=0,resultSlot=0;
        bool busy=false,hasGpu=false;
    };
    Snapshot snapshot(Plan& plan,Us now,PhaseTrace* trace){
        std::lock_guard guard(lock);
        collect(&plan,now,trace);
        return {pub.ready,pub.rejected,activeId,activeEpoch,resultId,resultEpoch,activeSlot,resultSlot,busy,gpu!=nullptr};
    }
    ID3D11Texture2D* resultTexture(unsigned slot)const{return gpu?gpu->resultRing[slot%3].get():nullptr;}
    Completion poll(Plan& plan,Us now,PhaseTrace* trace){
        std::lock_guard guard(lock);
        collect(&plan,now,trace);
        return {pub.ready,pub.rejected};
    }
    void start(Job j){
        std::lock_guard guard(lock);
        require(!busy,"GPU admission invariant");
        busy=true;activeId=j.b->frame.id;activeEpoch=j.epoch;activeSlot=j.slotIndex;resultId=0;resultEpoch=0;resultSlot=0;
        pub.arm(activeId);j.enqueued=nowUs();job=std::move(j);request.set();
    }
    void loop(){
        HANDLE events[]={s.stop.h.get(),request.h.get()};
        while(s.running()){
            auto r=WaitForMultipleObjects(2,events,FALSE,INFINITE);
            if(r==WAIT_OBJECT_0)return;
            require(r==WAIT_OBJECT_0+1,"Worker wait failed");
            Job j;
            {std::lock_guard guard(lock);j=std::move(*job);job.reset();}
            const Id id=j.b->frame.id;
            Flight flight{std::move(j),id,nowUs()};
            const bool submitted=gpu->launch(s,g,flight,pub);
            if(submitted&&s.cfg.pipeline29){
                require(completions.post(std::move(flight)),"GPU completion slot occupied");
            }else complete(flight,submitted);
        }
    }
    void drain(){
        // Stop cancels publication only. The submitter may still be inside
        // vkQueueSubmit. A closed slot drains its last job before returning.
        while(auto flight=completions.wait())complete(*flight,true);
    }
    void complete(Flight& flight,bool submitted){
        auto& j=flight.job;
        const Us t=flight.picked;
        const Id id=flight.id;
        bool changedScale=false;
        const bool ok=submitted&&gpu->finish(s,g,flight,pub,changedScale);
        if(submitted&&s.cfg.pipeline29)completions.retired();
        Us took=nowUs()-t;
        bool published=false;
        {
            std::lock_guard guard(lock);busy=false;activeId=0;activeEpoch=0;activeSlot=0;
            const bool sameEpoch=!s.cfg.pipeline29||(j.epoch==s.focusEpoch.load()&&s.ticketValid(j.epoch));
            const bool valid=ok&&(!s.cfg.pipeline29||
                (s.running()&&sameEpoch&&nowUs()<j.deadline));
            const bool finished=sameEpoch&&pub.finish(id,valid);
            published=finished&&valid;
            if(finished){resultId=id;resultEpoch=j.epoch;resultSlot=j.slotIndex;}
            else{resultId=0;resultEpoch=0;resultSlot=0;}
            observed={id,t+took-j.enqueued,j.deadline-j.enqueued,
                      t+took,submitted,published,changedScale};
            observedEpoch=j.epoch;
            if(submitted&&s.cfg.pipeline29)
                observed.stages=RequestCost::split(observed.duration,t-j.enqueued,
                    // GPU work may begin before vkQueueSubmit returns.
                    Us((gpu->vk.queueMs+gpu->vk.fenceMs+gpu->vk.overlapMs)*1000),
                    Us(gpu->lastGpuMs*1000));
            if(j.phases){
                j.phases->finishLag=nowUs()-observed.finished;
                j.phases->dispatch=t-j.enqueued;
            }
        }
        if(s.cfg.pipeline29)s.wake.set();
        s.count([&](Metrics& m){
            m.dispatch.add((t-j.enqueued)/1e3);
            m.worker.add(took/1000.);
            if(submitted){
                ++m.submittedCost;m.workerSubmitted.add(took/1000.);
                m.requestCost.add((t+took-j.enqueued)/1e3);
                m.requestBudget.add((j.deadline-j.enqueued)/1e3);
            }
            else ++m.workerPreSubmitAbort;
            m.workerNoResult+=!published;
        });
        if(!s.cfg.pipeline29)s.wake.set();
    }
};
