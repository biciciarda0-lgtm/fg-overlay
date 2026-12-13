// Native C ABI for the original LarpFG Rust frontend.
// The RIFE implementation is built from the pinned upstream MIT project.
#include "rife.h"
#include "gpu.h"
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

#define API extern "C" __declspec(dllexport)
namespace {
struct Session {
    std::unique_ptr<RIFE> engine;
    int gpu = -1;
    bool initialized = false;
    ~Session() {
        engine.reset();
        if (initialized) ncnn::destroy_gpu_instance();
    }
};
void message(char* out, int capacity, const char* text) {
    if (!out || capacity <= 0) return;
    const size_t n = (std::min)(std::strlen(text), static_cast<size_t>(capacity - 1));
    std::memcpy(out, text, n);
    out[n] = 0;
}
}

API int lf_abi_version() { return 2; }

// An application worker owns exactly one session. The native model persists
// across all frame pairs. No subprocesses, file encoding or per-pair model load.
API void* lf_create(const wchar_t* model, int gpu, char* info, int capacity) {
    try {
        if (!model || !*model) { message(info, capacity, "Missing model path"); return nullptr; }
        std::unique_ptr<Session> s(new Session());
        if (ncnn::create_gpu_instance() != 0) {
            message(info, capacity, "Vulkan initialization failed");
            return nullptr;
        }
        s->initialized = true;
        int count = ncnn::get_gpu_count();
        if (count <= 0) { message(info, capacity, "No Vulkan GPU available"); return nullptr; }
        if (gpu < 0) gpu = ncnn::get_default_gpu_index();
        if (gpu < 0 || gpu >= count) { message(info, capacity, "Invalid Vulkan GPU index"); return nullptr; }
        s->gpu = gpu;
        s->engine.reset(new RIFE(gpu, false, false, false, 1, false, true));
        if (s->engine->load(std::wstring(model)) != 0) {
            message(info, capacity, "RIFE model load failed");
            return nullptr;
        }
        const auto& device_info = ncnn::get_gpu_info(gpu);
        const bool fp16 = device_info.vendor_id() == 0x10de && device_info.support_fp16_arithmetic() && !std::getenv("LARPFG_DISABLE_FP16");
        std::string name = std::to_string(gpu) + ": " + device_info.device_name() + (fp16 ? " | FP16 arithmetic requested" : " | FP32 arithmetic");
        message(info, capacity, name.c_str());
        return s.release();
    } catch (...) {
        message(info, capacity, "Native model initialization exception");
        return nullptr;
    }
}

API int lf_interpolate(void* session, const uint8_t* a, const uint8_t* b,
                       uint8_t* output, int width, int height, size_t bytes) {
    if (!session || !a || !b || !output || width <= 0 || height <= 0 ||
        width > 1920 || height > 1080 ||
        bytes != static_cast<size_t>(width) * height * 3) return -1;
    try {
        auto* s = static_cast<Session*>(session);
        // Windows version of upstream RIFE expects tightly packed BGR pixels.
        ncnn::Mat first(width, height, const_cast<uint8_t*>(a), size_t(3), 3);
        ncnn::Mat second(width, height, const_cast<uint8_t*>(b), size_t(3), 3);
        ncnn::Mat middle(width, height, output, size_t(3), 3);
        return s->engine->process(first, second, 0.5f, middle);
    } catch (...) { return -2; }
}

API int lf_flow_available(void* session) {
    return session && static_cast<Session*>(session)->engine->flow_scale_ready() ? 1 : 0;
}
API int lf_interpolate_scaled_rgba(void* session, const uint8_t* a, const uint8_t* b,
                              uint8_t* output, int width, int height, size_t bytes,
                              int flow_width, int flow_height, double* timings) {
    if (!session || !a || !b || !output || width <= 0 || height <= 0 ||
        width > 1920 || height > 1080 || flow_width <= 0 || flow_height <= 0 ||
        flow_width > width || flow_height > height ||
        bytes != static_cast<size_t>(width)*height*4) return -1;
    try {
        auto* s = static_cast<Session*>(session);
        ncnn::Mat first(width,height,const_cast<uint8_t*>(a),size_t(4),1);
        ncnn::Mat second(width,height,const_cast<uint8_t*>(b),size_t(4),1);
        ncnn::Mat middle(width,height,output,size_t(4),1);
        return s->engine->process_v4_scaled(first,second,0.5f,middle,flow_width,flow_height,timings);
    } catch (...) { return -2; }
}
API void lf_destroy(void* session) { delete static_cast<Session*>(session); }
