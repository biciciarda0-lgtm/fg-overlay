// SPDX-License-Identifier: MIT
// Optional trace-only, presenter-owned sparse readback. No full-frame read,
// GPU wait, forced flush, image persistence or extra work in normal mode.
struct ContentProbe {
    static constexpr unsigned tile=16,tiles=5,edgeTiles=4,width=tile*tiles,height=tile*3;
    static constexpr Us interval=500000,pollInterval=50000;
    static constexpr size_t limit=1024;
    struct Row {Id token;ContentStats stats,edges;};
    com_ptr<ID3D11Texture2D> staging;
    com_ptr<ID3D11Query> query;
    std::vector<Row> rows;
    Us nextAttempt=0,nextPoll=0;
    Id pending=0;
    uint64_t requested=0,busy=0,overflow=0;
    HRESULT error=S_OK;
    bool enabled=false,edgeSamples=false;
    void open(Graphics& g,bool includeEdges=false){
        edgeSamples=includeEdges;
        D3D11_TEXTURE2D_DESC d{};
        d.Width=width+(edgeSamples?edgeTiles*tile:0);d.Height=height;d.ArraySize=d.MipLevels=d.SampleDesc.Count=1;
        d.Format=DXGI_FORMAT_B8G8R8A8_UNORM;d.Usage=D3D11_USAGE_STAGING;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        error=g.dev->CreateTexture2D(&d,nullptr,staging.put());
        if(error!=S_OK)return;
        D3D11_QUERY_DESC q{D3D11_QUERY_EVENT,0};
        error=g.dev->CreateQuery(&q,query.put());
        if(error!=S_OK)return;
        rows.reserve(limit);
        enabled=true;
    }
    // Only called after the corresponding FG Present returned S_OK.
    // A, B and the private FG result are still immutable on this thread;
    // subsequent writes use the same ordered, protected immediate context.
    void submit(Graphics& g,ID3D11Texture2D* a,ID3D11Texture2D* b,ID3D11Texture2D* mid,Id token,Us now){
        if(!enabled||!(token&1)||now<nextAttempt)return;
        nextAttempt=now+interval;
        if(pending){++busy;return;}
        if(rows.size()>=limit){++overflow;return;}
        ID3D11Texture2D* sources[]={a,b,mid};
        const unsigned cx[]={g.w/4,3*g.w/4,g.w/2,g.w/4,3*g.w/4,tile/2,g.w-tile/2,g.w/2,g.w/2};
        const unsigned cy[]={g.h/4,g.h/4,g.h/2,3*g.h/4,3*g.h/4,g.h/2,g.h/2,tile/2,g.h-tile/2};
        for(unsigned t=0;t<tiles+(edgeSamples?edgeTiles:0);++t){
            auto x=std::min(cx[t]-tile/2,g.w-tile),y=std::min(cy[t]-tile/2,g.h-tile);
            D3D11_BOX box{x,y,0,x+tile,y+tile,1};
            for(unsigned i=0;i<3;++i)
                g.ctx->CopySubresourceRegion(staging.get(),0,t*tile,i*tile,0,sources[i],0,&box);
        }
        g.ctx->End(query.get());
        pending=token;
        nextPoll=now+pollInterval;
        ++requested;
    }
    void failed(HRESULT rc){error=rc;enabled=false;pending=0;}
    void poll(Graphics& g,Us now,bool force=false){
        if(!enabled||!pending||(!force&&now<nextPoll))return;
        nextPoll=now+pollInterval;
        auto r=g.ctx->GetData(query.get(),nullptr,0,D3D11_ASYNC_GETDATA_DONOTFLUSH);
        if(r==S_FALSE)return;
        if(r!=S_OK){failed(r);return;}
        D3D11_MAPPED_SUBRESOURCE map{};
        r=g.ctx->Map(staging.get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&map);
        if(r==DXGI_ERROR_WAS_STILL_DRAWING)return;
        if(r!=S_OK){failed(r);return;}
        ContentStats stats,edges;
        auto* base=static_cast<const uint8_t*>(map.pData);
        for(unsigned y=0;y<tile;++y){
            auto* a=base+y*map.RowPitch;
            auto* b=base+(y+tile)*map.RowPitch;
            auto* mid=base+(y+2*tile)*map.RowPitch;
            for(unsigned x=0;x<width;++x)stats.add(a+x*4,b+x*4,mid+x*4);
            if(edgeSamples)for(unsigned x=width;x<width+edgeTiles*tile;++x)edges.add(a+x*4,b+x*4,mid+x*4);
        }
        g.ctx->Unmap(staging.get(),0);
        rows.push_back({pending,stats,edges});
        pending=0;
    }
    bool save(const char* name)const{
        std::ofstream out(qw::archive::newOutput(sessionFolder,name));
        out<<"token,b_id,sampled_pixels,mae_ab,mae_ag,mae_bg,classification,edge_pixels,edge_mae_ab,edge_mae_ag,edge_mae_bg,edge_classification\n";
        uint64_t low=0,nearEndpoint=0,distinct=0;
        for(auto& row:rows){
            auto& v=row.stats;
            auto category=std::string_view(v.category());
            low+=category=="low_motion_sample";
            nearEndpoint+=category=="near_endpoint_sample";
            distinct+=category=="distinct_sample";
            out<<row.token<<','<<(row.token+1)/2<<','<<v.pixels<<','
               <<std::fixed<<std::setprecision(4)<<v.mean(v.ab)<<','<<v.mean(v.ag)<<','<<v.mean(v.bg)<<','<<category<<','<<row.edges.pixels<<','<<row.edges.mean(row.edges.ab)<<','<<row.edges.mean(row.edges.ag)<<','<<row.edges.mean(row.edges.bg)<<','<<row.edges.category()<<'\n';
        }
        out.close();
        report("content_probe_saved=",out.good()," file=",name," enabled=",enabled," error_hr=",int32_t(error),
            " edge_samples=",edgeSamples," requested=",requested," complete=",rows.size()," pending=",bool(pending),
            " busy_skips=",busy," omitted=",overflow," low_motion_sample=",low,
            " near_endpoint_sample=",nearEndpoint," distinct_sample=",distinct," physical_scanout=unknown");
        return out.good();
    }
};
