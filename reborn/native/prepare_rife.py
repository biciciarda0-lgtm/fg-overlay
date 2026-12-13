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
