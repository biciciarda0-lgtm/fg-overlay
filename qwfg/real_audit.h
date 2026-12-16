// SPDX-License-Identifier: MIT
#pragma once
#include "pacing.h"
#include <array>
#include <vector>
#include <ostream>

namespace qw {
enum class Outcome : unsigned {
    shown, batch, inactive, invalid, limited, pool, copyExpired, focus, displaced,
    coalesced, preFocus, stale, expired, late, stopped, aborted, count
};
// Session mutex protects the producer and presenter. No GPU objects here.
// At most one active real, two waiting, and three being drained from WGC.
struct RealAudit {
    struct Row {
        Id raw=0,id=0;
        Us stamp=0,arrival=0,done=0;
        Outcome outcome{};
    };
    static constexpr const char* names[]={"presented","batch","inactive","invalid_stamp",
        "source_limit","pool_busy","copy_expired","focus_reset","displaced","coalesced",
        "pre_focus","stale","expired","late_draw","stopped","aborted"};
    static_assert(sizeof(names)/sizeof(*names)==size_t(Outcome::count));
    static constexpr size_t limit=32768;
    std::array<Row,8> live{};
    std::array<Id,size_t(Outcome::count)> counts{};
    std::vector<Row> rows;
    Id seen=0,errors=0,omitted=0,preempted=0;
    explicit RealAudit(bool enabled=false){if(enabled)rows.reserve(limit);}
    Id begin(Us stamp,Us arrival){
        const Id key=++seen;
        for(auto& r:live)if(!r.raw){r={key,0,stamp,arrival};return key;}
        ++errors;return 0;
    }
    void finish(Id key,Outcome why,Us now,Id id=0){
        if(!key)return;
        for(auto& r:live)if(r.raw==key){
            r.id=id;r.done=now;r.outcome=why;
            ++counts[size_t(why)];
            if(rows.size()<limit&&rows.capacity())rows.push_back(r);
            else ++omitted;
            r={};return;
        }
        ++errors;
    }
    void close(Us now){
        for(auto& r:live)if(r.raw)finish(r.raw,Outcome::aborted,now,r.id);
    }
    void write(std::ostream& out,Us start)const{
        Id total=0;
        out<<"real_audit raw="<<seen;
        for(size_t i=0;i<counts.size();++i){
            total+=counts[i];out<<" "<<names[i]<<"="<<counts[i];
        }
        out<<" fg_preempted="<<preempted<<" omitted="<<omitted<<" errors="<<errors
           <<" reconciled="<<(total==seen&&!errors)<<"\n";
        out<<"real_frame raw_id,frame_id,source_us,arrival_us,end_us,outcome\n";
        for(const auto& r:rows)
            out<<"real_frame "<<r.raw<<','<<r.id<<','<<(r.stamp?r.stamp-start:0)<<','
               <<r.arrival-start<<','<<r.done-start<<','<<names[size_t(r.outcome)]<<'\n';
    }
};
}
