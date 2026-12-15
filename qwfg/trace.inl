// SPDX-License-Identifier: MIT
// Included by output.inl. Only the presenter accesses these diagnostics.
#include "content_probe.inl"
struct Marker {
    std::array<std::array<uint32_t,markWidth*markHeight>,16> patterns{};
    Marker(){
        for(unsigned t=0;t<patterns.size();++t)
            for(unsigned y=0;y<markHeight;++y)
                for(unsigned x=0;x<markWidth;++x)
                    patterns[t][y*markWidth+x]=markerPixel(t,x,y);
    }
    void put(Graphics& g,ID3D11Texture2D* back,Id token)const{
        unsigned left=(g.w-markWidth)/2,top=g.h-markHeight-8;
        D3D11_BOX box{left,top,0,left+markWidth,top+markHeight,1};
        g.ctx->UpdateSubresource(back,0,&box,patterns[token%16].data(),4*markWidth,0);
    }
};

struct Trace {
    struct Row {
        Us begin,end;
        Id token;
        HRESULT result;
        HRESULT idResult=E_PENDING,statsResult=E_PENDING;
        UINT id=0;
        bool probe=false;
        DXGI_FRAME_STATISTICS stats{};
        Id match=0;
    };
    static constexpr size_t limit=8192;
    std::vector<Row> rows;
    PhaseTrace phase;
    Marker marker;
    ContentProbe content;
    PresentHistory history;
    Us chainToken=ticksNow(),nextProbe=0;
    uint64_t overflow=0,matches=0,disjoint=0,errors=0,probes=0;
    Trace(){rows.reserve(limit);}
    void record(IDXGISwapChain1* chain,Id token,Us begin,Us end,HRESULT rc){
        if(rows.size()==limit){++overflow;return;}
        rows.push_back({begin,end,token,rc});
        if(rc!=S_OK)return;
        auto& row=rows.back();
        row.idResult=chain->GetLastPresentCount(&row.id);
        if(row.idResult!=S_OK)history.reset();
        else history.record(row.id,token);
        if(end<nextProbe)return;
        nextProbe=end+qpcFrequency()/10;
        row.probe=true;++probes;
        row.statsResult=chain->GetFrameStatistics(&row.stats);
        if(row.statsResult!=S_OK){
            history.reset();
            if(row.statsResult==DXGI_ERROR_FRAME_STATISTICS_DISJOINT)++disjoint;
            else ++errors;
            return;
        }
        auto& f=row.stats;
        row.match=history.observe(f.PresentCount,f.PresentRefreshCount,f.SyncQPCTime.QuadPart,ticksNow());
        matches+=row.match!=0;
    }
    void csv(std::ostream& out)const{
        out<<"pid,chain_token,qpc_hz,begin_qpc,end_qpc,b_id,kind,token,present_hr,success,id_hr,present_id,"
              "stats_hr,os_present_id,os_refresh,os_sync_qpc,matched_token\n";
        for(auto& r:rows){
            out<<GetCurrentProcessId()<<','<<chainToken<<','<<qpcFrequency()<<','<<r.begin<<','<<r.end<<','
               <<(r.token+1)/2<<','<<((r.token&1)?"FG":"capture")<<','<<r.token<<','<<r.result<<','<<(r.result==S_OK)<<',';
            if(r.result==S_OK)out<<r.idResult;
            out<<',';
            if(r.idResult==S_OK&&r.id)out<<r.id;
            out<<',';
            if(r.probe)out<<r.statsResult;
            auto& f=r.stats;
            if(r.statsResult==S_OK)out<<','<<f.PresentCount<<','<<f.PresentRefreshCount<<','<<f.SyncQPCTime.QuadPart;
            else out<<",,,";
            out<<',';
            if(r.match)out<<r.match;
            out<<'\n';
        }
    }
    void save()const{
        // Save each session first; fixed names remain convenient latest
        // copies. File writes occur after the capture/worker threads join.
        auto stamp=std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
        auto suffix="-"+std::to_string(stamp)+"-"+std::to_string(GetCurrentProcessId())+
                    "-"+std::to_string(chainToken)+".csv";
        auto traceName="qwfg-trace"+suffix,phaseName="qwfg-phase"+suffix,
             contentName="qwfg-content"+suffix;
        auto latest=[](const std::string& archive,const char* name,bool saved){
            if(!saved)return;
            std::error_code ec;
            std::filesystem::copy_file(logPath(archive.c_str()),logPath(name),
                                       std::filesystem::copy_options::overwrite_existing,ec);
            if(ec)report("trace_latest_copy_failed=",name," error=",ec.value());
        };
        std::ofstream out(logPath(traceName.c_str()),std::ios::trunc);
        csv(out);out.close();
        report("trace_saved=",out.good()," file=",traceName," chain_token=",chainToken," attempts=",rows.size(),
            " omitted=",overflow," os_stats_probes=",probes," disjoint=",disjoint," stats_errors=",errors,
            " sampled_id_matches=",matches," physical_scanout=unknown");
        latest(traceName,"qwfg-trace.csv",out.good());
        std::ofstream slots(logPath(phaseName.c_str()),std::ios::trunc);
        phase.csv(slots,chainToken);slots.close();
        report("phase_saved=",slots.good()," file=",phaseName," chain_token=",chainToken," tickets=",phase.rows.size(),
               " omitted=",phase.omitted," focus_resets=",phase.focusResets," physical_scanout=unknown");
        latest(phaseName,"qwfg-phase.csv",slots.good());
        latest(contentName,"qwfg-content.csv",content.save(contentName.c_str()));
    }
};

// Once at startup. A cloned source may drive more than one target.
// Log each matching active path, never a monitor identifier or device path.
void logRefresh(HMONITOR monitor){
    MONITORINFOEXW m{};m.cbSize=sizeof(m);
    UINT32 paths=0,modes=0;
    if(GetMonitorInfoW(monitor,&m)&&GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS,&paths,&modes)==ERROR_SUCCESS){
        std::vector<DISPLAYCONFIG_PATH_INFO> active(paths);
        std::vector<DISPLAYCONFIG_MODE_INFO> info(modes);
        if(QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS,&paths,active.data(),&modes,info.data(),nullptr)==ERROR_SUCCESS){
            unsigned found=0;
            for(UINT32 i=0;i<paths;++i){
                auto& src=active[i].sourceInfo;
                DISPLAYCONFIG_SOURCE_DEVICE_NAME name{};
                name.header={DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME,sizeof(name),src.adapterId,src.id};
                auto rate=active[i].targetInfo.refreshRate;
                if(DisplayConfigGetDeviceInfo(&name.header)==ERROR_SUCCESS&&
                    lstrcmpiW(name.viewGdiDeviceName,m.szDevice)==0&&rate.Numerator&&rate.Denominator){
                    report("display_config_target_hz=",rate.Numerator,"/",rate.Denominator);
                    ++found;
                }
            }
            if(found)return;
        }
    }
    report("display_config_target_hz=NA");
}
