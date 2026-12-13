
// Appended to the pinned RIFE implementation by prepare_rife.py.
// All resize, flow extraction and final composition execute in one Vulkan
// command stream. Only the packed original inputs and final output cross RAM.
int RIFE::process_v4_scaled(const ncnn::Mat& a, const ncnn::Mat& b, float t,
                            ncnn::Mat& out, int fw, int fh, double* timings) const
{
    using Clock=std::chrono::steady_clock;
    const auto started=Clock::now();
    if(timings) for(int i=0;i<4;++i) timings[i]=-1;
    if (!flow_scale_ready() || !vkdev || !rife_v4 || tta_mode || tta_temporal_mode ||
        a.w!=b.w || a.h!=b.h || !a.data || !b.data || !out.data ||
        fw<1 || fh<1 || fw>a.w || fh>a.h) return -3;
    const int w=a.w, h=a.h, pw=(fw+31)/32*32, ph=(fh+31)/32*32;
    const ncnn::Option base=flownet.opt;
    if (!base.use_fp16_storage) return -3;
    // Allocators outlive all Vulkan mats and the command buffer.
    struct Allocators {
        ncnn::VulkanDevice* d;
        ncnn::VkAllocator* blob;
        ncnn::VkAllocator* staging;
        ~Allocators() { if(blob)d->reclaim_blob_allocator(blob); if(staging)d->reclaim_staging_allocator(staging); }
    } alloc{vkdev,vkdev->acquire_blob_allocator(),vkdev->acquire_staging_allocator()};
    if(!alloc.blob || !alloc.staging) return -4;
    ncnn::Option opt=base;
    opt.blob_vkallocator=alloc.blob; opt.workspace_vkallocator=alloc.blob; opt.staging_vkallocator=alloc.staging;
    ncnn::VkCompute cmd(vkdev);
    // Packed RGBA8 pixels remain byte-identical across the upload.
    ncnn::Mat a_bytes(w,h,a.data,size_t(4),1), b_bytes(w,h,b.data,size_t(4),1);
    ncnn::VkMat ga,gb,small_a,small_b,time,packed_flow,packed_mask,flow,mask,result;
    cmd.record_clone(a_bytes,ga,opt); cmd.record_clone(b_bytes,gb,opt);
    small_a.create(pw,ph,3,size_t(2),1,alloc.blob);
    small_b.create(pw,ph,3,size_t(2),1,alloc.blob);
    time.create(pw,ph,1,size_t(2),1,alloc.blob);
    if(ga.empty() || gb.empty() || small_a.empty() || small_b.empty() || time.empty()) return -4;
    auto pre=[&](const ncnn::VkMat& src,const ncnn::VkMat& dst){
        std::vector<ncnn::VkMat> bindings{src,dst};
        std::vector<ncnn::vk_constant_type> constants(7);
        constants[0].i=w; constants[1].i=h; constants[2].i=fw; constants[3].i=fh;
        constants[4].i=pw; constants[5].i=ph; constants[6].i=dst.cstep;
        cmd.record_pipeline(lf_flow_pre,bindings,constants,dst);
    };
    pre(ga,small_a); pre(gb,small_b);
    {
        std::vector<ncnn::VkMat> bindings{time};
        std::vector<ncnn::vk_constant_type> constants(4);
        constants[0].i=pw; constants[1].i=ph; constants[2].i=time.cstep; constants[3].f=t;
        cmd.record_pipeline(rife_v4_timestep,bindings,constants,time);
    }
    {
        const auto pre_done=Clock::now();
        ncnn::Extractor ex=flownet.create_extractor();
        ex.set_blob_vkallocator(alloc.blob); ex.set_workspace_vkallocator(alloc.blob);
        ex.set_staging_vkallocator(alloc.staging);
        if(ex.input("in0",small_a) || ex.input("in1",small_b) || ex.input("in2",time)) return -5;
        // The pinned v4.6 parameter graph is checked during the build.
        if(ex.extract("327",packed_flow,cmd)!=0 || ex.extract("331",packed_mask,cmd)!=0) return -5;
        if(packed_flow.empty() || packed_mask.empty()) return -5;
        if(packed_flow.elempack==1) flow=packed_flow; else vkdev->convert_packing(packed_flow,flow,1,cmd,opt);
        if(packed_mask.elempack==1) mask=packed_mask; else vkdev->convert_packing(packed_mask,mask,1,cmd,opt);
        if(flow.empty() || mask.empty() || flow.w!=pw || flow.h!=ph || flow.c!=4 ||
           mask.w!=pw || mask.h!=ph || mask.c!=1 ||
           flow.elempack!=1 || mask.elempack!=1 || flow.elemsize!=2 || mask.elemsize!=2) return -6;
        const auto flow_recorded=Clock::now();
        result.create(w,h,size_t(4),1,alloc.blob);
        if(result.empty()) return -4;
        std::vector<ncnn::VkMat> bindings{ga,gb,flow,mask,result};
        std::vector<ncnn::vk_constant_type> constants(8);
        constants[0].i=w; constants[1].i=h; constants[2].i=fw; constants[3].i=fh;
        constants[4].i=pw; constants[5].i=ph; constants[6].i=flow.cstep; constants[7].i=mask.cstep;
        cmd.record_pipeline(lf_flow_compose,bindings,constants,result);
        ncnn::Mat cpu(w,h,out.data,size_t(4),1);
        cmd.record_clone(result,cpu,opt);
        const auto recorded=Clock::now();
        if(cmd.submit_and_wait()!=0 || cpu.empty() || cpu.w!=w || cpu.h!=h || cpu.elemsize!=4) return -7;
        if(cpu.data!=out.data) std::memcpy(out.data,cpu.data,size_t(w)*h*4);
        if(timings) {
            using Ms=std::chrono::duration<double,std::milli>;
            timings[0]=Ms(pre_done-started).count();
            timings[1]=Ms(flow_recorded-pre_done).count();
            timings[2]=Ms(recorded-flow_recorded).count();
            timings[3]=Ms(Clock::now()-recorded).count();
        }
    }
    return 0;
}
