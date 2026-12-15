// SPDX-License-Identifier: MIT
// Included by interop.inl on Windows. Color disagreement is a heuristic.
// A valid midpoint may also differ from both endpoints during a fast pan.
struct EdgeGuard {
    com_ptr<ID3D11DeviceContext1> ctx;
    com_ptr<ID3D11Multithread> mt;
    com_ptr<ID3DDeviceContextState> state;
    com_ptr<ID3D11ShaderResourceView> generated;
    com_ptr<ID3D11RenderTargetView> target;
    std::array<D3D11_RECT,4> strips;

    static constexpr char source[]=R"hlsl(
Texture2D<float4> midTex : register(t0);
Texture2D<float4> aTex   : register(t1);
Texture2D<float4> bTex   : register(t2);

float4 EdgeVS(uint id : SV_VertexID) : SV_Position {
    return float4(id == 1 ? 3.0 : -1.0, id == 2 ? 3.0 : -1.0, 0.0, 1.0);
}

float gap(float3 a, float3 b) {
    float3 d = abs(a - b);
    return max(max(d.r, d.g), d.b);
}

float4 EdgePS(float4 pos : SV_Position) : SV_Target {
    int2 p = int2(pos.xy);
    int2 border = min(p, int2(EDGE_W - 1, EDGE_H - 1) - p);
    float2 depth = float2(border) / float2(EDGE_X, EDGE_Y);
    float taper = saturate(1.0 - min(depth.x, depth.y));

    // Same texel, non-sRGB BGRA8 UNORM views. Never sample a shared input.
    float3 a = aTex.Load(int3(p, 0)).rgb;
    float3 b = bTex.Load(int3(p, 0)).rgb;
    float4 m = midTex.Load(int3(p, 0));
    float change = smoothstep(0.125, 0.375, gap(a, b));
    float unsupported = smoothstep(0.09375, 0.25, min(gap(m.rgb, a), gap(m.rgb, b)));
    float weight = 0.25 * taper * change * unsupported;
    if (weight <= 0.0) discard; // retain the exact CopyResource bytes
    return float4(lerp(m.rgb, b, weight), m.a);
}
)hlsl";

    void prepare(Graphics& g,ID3D11Texture2D* shared,ID3D11Texture2D* result){
        qw::edge::Band band(int(g.w),int(g.h));
        require(band.x>0&&band.y>0,"Edge band too small");
        strips=band.strips<D3D11_RECT>();
        // Keep the compiler optional even at process startup. Release both
        // compiler blobs before unloading the system DLL.
        struct Compiler {
            HMODULE dll=LoadLibraryExW(L"d3dcompiler_47.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
            ~Compiler(){if(dll)FreeLibrary(dll);}
        } compiler;
        require(compiler.dll!=nullptr,"System d3dcompiler_47 unavailable");
        auto compile=reinterpret_cast<decltype(&D3DCompile)>(GetProcAddress(compiler.dll,"D3DCompile"));
        require(compile!=nullptr,"D3DCompile unavailable");
        auto w=std::to_string(band.w),h=std::to_string(band.h);
        auto x=std::to_string(band.x),y=std::to_string(band.y);
        D3D_SHADER_MACRO defines[]={{"EDGE_W",w.c_str()},{"EDGE_H",h.c_str()},
            {"EDGE_X",x.c_str()},{"EDGE_Y",y.c_str()},{nullptr,nullptr}};
        com_ptr<ID3DBlob> vsCode,psCode;
        hr(compile(source,sizeof(source)-1,nullptr,defines,nullptr,"EdgeVS","vs_5_0",
            D3DCOMPILE_ENABLE_STRICTNESS,0,vsCode.put(),nullptr),"Edge vertex compile");
        hr(compile(source,sizeof(source)-1,nullptr,defines,nullptr,"EdgePS","ps_5_0",
            D3DCOMPILE_ENABLE_STRICTNESS,0,psCode.put(),nullptr),"Edge pixel compile");
        com_ptr<ID3D11VertexShader> vs;
        com_ptr<ID3D11PixelShader> ps;
        hr(g.dev->CreateVertexShader(vsCode->GetBufferPointer(),vsCode->GetBufferSize(),nullptr,vs.put()),"Edge VS");
        hr(g.dev->CreatePixelShader(psCode->GetBufferPointer(),psCode->GetBufferSize(),nullptr,ps.put()),"Edge PS");
        hr(g.dev->CreateShaderResourceView(shared,nullptr,generated.put()),"Edge generated SRV");
        hr(g.dev->CreateRenderTargetView(result,nullptr,target.put()),"Edge result RTV");
        D3D11_RASTERIZER_DESC desc{};
        desc.FillMode=D3D11_FILL_SOLID;desc.CullMode=D3D11_CULL_NONE;
        desc.DepthClipEnable=TRUE;desc.ScissorEnable=TRUE;
        com_ptr<ID3D11RasterizerState> raster;
        hr(g.dev->CreateRasterizerState(&desc,raster.put()),"Edge rasterizer");

        // Cache an isolated pipeline. No input layout, vertex buffers, depth
        // target, blending or sampler. Swap back before leaving each guard.
        auto device=g.dev.as<ID3D11Device1>();
        ctx=g.ctx.as<ID3D11DeviceContext1>();
        mt=g.ctx.as<ID3D11Multithread>();
        auto level=device->GetFeatureLevel();
        hr(device->CreateDeviceContextState(0,&level,1,D3D11_SDK_VERSION,
            __uuidof(ID3D11Device),nullptr,state.put()),"Edge context state");
        D3D11_VIEWPORT viewport{0,0,float(g.w),float(g.h),0,1};
        CopyTiming timing;
        ContextGuard guard(mt.get(),timing);
        com_ptr<ID3DDeviceContextState> previous;
        ctx->SwapDeviceContextState(state.get(),previous.put());
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(vs.get(),nullptr,0);
        ctx->PSSetShader(ps.get(),nullptr,0);
        ctx->RSSetState(raster.get());
        ctx->RSSetViewports(1,&viewport);
        ctx->SwapDeviceContextState(previous.get(),nullptr);
    }

    bool draw(const Job& job)const noexcept{
        // Job holds both private leases through command submission. Reuse
        // writes follow these reads on the same ordered immediate context.
        if(!job.a||!job.b||!job.a->edgeView||!job.b->edgeView)return false;
        ID3D11ShaderResourceView* inputs[]={generated.get(),job.a->edgeView.get(),job.b->edgeView.get()};
        ID3D11ShaderResourceView* none[3]{};
        auto* dst=target.get();
        CopyTiming timing;
        ContextGuard guard(mt.get(),timing);
        if(!copyBudget(guard.entered,job.deadline,700))return false;
        com_ptr<ID3DDeviceContextState> previous;
        ctx->SwapDeviceContextState(state.get(),previous.put());
        ctx->OMSetRenderTargets(1,&dst,nullptr);
        ctx->PSSetShaderResources(0,3,inputs);
        for(const auto& strip:strips){
            ctx->RSSetScissorRects(1,&strip);
            ctx->Draw(3,0);
        }
        ctx->PSSetShaderResources(0,3,none);
        ctx->OMSetRenderTargets(0,nullptr,nullptr);
        ctx->SwapDeviceContextState(previous.get(),nullptr);
        return true;
    }
};
