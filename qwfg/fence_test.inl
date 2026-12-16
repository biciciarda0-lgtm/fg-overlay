// SPDX-License-Identifier: MIT
// Included after Bench. Exercise the actual deferred submit/retire code
// with a fake dispatch table. No Vulkan loader, hardware or real handles.
struct FenceReplay {
    static inline VkResult status=VK_NOT_READY,completion=VK_SUCCESS;
    static inline unsigned submits=0,polls=0,waits=0;
    static VkResult VKAPI_CALL end(VkCommandBuffer){return VK_SUCCESS;}
    static VkResult VKAPI_CALL reset(VkDevice,uint32_t,const VkFence*){return VK_SUCCESS;}
    static VkResult VKAPI_CALL submit(VkQueue,uint32_t,const VkSubmitInfo*,VkFence){
        ++submits;return VK_SUCCESS;
    }
    static VkResult VKAPI_CALL poll(VkDevice,VkFence){++polls;return status;}
    static VkResult VKAPI_CALL wait(VkDevice,uint32_t,const VkFence*,VkBool32 all,uint64_t timeout){
        ++waits;
        return all&&timeout==3'000'000'000ull?completion:VK_ERROR_UNKNOWN;
    }
    static VkResult VKAPI_CALL notReady(VkDevice,VkQueryPool,uint32_t,uint32_t,size_t,void*,VkDeviceSize,VkQueryResultFlags flags){
        require(flags==(VK_QUERY_RESULT_64_BIT|VK_QUERY_RESULT_WITH_AVAILABILITY_BIT),"Timestamp read must not block");
        return VK_NOT_READY;
    }
    static void run(){
        require(!Bench::shouldPollFence(std::chrono::microseconds(0))&&
                !Bench::shouldPollFence(std::chrono::microseconds(49))&&
                Bench::shouldPollFence(std::chrono::microseconds(50)),"Fence poll threshold");
        {
            Bench b;
            b.reduced=true;
            b.api.vkGetQueryPoolResults=notReady;
            for(unsigned count:{0u,4u,5u,9u}){
            Bench::Sample stale{1,2,3,4,5,6,7,8,9};
            stale.query_count=count;
            auto sample=b.finishSample(stale,true);
            require(sample.motion_ms==-1&&sample.synth_ms==-1&&sample.cam_reduce_ms==-1&&
                    sample.cam_warp_ms==-1,"Unavailable QW stage retained stale timing");
            require(!sample.gpu_ms&&!sample.down&&!sample.core&&!sample.up&&sample.host_ms==2,
                    "Unavailable GPU query retained stale timing");
            }
        }
        for(auto result:{VK_SUCCESS,VK_NOT_READY,VK_TIMEOUT,VK_ERROR_DEVICE_LOST}){
            Bench b;
            b.api.vkEndCommandBuffer=end;
            b.api.vkResetFences=reset;
            b.api.vkQueueSubmit=submit;
            b.api.vkGetFenceStatus=poll;
            b.api.vkWaitForFences=wait;
            b.reduced=true;
            submits=polls=waits=0;
            status=result==VK_SUCCESS?VK_SUCCESS:VK_NOT_READY;
            completion=result==VK_NOT_READY?VK_SUCCESS:result;
            b.submit(nullptr,0,nullptr,true);
            require(b.uncertain&&submits==1&&!waits&&!polls&&!b.front,"Premature GPU retirement");
            bool blocked=false;
            try{b.begin();}catch(const std::logic_error&){blocked=true;}
            require(blocked,"In-flight pool reset allowed");
            // Deterministically exercise the poll path, independent of CPU speed.
            b.queuedAt=Clock::now()-std::chrono::microseconds(100);
            bool failed=false;
            try{b.retire({});}catch(const std::runtime_error&){failed=true;}
            require(polls==1&&waits==unsigned(status==VK_NOT_READY),"Unexpected fence waits");
            require(failed==(completion!=VK_SUCCESS)&&b.front==unsigned(!failed),"Invalid private cache advance");
            require(b.uncertain==(result==VK_TIMEOUT),"Incorrect quarantine decision");
        }
    }
};
