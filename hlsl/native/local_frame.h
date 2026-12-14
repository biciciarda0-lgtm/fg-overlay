#pragma once
#include <d3d11.h>
#include <wrl/client.h>
#include <memory>
namespace lf {
using Microsoft::WRL::ComPtr;
struct LocalFrame {
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11Query> copied;
    UINT width=0,height=0;
    bool pending=false; // producer only
};
using LocalRef=std::shared_ptr<LocalFrame>;
inline LocalRef create_local(ID3D11Device* dev,UINT w,UINT h){
    auto f=std::make_shared<LocalFrame>();
    D3D11_TEXTURE2D_DESC d{};d.Width=w;d.Height=h;d.MipLevels=1;d.ArraySize=1;
    d.Format=DXGI_FORMAT_R8G8B8A8_UNORM;d.SampleDesc.Count=1;d.Usage=D3D11_USAGE_DEFAULT;d.BindFlags=D3D11_BIND_SHADER_RESOURCE;
    D3D11_QUERY_DESC q{D3D11_QUERY_EVENT,0};
    if(FAILED(dev->CreateTexture2D(&d,nullptr,&f->texture))||FAILED(dev->CreateShaderResourceView(f->texture.Get(),nullptr,&f->srv))||FAILED(dev->CreateQuery(&q,&f->copied)))return {};
    f->width=w;f->height=h;return f;
}
}
