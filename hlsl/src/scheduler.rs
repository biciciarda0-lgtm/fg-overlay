// Pure host-clock decisions shared by the output loop and deterministic replays.
use crate::budget::{Admission,BudgetController,Tier};
use crate::pacing::{retry_delay,real_due,slot_action,SlotAction};
use std::time::{Duration,Instant};

pub enum Work<T> { Replace(T), Service, Stale }
pub fn next_work<T>(latest:Option<T>,now:Instant,age_limit:Duration,arrival:impl FnOnce(&T)->Instant)->Work<T>{
    match latest {
        Some(f) if now.saturating_duration_since(arrival(&f))>age_limit=>Work::Stale,
        Some(f)=>Work::Replace(f),
        None=>Work::Service,
    }
}

#[derive(Debug,PartialEq,Eq,Clone,Copy)]
pub enum Decision { Seed, Superseded, Late, NativeLate, Overload, ComputeBusy, OutputBusy, Submitted, Probe }
impl Decision {
    pub fn mid(self)->bool{matches!(self,Self::Submitted|Self::Probe)}
    pub fn eligible(self)->bool{!matches!(self,Self::Seed|Self::Superseded)}
}

// A denied or unpaired frame is seeded once by the caller and is due immediately.
pub fn admit(b:&mut BudgetController,age:Duration,half:Duration,eligible:bool,newer:bool,
             submit:impl FnOnce(Tier,u32)->i32)->Result<Decision,String>{
    use Decision::*;
    let tier=b.tier();
    let result=if newer{Superseded}else if !eligible{Seed}else{
        let a=b.admit(age,half);
        match a{
            Admission::Deadline=>Late,
            Admission::EstimatedOverload=>Overload,
            _=>match submit(tier,b.slack_us(age,half,a)){
                2 if a==Admission::Probe=>Probe,
                2=>Submitted,
                3=>ComputeBusy,
                4=>OutputBusy,
                5=>NativeLate,
                rc=>return Err(format!("GPU submit failed: {rc}")),
            }
        }
    };
    match result{
        ComputeBusy|Overload=>b.outcome(tier,false),
        OutputBusy|Late|NativeLate=>b.output_pressure(),
        Superseded=>b.gap(),
        _=>{}
    }
    Ok(result)
}

#[derive(Debug,Clone,Copy,PartialEq,Eq)]
enum Wait { Unknown, Compute, Output }
pub struct Slot {
    tier:Tier, pub mid:bool,pub due:Instant,pub mid_deadline:Instant,pub expire:Instant,wait:Wait,
}
impl Slot {
    pub fn new(tier:Tier,arrival:Instant,half:Duration,age_limit:Duration,mid:bool)->Self{
        let due=real_due(arrival,half,mid);
        let mid_deadline=if mid{due-BudgetController::guard(half)}else{due};
        Self{tier,mid,due,mid_deadline,expire:arrival+age_limit,wait:Wait::Unknown}
    }
    // Only one final outcome, even after repeated polls. A successful mid
    // keeps its original real deadline. Expiry releases the real immediately.
    pub fn action(&mut self,now:Instant,newer:bool,b:&mut BudgetController)->SlotAction{
        // The mailbox may have been refilled during native submission.
        if newer{return SlotAction::Wait;}
        let action=slot_action(now,self.mid,self.due,self.mid_deadline,self.expire);
        if self.mid&&matches!(action,SlotAction::Drop|SlotAction::SkipMid){
            if self.wait==Wait::Compute{b.outcome(self.tier,false);}else{b.output_pressure();}
            if action==SlotAction::SkipMid{self.mid=false;self.due=now;}
        }
        action
    }
    pub fn mid_result(&mut self,rc:i32,now:Instant,b:&mut BudgetController)->Result<(),String>{
        match rc{
            1=>{b.outcome(self.tier,true);self.mid=false;self.wait=Wait::Unknown;}
            3|6=>self.wait=Wait::Output,
            4=>self.wait=Wait::Compute,
            0|5=>{b.output_pressure();self.mid=false;self.due=now;}
            _=>return Err(format!("Midpoint Present failed: {rc}")),
        }
        Ok(())
    }
    pub fn replaced(&self,b:&mut BudgetController){
        if self.mid&&self.wait==Wait::Compute{b.outcome(self.tier,false);}
        else{b.output_pressure();}
    }
}

