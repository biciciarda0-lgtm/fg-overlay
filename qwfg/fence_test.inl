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
    static void run(){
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
            bool failed=false;
            try{b.retire({});}catch(const std::runtime_error&){failed=true;}
            require(polls==1&&waits==unsigned(status==VK_NOT_READY),"Unexpected fence waits");
            require(failed==(completion!=VK_SUCCESS)&&b.front==unsigned(!failed),"Invalid private cache advance");
            require(b.uncertain==(result==VK_TIMEOUT),"Incorrect quarantine decision");
        }
    }
};
