//! Adaptive compute admission. The deadline is host-clock time, while GPU
//! timestamps are only a sampled duration estimate, never proof of scanout.
use std::time::Duration;

#[derive(Debug,Clone,Copy,Default,PartialEq,Eq)]
pub enum Profile {#[default] Auto, Quality, Balanced, Performance}
impl Profile {
    pub const fn name(self)->&'static str {
        match self {Self::Auto=>"Auto",Self::Quality=>"Quality",Self::Balanced=>"Balanced",Self::Performance=>"Performance"}
    }
    const fn initial(self)->Tier {
        match self {Self::Quality=>Tier::Quality,Self::Auto|Self::Balanced=>Tier::Balanced,Self::Performance=>Tier::Performance}
    }
}
#[repr(u32)]
#[derive(Debug,Clone,Copy,Default,PartialEq,Eq)]
pub enum Tier {Quality=0,#[default] Balanced=1,Performance=2}
impl Tier {
    pub const fn name(self)->&'static str {
        match self {Self::Quality=>"Quality",Self::Balanced=>"Balanced",Self::Performance=>"Performance"}
    }
    const fn lower(self)->Self {match self {Self::Quality=>Self::Balanced,_=>Self::Performance}}
    const fn higher(self)->Self {match self {Self::Performance=>Self::Balanced,_=>Self::Quality}}
}
#[derive(Debug,Clone,Copy,PartialEq,Eq)]
pub enum Admission {Allow, Probe, Deadline, EstimatedOverload}

#[derive(Default,Clone,Copy)]
struct History {
    average:f64,
    peak:f64,
    fresh:bool,
    stale:u8,
}
impl History {
    fn push(&mut self,ms:f64){
        self.average=if self.peak==0.0{ms}else{0.5*self.average+0.5*ms};
        self.peak=ms.max(self.peak*0.75);
        self.fresh=true;
        self.stale=0;
    }
    fn estimate(self)->f64{self.average.max(self.peak)}
}

#[derive(Default)]
struct Window {
    slots:u64,misses:u64,output_pressure:bool,
}