// The native chain owns a consumed credit. This state belongs to the
// output thread and survives ticket replacement. A producer wake alone
// never clears a missing credit or authorizes an early DXGI retry.
#[derive(Default)]
pub struct OutputGate {
    credit_missing:bool,
    retry_at:Option<Instant>,
    backoff:u32,
    real_confirmed:bool,
    awaiting_real_after_mid:bool,
    lost:u8,
    cool_until:Option<Instant>,
}
#[derive(Debug,PartialEq,Eq)]
pub enum Sleep { Idle, Credit, Drawing, Query }

impl OutputGate {
    pub fn ready(&self,now:Instant)->bool{
        !self.credit_missing && self.retry_at.is_none_or(|t|now>=t)
    }
    pub fn credit_received(&mut self){self.credit_missing=false;}
    pub fn allows_compute(&self,now:Instant)->bool{
        self.real_confirmed && !self.credit_missing && self.retry_at.is_none()
            && self.cool_until.is_none_or(|t|now>=t)
    }
    pub fn admit(&mut self,b:&mut BudgetController,age:Duration,half:Duration,
                 eligible:bool,newer:bool,now:Instant,submit:impl FnOnce(Tier,u32)->i32)->Result<Decision,String>{
        if eligible&&!newer&&!self.allows_compute(now){
            b.output_pressure();
            return Ok(Decision::OutputBusy);
        }
        let decision=admit(b,age,half,eligible,newer,submit)?;
        if decision.mid(){self.real_confirmed=false;}
        Ok(decision)
    }
    pub fn draw_result(&mut self,mid:bool,rc:i32,now:Instant){
        self.credit_missing=rc==3;
        self.retry_at=None;
        if rc==6 {
            self.backoff=(self.backoff*2).clamp(1,8);
            self.retry_at=Some(now+Duration::from_millis(self.backoff.into()));
        }else if rc==1 {
            self.backoff=0;
            if mid{self.awaiting_real_after_mid=true;}else{
                self.real_confirmed=true;
                if self.awaiting_real_after_mid{
                    self.awaiting_real_after_mid=false;
                    self.lost=0;
                    self.cool_until=None;
                }
            }
        }else if rc==0 { *self=Self::default(); }
    }
    pub fn missed(&mut self,slot:&mut Slot,now:Instant){
        // A mid that used the only available credit can also cost its real
        // frame. Count that pressure once, before replacing the real ticket.
        if self.awaiting_real_after_mid{
            self.awaiting_real_after_mid=false;
            if !self.credit_missing&&self.retry_at.is_none(){return;}
        }else if slot.wait!=Wait::Output{return;}
        slot.wait=Wait::Unknown;
        self.lost=self.lost.saturating_add(1);
        if self.lost>=2{self.cool_until=Some(now+Duration::from_millis(100));}
    }
    pub fn sleep(&self,slot:Option<&Slot>,now:Instant)->(Sleep,Duration){
        let Some(p)=slot else{return (Sleep::Idle,Duration::from_millis(8));};
        let end=if p.mid{p.mid_deadline}else{p.expire};
        if self.credit_missing{return (Sleep::Credit,retry_delay(end,now));}
        if let Some(t)=self.retry_at{return (Sleep::Drawing,retry_delay(end.min(t),now));}
        if p.mid && p.wait==Wait::Compute{
            return (Sleep::Query,retry_delay(end,now).min(Duration::from_micros(500)));
        }
        (Sleep::Idle,retry_delay(p.due.min(end),now))
    }
}

