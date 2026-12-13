#pragma once
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>
#include <memory>
namespace lf {
using Microsoft::WRL::ComPtr;
struct SharedFrame {
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<IDXGIKeyedMutex> mutex;
    HANDLE handle=nullptr; // legacy DXGI shared handle: not a Win32 CloseHandle handle
    LUID luid{};
    UINT width=0,height=0;
    bool published=false; // accessed by producer only
};
using SharedRef=std::shared_ptr<SharedFrame>;
inline SharedRef create_shared(ID3D11Device* device,UINT width,UINT height) {
    try {
        auto f=std::make_shared<SharedFrame>();
        D3D11_TEXTURE2D_DESC d{};
        d.Width=width;d.Height=height;d.MipLevels=1;d.ArraySize=1;
        d.Format=DXGI_FORMAT_R8G8B8A8_UNORM;d.SampleDesc.Count=1;
        d.Usage=D3D11_USAGE_DEFAULT;d.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET;
        d.MiscFlags=D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
        ComPtr<IDXGIResource> resource;
        ComPtr<IDXGIDevice> dxgi;
        ComPtr<IDXGIAdapter> adapter;
        DXGI_ADAPTER_DESC desc{};
        if(FAILED(device->CreateTexture2D(&d,nullptr,&f->texture)) ||
           FAILED(f->texture.As(&resource)) || FAILED(f->texture.As(&f->mutex)) ||
           FAILED(resource->GetSharedHandle(&f->handle)) || !f->handle ||
           FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgi))) ||
           FAILED(dxgi->GetAdapter(&adapter)) || FAILED(adapter->GetDesc(&desc))) return {};
        f->luid=desc.AdapterLuid; f->width=width;f->height=height;
        return f;
    }catch(...){return {};}
}
}
