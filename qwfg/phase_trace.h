// SPDX-License-Identifier: MIT
#pragma once
#include "capture_path.h"
#include <ostream>
#include <vector>

namespace qw {
// Presenter only. One record per admitted real, including abandoned tickets.
// Leave the existing per-Present attempt CSV and OS probes intact.
struct WorkerSample {
    Id id=0;
    Us duration=0,budget=0,finished=0;
    bool submitted=false,published=false;
};
struct PhaseTrace {
    struct Row {
        Frame frame;
        Us admitted,due,midDue,cutoff;
        const char *phase,*fg,*real="pending";
        bool previousFG;
        Us realSubmit=0,midSubmit=0,realEnd=0;
        unsigned credits=0,retries=0;
        Us held=0,creditWait=0,otherWait=0;
        Us cadence=0,candidate=0,window=0,cost=0,probeDelay=0;
        unsigned cadenceRun=0;
        BudgetDecision budget{};
        WorkerSample job{};
        Us guardFloor=0,guardAdvance=0,balancedShift=0,mixedMean=0;
    };
    static constexpr size_t limit=8192;
    std::vector<Row> rows;
    uint64_t omitted=0,focusResets=0;
    bool active=false,previousFG=false;
    PhaseTrace(){rows.reserve(limit);}
    static const char* reason(Skip why){
        static constexpr const char* names[]={"none","replace","worker","credit","retry",
            "cooldown","sequence","source_fast","source_slow","host_fast","host_slow",
            "budget","clock","pacing","present_pressure"};
        static_assert(sizeof(names)/sizeof(*names)==size_t(Skip::count));
        return names[size_t(why)];
    }
    void finish(const char* status){
        if(active)rows.back().real=status;
        active=false;
    }
    void focus(){
        finish("focus");previousFG=false;++focusResets;
    }
    void begin(const Plan& p,Us now,Admission a){
        finish("replaced");
        if(rows.size()==limit){++omitted;return;}
        const char* fg=a==Admission::seed?"seed":a==Admission::refresh?"disabled":
                       p.mid?"requested":reason(p.skip);
        rows.push_back({p.pending,now,p.realDue,p.midDue,p.cutoff,p.phase.event,fg,"pending",previousFG});
        auto& row=rows.back();
        row.cadence=p.phase.cadence;row.candidate=p.phase.candidate;
        row.cadenceRun=p.phase.cadenceRun;row.window=std::max<Us>(0,p.cutoff-now);
        row.budget=p.decision;
        row.guardFloor=p.guardFloor;row.guardAdvance=p.guardAdvance;
        row.balancedShift=p.balancedShift;row.mixedMean=p.a22?p.mixedCadence.average:0;
        row.cost=p.cost;row.probeDelay=p.probeDelay;
        active=true;
    }
    // A cancelled job may finish after its ticket has been replaced.
    void completed(WorkerSample sample){
        auto it=std::lower_bound(rows.begin(),rows.end(),sample.id,
            [](const Row& r,Id id){return r.frame.id<id;});
        if(it!=rows.end()&&it->frame.id==sample.id)it->job=sample;
    }
    void drop(const char* why){
        if(active)rows.back().fg=why;
    }
    void waited(const Plan& p,Us begin,Us end,bool credit){
        if(!active||end<=begin)return;
        auto& r=rows.back();
        if(credit){r.creditWait+=end-begin;return;}
        // Only count the real-only part of a wait as deliberate hold.
        Us deliberate=p.mid?0:std::max<Us>(0,std::min(end,p.realDue)-
                                           std::max({begin,p.pending.source,p.retry}));
        r.held+=deliberate;
        r.otherWait+=end-begin-deliberate;
    }
    void draw(bool mid,Draw result,Us submit,Us end,bool sentMid){
        if(!active)return;
        auto& r=rows.back();
        if(submit)(mid?r.midSubmit:r.realSubmit)=submit;
        if(result==Draw::credit)++r.credits;
        if(result==Draw::drawing)++r.retries;
        if(result==Draw::late){
            if(mid)drop("late");
            else finish("late");
        }
        if(result!=Draw::ok)return;
        if(mid)r.fg="ok";
        else {previousFG=sentMid;r.realEnd=end;finish("ok");}
    }
    void csv(std::ostream& out,Us chain)const{
        out<<"chain_token,b_id,source_us,arrival_us,admit_us,real_plan_us,mid_plan_us,cutoff_us,"
             "hold_plan_us,source_wait_us,phase,prev_fg,fg,real,mid_submit_us,mid_error_us,"
             "real_submit_us,real_error_us,real_end_us,credit_misses,retries,held_us,credit_wait_us,other_wait_us,confirmed_span_us,candidate_span_us,cadence_run,admit_window_us,last_cost_us,probe_delay_us,"
             "estimate_age_us,estimate_us,admit_slack_us,present_cost_us,budget_reason,"
             "worker_state,request_us,request_budget_us,worker_slack_us,worker_end_us,cadence_floor_us,deadline_advance_us,balanced_mid_shift_us,mixed_cadence_mean_us,raw_span_us,host_span_us,capture_wait_us,previous_close_us,previous_capture_work_us,capture_drain_us,capture_batch,source_jump,source_interrupted,"
             "wgc_buffers,callback_to_dequeue_us,discard_close_us,previous_surface_release_us,"
             "previous_close_only_us,previous_discard_close_us,previous_skipped,delivery_hint\n";
        for(auto& r:rows){
            Us source=r.frame.source;
            out<<chain<<','<<r.frame.id<<','<<source<<','<<r.frame.arrival<<','<<r.admitted<<','
               <<r.due<<','<<r.midDue<<','<<r.cutoff<<','
               <<std::max<Us>(0,r.due-std::max(source,r.admitted))<<','
               <<std::max<Us>(0,source-r.admitted)<<','<<r.phase<<','<<r.previousFG<<','
               <<r.fg<<','<<r.real<<',';
            if(r.midSubmit)out<<r.midSubmit<<','<<r.midSubmit-r.midDue;
            else out<<',';
            out<<',';
            if(r.realSubmit)out<<r.realSubmit<<','<<r.realSubmit-r.due;
            else out<<',';
            out<<','<<r.realEnd<<','<<r.credits<<','<<r.retries
               <<','<<r.held<<','<<r.creditWait<<','<<r.otherWait<<','<<r.cadence<<','<<r.candidate
               <<','<<r.cadenceRun<<','<<r.window<<','<<r.cost<<','<<r.probeDelay
               <<','<<r.budget.age<<','<<r.budget.estimate<<','<<r.budget.slack
               <<','<<r.budget.present<<','<<r.budget.reason<<',';
            auto& w=r.job;
            if(w.id)out<<(!w.submitted?"censored":w.published?"published":"drained")<<','
                       <<w.duration<<','<<w.budget<<','<<w.budget-w.duration<<','<<w.finished;
            else out<<"unobserved,,,,";
            out<<','<<r.guardFloor<<','<<r.guardAdvance<<','<<r.balancedShift<<','<<r.mixedMean;
            const auto& c=r.frame.capture;
            out<<','<<c.rawSpan<<','<<c.hostSpan<<','<<c.wait<<','<<c.priorClose<<','<<c.priorWork
               <<','<<c.drain<<','<<c.batch<<','<<c.jumped<<','<<c.interrupted
               <<','<<c.buffers<<','<<c.callbackDelay<<','<<c.discardClose<<','<<c.priorRelease
               <<','<<c.priorCloseOnly<<','<<c.priorDiscardClose<<','<<c.priorSkipped
               <<','<<deliveryName(c.delivery)<<'\n';
        }
    }
};
}