#[cfg(test)]
mod replay {
    use super::*;
    use crate::budget::Profile;
    use crate::pacing::{SourceClock,SourceLimiter};
    const HALF:Duration=Duration::from_millis(8);
    const AGE:Duration=Duration::from_millis(70);

    #[test]
    fn cap_traces_include_jitter_stall_and_resume(){
        for hz in [30u32,60,72]{
            let t=Instant::now();
            let period=Duration::from_secs_f64(1./f64::from(hz));
            let mut limiter=SourceLimiter::new(period);
            let mut clock=SourceClock::new(period);
            let mut budget=BudgetController::new(Profile::Auto);
            let mut accepted=0;
            // 360-Hz host opportunities with bounded, deterministic jitter.
            for tick in 0..720u64{
                let us=tick*1_000_000/360+[0,180,70,240][tick as usize%4];
                let now=t+Duration::from_micros(us);
                if !limiter.accept(now){continue;}
                let paired=clock.pair_allowed(now,Some((tick*10_000_000/360) as i64),true,false);
                let half=clock.half();
                let d=admit(&mut budget,Duration::ZERO,half,paired,false,|_,_|2).unwrap();
                assert_eq!(d.mid(),accepted>0);
                let mut slot=Slot::new(budget.tier(),now,half,clock.age_limit(),d.mid());
                if d.mid(){
                    assert_eq!(slot.action(now,false,&mut budget),SlotAction::Mid);
                    slot.mid_result(1,now,&mut budget).unwrap();
                    assert_eq!(slot.action(now,false,&mut budget),SlotAction::Wait);
                }
                assert_eq!(slot.action(slot.due,false,&mut budget),SlotAction::Real);
                accepted+=1;
            }
            assert_eq!(accepted,hz*2);
            let resume=t+Duration::from_secs(4);
            assert!(limiter.accept(resume));
            assert!(!clock.pair_allowed(resume,None,true,false));
            assert!(!limiter.accept(resume+Duration::from_millis(1)));
            assert!(limiter.accept(resume+period));
            assert!(clock.pair_allowed(resume+period,None,true,false));
        }
    }

    #[test]
    fn newest_real_preempts_due_real_or_midpoint_without_new_compute(){
        let t=Instant::now();
        let now=t+Duration::from_millis(17);
        let mut b=BudgetController::new(Profile::Auto);
        for mid in [false,true]{
            let mut old=Slot::new(b.tier(),t,HALF,AGE,mid);
            assert_eq!(old.action(now,true,&mut b),SlotAction::Wait);
            let Work::Replace((id,arrival))=next_work(Some((42,now)),now,AGE,|f|f.1) else{panic!()};
            assert_eq!(id,42);
            old.replaced(&mut b);
            let mut clock=SourceClock::new(HALF*2);
            clock.pair_allowed(t,None,true,false);
            let paired=clock.pair_allowed(arrival,None,true,true);
            let d=admit(&mut b,Duration::ZERO,HALF,paired,false,|_,_|panic!()).unwrap();
            assert_eq!(d,Decision::Seed);
            assert!(!d.eligible());
            let mut new=Slot::new(b.tier(),arrival,HALF,AGE,d.mid());
            assert_eq!(new.action(now,false,&mut b),SlotAction::Real);
        }
        assert!(matches!(next_work(Some(t),now+AGE,AGE,|f|*f),Work::Stale));
        assert!(matches!(next_work(None::<Instant>,now,AGE,|f|*f),Work::Service));
        assert_eq!(admit(&mut b,Duration::ZERO,HALF,true,true,|_,_|panic!()).unwrap(),Decision::Superseded);
        assert_eq!(b.switches,0);
    }

