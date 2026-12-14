// Pure host-clock decisions shared by the output loop and deterministic replays.
use crate::budget::{Admission,BudgetController,Tier};
use crate::pacing::{real_due,slot_action,SlotAction};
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
    tier:Tier, pub mid:bool,pub due:Instant,pub mid_deadline:Instant,expire:Instant,wait:Wait,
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
            1=>{b.outcome(self.tier,true);self.mid=false;}
            3=>self.wait=Wait::Output,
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
}