pub struct BudgetController {
    window:Window,
    profile:Profile,tier:Tier,good_windows:u8,denied:u8,
    history:[History;3],last_id:u64,miss_run:u8,fast_switch:bool,
    pub switches:u64,
}
impl BudgetController {
    pub fn new(profile:Profile)->Self {
        Self{window:Window::default(),profile,tier:profile.initial(),good_windows:0,denied:0,
            history:Default::default(),last_id:0,miss_run:0,fast_switch:false,switches:0}
    }
    // One native batch covers every stage. Never reapply the latest sample
    // on repeated polls or at the diagnostic boundary.
    pub fn sample(&mut self,id:u64,tier:u32,ms:[f64;2])->bool {
        if id<=self.last_id{return false;}
        self.last_id=id;
        let total=ms[0]+ms[1];
        if tier!=self.tier as u32||!total.is_finite()||total<=0.0||
            !ms.iter().all(|v|*v>=0.0){return false;}
        self.history[tier as usize].push(total);
        true
    }
    pub fn tier(&self)->Tier {self.tier}
    pub fn estimate(&self)->f64 {self.history[self.tier as usize].estimate()}
    pub fn fresh(&self)->bool {self.history[self.tier as usize].fresh}
    pub fn reset_timing(&mut self){
        self.window=Window::default();
        self.history=Default::default();self.good_windows=0;self.denied=0;
        self.miss_run=0;self.fast_switch=false;
    }
    pub fn new_engine(&mut self){self.reset_timing();self.last_id=0;}
    pub fn guard(half:Duration)->Duration {(half/3).min(Duration::from_millis(2))}
    pub fn available_ms(half:Duration)->f64 {
        half.saturating_sub(Self::guard(half)).as_secs_f64()*1000.0
    }
    fn change(&mut self,next:Tier)->bool{
        if self.tier==next{return false;}
        self.window=Window::default();
        self.tier=next;self.switches+=1;
        self.good_windows=0;self.denied=0;self.miss_run=0;
        true
    }
    // Exactly one outcome per eligible opportunity. Busy retries within
    // the same slot and completions from a previous tier do not count.
    pub fn outcome(&mut self,tier:Tier,presented:bool){
        if self.profile!=Profile::Auto||tier!=self.tier{return;}
        self.window.slots+=1;
        self.window.misses+=(!presented) as u64;
        self.miss_run=if presented{0}else{self.miss_run.saturating_add(1)};
        if self.miss_run>=3&&!self.fast_switch&&self.change(self.tier.lower()){
            self.fast_switch=true;
        }
    }
    // A pending real or a busy swap chain is not a failed compute trial.
    // It prevents promotion, but cannot select a cheaper shader by itself.
    pub fn output_pressure(&mut self){
        self.window.output_pressure=true;
        self.gap();
    }
    pub fn gap(&mut self){self.miss_run=0;self.good_windows=0;}
    pub fn finish_window(&mut self,half:Duration)->bool{
        let Window{slots,misses,output_pressure}=std::mem::take(&mut self.window);
        self.observe(half,slots,misses,output_pressure)
    }
    // Once per second. Keep dormant tiers separate, expire old evidence
    // and never make a second change from the same window of misses.
    fn observe(&mut self,half:Duration,slots:u64,missed:u64,output_pressure:bool)->bool {
        let fresh=self.fresh().then(||self.estimate());
        for (i,h) in self.history.iter_mut().enumerate(){
            if !h.fresh{h.stale+=1;}
            h.fresh=false;
            // An overloaded target must survive the three promotion windows,
            // but age out so an old sample cannot veto recovery forever.
            let ttl=if i==self.tier as usize{2}else{5};
            if h.stale>=ttl{*h=History::default();}
        }
        if self.profile!=Profile::Auto{return false;}
        if std::mem::take(&mut self.fast_switch){return false;}
        let budget=Self::available_ms(half);
        let pressure=slots>=6&&missed.saturating_mul(5)>slots;
        let loaded=pressure||fresh.is_some_and(|v|v>budget*0.90);
        let good=!output_pressure&&slots>=6&&missed.saturating_mul(20)<=slots&&fresh.is_some_and(|v|v<budget*0.50);
        if loaded {
            self.good_windows=0;
            return self.change(self.tier.lower());
        }
        if good {
            self.good_windows=self.good_windows.saturating_add(1);
            let next=self.tier.higher();
            if self.good_windows>=3&&self.history[next as usize].estimate()<=budget*0.90{
                return self.change(next);
            }
        }else{self.good_windows=0;}
        false
    }
    // Preserve exactly the admission margin across the native context lock.
    pub fn slack_us(&self,age:Duration,half:Duration,a:Admission)->u32{
        let minimum=if a==Admission::Probe{2.0}else{(self.estimate()/0.90).max(0.75)};
        ((Self::available_ms(half)-age.as_secs_f64()*1000.0-minimum)*1000.0) as u32
    }
    pub fn admit(&mut self,age:Duration,half:Duration)->Admission {
        let remaining=Self::available_ms(half)-age.as_secs_f64()*1000.0;
        if remaining<=0.75{return Admission::Deadline;}
        if self.estimate()>remaining*0.90 {
            self.denied=self.denied.saturating_add(1);
            if self.denied>=8&&remaining>=2.0 {self.denied=0;return Admission::Probe;}
            return Admission::EstimatedOverload;
        }
        self.denied=0;Admission::Allow
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    const HALF:Duration=Duration::from_millis(8);
    fn window(c:&mut BudgetController,slots:u64,missed:u64,ms:Option<f64>)->bool{
        if let Some(ms)=ms{c.sample(c.last_id+1,c.tier() as u32,[ms,0.]);}
        c.observe(HALF,slots,missed,false)
    }
    #[test] fn automatic_degrades_then_recovers_with_hysteresis(){
        let mut c=BudgetController::new(Profile::Auto);
        assert_eq!(c.tier(),Tier::Balanced);
        assert!(window(&mut c,60,16,Some(8.0)));assert_eq!(c.tier(),Tier::Performance);
        for _ in 0..4{assert!(!window(&mut c,60,0,Some(1.0)));}
        assert!(window(&mut c,60,0,Some(1.0)));assert_eq!(c.tier(),Tier::Balanced);
        for _ in 0..2{assert!(!window(&mut c,60,0,Some(2.0)));}
        assert!(window(&mut c,60,0,Some(2.0)));assert_eq!(c.tier(),Tier::Quality);
    }
    #[test] fn manual_profiles_stay_fixed_and_reject_expired_slots(){
        for p in [Profile::Quality,Profile::Balanced,Profile::Performance]{
            let mut c=BudgetController::new(p);let before=c.tier();
            assert!(!window(&mut c,60,30,Some(15.0)));assert_eq!(c.tier(),before);
            assert_eq!(c.admit(Duration::from_millis(1),HALF),Admission::EstimatedOverload);
            for _ in 0..5{assert!(!window(&mut c,60,0,Some(1.0)));}
            assert_eq!(c.admit(Duration::from_millis(1),HALF),Admission::Allow);
            assert_eq!(c.admit(Duration::from_millis(6),HALF),Admission::Deadline);
        }
    }
    #[test] fn overload_probes_and_stale_sample_recovery(){
        let mut c=BudgetController::new(Profile::Auto);
        window(&mut c,60,40,Some(10.0)); // reduce to Performance
        window(&mut c,60,40,Some(10.0));
        for _ in 0..7{assert_eq!(c.admit(Duration::ZERO,HALF),Admission::EstimatedOverload);}
        assert_eq!(c.admit(Duration::ZERO,HALF),Admission::Probe);
        assert_eq!(c.admit(Duration::ZERO,HALF),Admission::EstimatedOverload);
        window(&mut c,0,0,None);window(&mut c,0,0,None);
        assert_eq!(c.admit(Duration::ZERO,HALF),Admission::Allow);
    }
    #[test] fn missing_or_invalid_gpu_timing_never_promotes(){
        let mut c=BudgetController::new(Profile::Auto);
        for v in [None,Some(f64::NAN),Some(-1.0),None] {assert!(!window(&mut c,60,0,v));}
        assert_eq!(c.tier(),Tier::Balanced);
    }
    #[test] fn paired_samples_gate_all_profiles_before_next_log(){
        for p in [Profile::Auto,Profile::Quality,Profile::Balanced,Profile::Performance]{
            let mut c=BudgetController::new(p);let tier=c.tier() as u32;
            assert!(!c.sample(0,tier,[4.,3.]));
            assert!(!c.sample(1,tier+1,[4.,3.]));
            assert!(c.sample(2,tier,[4.,3.]));
            for _ in 0..7{assert_eq!(c.admit(Duration::ZERO,HALF),Admission::EstimatedOverload);}
            assert_eq!(c.admit(Duration::from_millis(5),HALF),Admission::EstimatedOverload);
            assert_eq!(c.admit(Duration::from_millis(6),HALF),Admission::Deadline);
        }
    }
    #[test] fn peak_recovers_over_multiple_pairs(){
        let mut c=BudgetController::new(Profile::Balanced);
        assert!(c.sample(1,1,[6.,2.]));
        assert!(c.sample(5,1,[1.,1.]));
        assert_eq!(c.admit(Duration::ZERO,HALF),Admission::EstimatedOverload);
        assert!(c.sample(9,1,[1.,1.]));
        assert_eq!(c.admit(Duration::ZERO,HALF),Admission::Allow);
    }
    #[test] fn no_probe_can_override_a_deadline(){
        let mut c=BudgetController::new(Profile::Auto);
        window(&mut c,60,40,Some(10.0));window(&mut c,60,40,Some(10.0));
        for _ in 0..16{assert_eq!(c.admit(Duration::from_millis(6),HALF),Admission::Deadline);}
    }
    #[test] fn sustained_pressure_switches_once_and_retries_do_not_drive_recovery(){
        let mut c=BudgetController::new(Profile::Auto);
        c.change(Tier::Quality);
        for _ in 0..2{c.outcome(Tier::Quality,false);}
        c.outcome(Tier::Quality,true);
        for _ in 0..2{c.outcome(Tier::Quality,false);}
        assert_eq!(c.tier(),Tier::Quality);
        c.outcome(Tier::Quality,false);
        assert_eq!(c.tier(),Tier::Balanced);
        for _ in 0..10{c.outcome(Tier::Balanced,false);}
        assert!(!window(&mut c,12,11,None));
        assert_eq!(c.tier(),Tier::Balanced);
        c.outcome(Tier::Quality,false);
        assert_eq!(c.tier(),Tier::Balanced);
        c.gap();
        for _ in 0..3{c.outcome(Tier::Balanced,false);}
        assert_eq!(c.tier(),Tier::Performance);
        for _ in 0..4{assert!(!window(&mut c,60,0,None));}
    }
    #[test] fn fresh_pair_ids_are_consumed_once_and_tier_history_is_isolated(){
        let mut c=BudgetController::new(Profile::Auto);
        assert!(c.sample(10,1,[6.,3.]));
        assert!(!c.sample(10,1,[0.1,0.1]));
        assert!(!c.sample(9,1,[1.,1.]));
        assert!(c.observe(HALF,60,0,false));
        assert_eq!(c.estimate(),0.);
        assert!(c.sample(11,2,[1.,1.]));
        assert!(!c.sample(12,1,[9.,9.]));
        assert_eq!(c.estimate(),2.);
        c.change(Tier::Balanced);
        assert_eq!(c.estimate(),9.);
        assert!(!c.fresh());
        c.reset_timing();
        assert!(!c.sample(12,1,[4.,4.]));
        c.new_engine();
        assert!(c.sample(1,1,[0.5,0.5]));
    }
    #[test] fn brief_pressure_and_gaps_do_not_force_a_switch(){
        for p in [Profile::Auto,Profile::Quality,Profile::Balanced,Profile::Performance]{
            let mut c=BudgetController::new(p);
            for _ in 0..6{
                c.outcome(p.initial(),false);c.outcome(p.initial(),false);
                if p==Profile::Auto{c.gap();}
            }
            assert_eq!(c.tier(),p.initial());
        }
    }
    #[test] fn inactive_expensive_tier_survives_recovery_check_but_can_expire(){
        let mut c=BudgetController::new(Profile::Auto);
        assert!(c.sample(1,1,[4.,4.]));
        assert!(c.finish_window(HALF));
        for id in 2..=6{
            for _ in 0..10{c.outcome(Tier::Performance,true);}
            assert!(c.sample(id,2,[0.5,0.5]));
            assert_eq!(c.finish_window(HALF),id==6);
        }
        assert_eq!(c.tier(),Tier::Balanced);
        assert_eq!(c.estimate(),0.);
    }
    #[test] fn old_tier_outcomes_cannot_contaminate_window(){
        let mut c=BudgetController::new(Profile::Auto);
        for _ in 0..3{c.outcome(Tier::Balanced,false);}
        assert!(!c.finish_window(HALF));
        for _ in 0..20{c.outcome(Tier::Balanced,false);}
        assert_eq!(c.window.slots,0);
        assert!(!c.finish_window(HALF));
        assert_eq!(c.switches,1);
    }
}