    #[test]
    fn repeated_compute_waits_count_once_and_release_real_at_deadline(){
        let mut b=BudgetController::new(Profile::Auto);
        let start=Instant::now();
        for i in 0..3{
            let t=start+HALF*(2*i);
            let mut slot=Slot::new(b.tier(),t,HALF,AGE,true);
            for poll in 0..12{
                let now=t+Duration::from_micros(500*poll);
                assert_eq!(slot.action(now,false,&mut b),SlotAction::Mid);
                slot.mid_result(4,now,&mut b).unwrap();
                assert_eq!(b.tier(),Tier::Balanced);
            }
            let deadline=t+Duration::from_millis(6);
            assert_eq!(slot.action(deadline,false,&mut b),SlotAction::SkipMid);
            assert_eq!(slot.action(deadline,false,&mut b),SlotAction::Real);
            assert_eq!(slot.action(t+AGE,false,&mut b),SlotAction::Drop);
        }
        assert_eq!(b.tier(),Tier::Performance);
        assert!(!b.finish_window(HALF));
    }

    #[test]
    fn compute_backlog_and_swap_chain_backpressure_are_distinct(){
        let mut busy=BudgetController::new(Profile::Auto);
        for _ in 0..3{
            assert_eq!(admit(&mut busy,Duration::ZERO,HALF,true,false,|_,_|3).unwrap(),Decision::ComputeBusy);
        }
        assert_eq!(busy.tier(),Tier::Performance);
        let mut b=BudgetController::new(Profile::Auto);
        let t=Instant::now();
        for i in 1..=6{
            assert!(b.sample(i,1,[0.3,0.2]));
            for _ in 0..12{
                assert_eq!(admit(&mut b,Duration::ZERO,HALF,true,false,|_,_|4).unwrap(),Decision::OutputBusy);
                let mut slot=Slot::new(b.tier(),t,HALF,AGE,true);
                slot.mid_result(3,t,&mut b).unwrap();
                assert_eq!(slot.action(t+HALF,false,&mut b),SlotAction::SkipMid);
            }
            assert!(!b.finish_window(HALF));
            assert_eq!(b.tier(),Tier::Balanced);
        }
    }

    #[test]
    fn pending_real_vetoes_upgrade_without_an_eligible_miss(){
        let mut b=BudgetController::new(Profile::Auto);
        for i in 1..=7{
            assert!(b.sample(i,1,[0.5,0.5]));
            for _ in 0..12{b.outcome(Tier::Balanced,true);}
            if i<=4{Slot::new(b.tier(),Instant::now(),HALF,AGE,false).replaced(&mut b);}
            assert_eq!(b.finish_window(HALF),i==7);
        }
        assert_eq!(b.tier(),Tier::Quality);
    }

    #[test]
    fn compressed_callbacks_and_unavailable_timing(){
        let mut c=SourceClock::new(HALF*2);
        let now=Instant::now();
        assert!(!c.pair_allowed(now,Some(0),true,false));
        assert!(c.pair_allowed(now+Duration::from_millis(3),Some(160000),true,false));
        assert_eq!(c.half(),Duration::from_micros(1500));
        assert_eq!(c.window_half(),HALF);
        let mut b=BudgetController::new(Profile::Auto);
        assert_eq!(admit(&mut b,Duration::from_micros(400),c.half(),true,false,|_,_|panic!()).unwrap(),Decision::Late);
        for id in 1..=6{
            assert!(!b.sample(id,1,[-1.,-1.]));
            for _ in 0..15{b.outcome(Tier::Balanced,true);}
            assert!(!b.finish_window(HALF));
        }
        assert_eq!(b.tier(),Tier::Balanced);
    }
    #[test]
    fn time_lost_inside_native_calls_releases_real_without_compute_penalty(){
        let mut b=BudgetController::new(Profile::Auto);
        assert!(b.sample(1,1,[1.8,0.9]));
        let t=Instant::now();
        for _ in 0..6{
            let d=admit(&mut b,Duration::from_millis(1),HALF,true,false,|_,us|{
                assert!((1999..=2000).contains(&us));
                5
            }).unwrap();
            assert_eq!(d,Decision::NativeLate);
            assert!(!d.mid());
            let mut s=Slot::new(b.tier(),t,HALF,AGE,true);
            s.mid_result(5,t+HALF,&mut b).unwrap();
            assert_eq!(s.action(t+HALF,false,&mut b),SlotAction::Real);
        }
        assert_eq!(b.tier(),Tier::Balanced);
    }

