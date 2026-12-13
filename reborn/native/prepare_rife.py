"""Adapt pinned upstream Windows model loader to handle file/parse errors safely."""
from pathlib import Path
import sys

path = Path(sys.argv[1]) / "rife.cpp"
source = path.read_text(encoding="utf-8")
start = source.index("static void load_param_model(ncnn::Net& net, const std::wstring&")
end = source.index("#else", start)
source = source[:start] + '''static bool load_param_model(ncnn::Net& net, const std::wstring& modeldir, const wchar_t* name)
{
    const std::wstring base = modeldir + L"/" + name;
    FILE* fp = _wfopen((base + L".param").c_str(), L"rb");
    if (!fp) return false;
    const int param_result = net.load_param(fp);
    fclose(fp);
    if (param_result != 0) return false;
    fp = _wfopen((base + L".bin").c_str(), L"rb");
    if (!fp) return false;
    const int model_result = net.load_model(fp);
    fclose(fp);
    return model_result == 0;
}
''' + source[end:]
for name in ("flownet", "contextnet", "fusionnet"):
    old = f'load_param_model({name}, modeldir, L"{name}");'
    assert source.count(old) == 1, old
    source = source.replace(old, f"if (!{old[:-1]}) return -1;")
path.write_text(source, encoding="utf-8")

# Enable arithmetic half precision on NVIDIA GPUs only, when ncnn reports support.
# The environment escape hatch retains the upstream numerical path.
source = path.read_text(encoding="utf-8")
source = '#include <cstdlib>\n' + source
old = 'opt.use_fp16_arithmetic = false;'
assert source.count(old) == 1
source = source.replace(old, 'opt.use_fp16_arithmetic = vkdev && vkdev->info.vendor_id() == 0x10de && vkdev->info.support_fp16_arithmetic() && !std::getenv("LARPFG_DISABLE_FP16");')
# Shader options can differ when the user switches GPUs between sessions.
# Do not share compiled shader bytecode across distinct option sets.
source = source.replace('static std::vector<uint32_t> spirv;', 'std::vector<uint32_t> spirv;')
path.write_text(source, encoding="utf-8")
warp = path.with_name("warp.cpp")
source = warp.read_text(encoding="utf-8")
source = source.replace('static std::vector<uint32_t> spirv;', 'std::vector<uint32_t> spirv;')
warp.write_text(source, encoding="utf-8")

# The pinned v4.6 graph exposes accumulated four-channel motion and the
# accumulated pre-sigmoid mask. flow3 alone is only the final residual.
native_dir = Path(__file__).resolve().parent
model_param = (path.parent.parent / "models" / "rife-v4.6" / "flownet.param").read_text(encoding="utf-8")
import re
for pattern in (
    r"(?m)^BinaryOp\s+add_73\s+2\s+1\s+247\s+326\s+327\s*$",
    r"(?m)^BinaryOp\s+add_74\s+2\s+1\s+254\s+330\s+331\s*$",
    r"(?m)^Sigmoid\s+sigmoid_8\s+1\s+1\s+331\s+332\s*$",
):
    assert re.search(pattern, model_param), "Unexpected v4.6 motion graph"
for name in ("lf_flow_pre.comp", "lf_flow_compose.comp"):
    (path.parent / name).write_bytes((native_dir / name).read_bytes())
header = path.with_name("rife.h")
h = header.read_text(encoding="utf-8")
anchor = "private:\n"
assert h.count(anchor) == 1
h = h.replace(anchor, """    int process_v4_scaled(const ncnn::Mat&, const ncnn::Mat&, float, ncnn::Mat&, int, int) const;
    bool flow_scale_ready() const { return lf_flow_pre && lf_flow_compose; }

private:
    ncnn::Pipeline* lf_flow_pre = nullptr;
    ncnn::Pipeline* lf_flow_compose = nullptr;
""")
header.write_text(h, encoding="utf-8")
source = path.read_text(encoding="utf-8")
source = '#include <cstring>\n#include "lf_flow_pre.comp.hex.h"\n#include "lf_flow_compose.comp.hex.h"\n' + source
anchor = "    // cleanup preprocess and postprocess pipeline"
assert source.count(anchor) == 1
source = source.replace(anchor, "    delete lf_flow_pre;\n    delete lf_flow_compose;\n" + anchor)
anchor = "    if (vkdev && tta_mode)"
assert source.count(anchor) == 1
source = source.replace(anchor, """    // Extra pipelines are optional; ordinary RIFE stays available.
    if (vkdev && rife_v4 && !tta_mode && !tta_temporal_mode &&
        opt.use_fp16_storage && opt.use_int8_storage &&
        vkdev->info.support_fp16_storage() && vkdev->info.support_int8_storage())
    {
        std::vector<ncnn::vk_specialization_type> specs;
        std::vector<uint32_t> spirv;
        if (ncnn::compile_spirv_module(lf_flow_pre_comp_data, sizeof(lf_flow_pre_comp_data), opt, spirv) == 0 && !spirv.empty()) {
            lf_flow_pre = new ncnn::Pipeline(vkdev);
            lf_flow_pre->set_optimal_local_size_xyz(8, 8, 3);
            if (lf_flow_pre->create(spirv.data(), spirv.size()*4, specs) != 0) { delete lf_flow_pre; lf_flow_pre = nullptr; }
        }
        spirv.clear();
        if (ncnn::compile_spirv_module(lf_flow_compose_comp_data, sizeof(lf_flow_compose_comp_data), opt, spirv) == 0 && !spirv.empty()) {
            lf_flow_compose = new ncnn::Pipeline(vkdev);
            lf_flow_compose->set_optimal_local_size_xyz(8, 8, 1);
            if (lf_flow_compose->create(spirv.data(), spirv.size()*4, specs) != 0) { delete lf_flow_compose; lf_flow_compose = nullptr; }
        }
    }

""" + anchor)
source += "\n" + (native_dir / "flow_scaled.inc").read_text(encoding="utf-8")
path.write_text(source, encoding="utf-8")
