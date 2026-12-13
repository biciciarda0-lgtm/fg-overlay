#pragma once
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <string>
#include <cstring>
#include "shader_source.h"
inline HRESULT compile_flow(const char* entry,Microsoft::WRL::ComPtr<ID3DBlob>& code,std::string& error){
    Microsoft::WRL::ComPtr<ID3DBlob> err;
    HRESULT hr=D3DCompile(flow_source,strlen(flow_source),"flow.hlsl",nullptr,nullptr,entry,"cs_5_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,&err);
    if(FAILED(hr)) error=err?std::string((const char*)err->GetBufferPointer(),err->GetBufferSize()):"D3DCompile failed";
    return hr;
}