    #[test]
    fn jittered_144hz_credit_after_capture_preserves_real_deadlines(){
        // 60 Hz source. Prior real was accepted late, 4-5 ms before this
        // arrival, and the next compositor opportunity is one tick later.
        // This fixes the external credit trace for both policies. Simulated
        // compute finishes in 1 ms. No DXGI timing is inferred from it.
        let base=Instant::now();
        let tick=Duration::from_secs_f64(1./144.);
        let half=Duration::from_micros(8333);
        let mut gate=OutputGate::default();
        let mut budget=BudgetController::new(Profile::Auto);
        let mut old=BudgetController::new(Profile::Auto);
        let mut mids=[0;2];
        for i in 0..60u32{
            let t=base+Duration::from_secs(1)+half*(i*2);
            let prior=t-Duration::from_micros([4000,4500,5000,7800][i as usize%4]);
            let credit=prior+tick;
            gate.draw_result(false,1,prior);
            let legacy=admit(&mut old,Duration::ZERO,half,true,false,|_,_|if credit>t{4}else{2}).unwrap();
            mids[0]+=legacy.mid() as usize;
            let d=gate.admit(&mut budget,Duration::ZERO,half,true,false,t,|_,_|2).unwrap();
            assert!(d.mid());
            let mut slot=Slot::new(budget.tier(),t,half,AGE,d.mid());
            if credit>t{
                gate.draw_result(true,3,t);
                slot.mid_result(3,t,&mut budget).unwrap();
                let (kind,delay)=gate.sleep(Some(&slot),t);
                assert_eq!(kind,Sleep::Credit);
                assert!(delay>credit-t);
                assert!(!gate.ready(credit));
                gate.credit_received();
            }
            let ready=credit.max(t+Duration::from_millis(1));
            assert!(gate.ready(ready));
            assert_eq!(slot.action(ready,false,&mut budget),SlotAction::Mid);
            gate.draw_result(true,1,ready);
            slot.mid_result(1,ready,&mut budget).unwrap();
            mids[1]+=1;
            assert_eq!(slot.due,t+half);
            assert_eq!(slot.action(slot.due,false,&mut budget),SlotAction::Real);
            assert!(ready+tick<t+half*2);
        }
        assert_eq!(mids,[15,60]); // constrained opportunities only
    }

    #[test]
    fn sixty_hz_late_credits_cool_down_then_recover(){
        let tick=Duration::from_secs_f64(1./60.);
        let t=Instant::now();
        let mut b=BudgetController::new(Profile::Auto);
        let mut g=OutputGate::default();
        g.draw_result(false,1,t);
        let mut submits=0;
        for i in 0..8{
            let now=t+tick*i;
            let d=g.admit(&mut b,Duration::ZERO,tick/2,true,false,now,|_,_|{submits+=1;2}).unwrap();
            let mut p=Slot::new(b.tier(),now,tick/2,AGE,d.mid());
            g.draw_result(d.mid(),3,now);
            if d.mid(){
                p.mid_result(3,now,&mut b).unwrap();
                let deadline=p.mid_deadline;
                assert_eq!(p.action(deadline,false,&mut b),SlotAction::SkipMid);
                g.missed(&mut p,deadline);
            }else{assert_eq!(d,Decision::OutputBusy);}
            let credit=now+tick*3/4;
            assert!(!g.ready(credit));
            g.credit_received();
            assert!(g.ready(credit));
            assert_eq!(p.action(credit,false,&mut b),SlotAction::Real);
            g.draw_result(false,1,credit);
        }
        assert_eq!(submits,2);
        assert!(g.allows_compute(t+tick*8));
        assert_eq!(b.tier(),Tier::Balanced);
    }

    #[test]
    fn consumed_credit_retries_back_off_and_survive_replacement(){
        let mut now=Instant::now();
        let mut g=OutputGate::default();
        let mut b=BudgetController::new(Profile::Auto);
        let mut p=Slot::new(b.tier(),now,HALF,AGE,true);
        for ms in [1,2,4,8,8,8]{
            let step=Duration::from_millis(ms);
            g.draw_result(p.mid,6,now);
            if p.mid{p.mid_result(6,now,&mut b).unwrap();}
            let (kind,delay)=g.sleep(Some(&p),now);
            assert_eq!(kind,Sleep::Drawing);
            assert_eq!(delay,step.min(if p.mid{p.mid_deadline-now}else{step}));
            assert!(!g.ready(now+step/2)); // earlier producer/stop wake
            now+=step;
            if p.mid&&now>=p.mid_deadline{
                assert_eq!(p.action(now,false,&mut b),SlotAction::SkipMid);
                g.missed(&mut p,now);
                p=Slot::new(b.tier(),now,HALF,AGE,false);
            }
            assert!(g.ready(now));
        }
        assert_eq!(p.action(now,false,&mut b),SlotAction::Real);
        g.draw_result(false,1,now);
        assert!(g.allows_compute(now));
    }

    #[test]
    fn blocked_output_reseeds_latest_only_until_real_confirmed(){
        let t=Instant::now();
        let mut g=OutputGate::default();
        let mut b=BudgetController::new(Profile::Auto);
        g.draw_result(false,1,t);
        assert!(g.admit(&mut b,Duration::ZERO,HALF,true,false,t,|_,_|2).unwrap().mid());
        g.draw_result(true,3,t);
        let mut p=Slot::new(b.tier(),t,HALF,AGE,true);
        p.mid_result(3,t,&mut b).unwrap();
        for i in 1..=120{
            let now=t+HALF*(2*i);
            assert_eq!(p.action(now,true,&mut b),SlotAction::Wait);
            p.replaced(&mut b);
            let d=g.admit(&mut b,Duration::ZERO,HALF,false,false,now,|_,_|panic!()).unwrap();
            assert_eq!(d,Decision::Seed);
            p=Slot::new(b.tier(),now,HALF,AGE,false);
            assert_eq!(g.sleep(Some(&p),now),(Sleep::Credit,Duration::from_millis(8)));
            assert!(!g.ready(now));
        }
        assert_eq!(p.action(p.expire,false,&mut b),SlotAction::Drop);
        g.credit_received();
        assert!(!g.allows_compute(p.expire));
        g.draw_result(false,1,p.expire);
        assert!(g.allows_compute(p.expire));
        // A focus reset or rebuilt chain requires a real before the next pair.
        g=OutputGate::default();
        assert!(g.ready(p.expire));
        assert_eq!(g.admit(&mut b,Duration::ZERO,HALF,true,false,p.expire,|_,_|panic!()).unwrap(),Decision::OutputBusy);
        assert_eq!(g.sleep(None,p.expire).0,Sleep::Idle);
    }

    #[test]
    fn real_displaced_after_successful_mid_also_limits_dispatch(){
        let t=Instant::now();
        let mut g=OutputGate::default();
        let mut b=BudgetController::new(Profile::Auto);
        g.draw_result(false,1,t);
        for i in 0..2{
            let now=t+HALF*(4*i);
            assert!(g.admit(&mut b,Duration::ZERO,HALF,true,false,now,|_,_|2).unwrap().mid());
            let mut p=Slot::new(b.tier(),now,HALF,AGE,true);
            g.draw_result(true,1,now);
            p.mid_result(1,now,&mut b).unwrap();
            g.draw_result(false,3,p.due);
            g.missed(&mut p,now+HALF*2);
            g.credit_received();
            g.draw_result(false,1,now+HALF*2);
        }
        assert!(!g.allows_compute(t+HALF*8));
        assert!(g.allows_compute(t+HALF*20));
    }
}
