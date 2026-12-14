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
pub enum Admission {Allow, Deadline, EstimatedOverload}
pub struct BudgetController {
    profile:Profile,tier:Tier,good_windows:u8,estimate:Option<f64>,stale:u8,denied:u8
}
impl BudgetController {
    pub fn new(profile:Profile)->Self {Self{profile,tier:profile.initial(),good_windows:0,estimate:None,stale:0,denied:0}}
    pub fn sample(&mut self,ids:[u64;2],tier:u32,ms:[f64;2])->bool {
        if ids[0]==0||ids[0]!=ids[1]||tier!=self.tier as u32||
            !ms.iter().all(|v|v.is_finite()&&*v>=0.0){return false;}
        // React immediately to spikes. One cheap sample cannot erase a peak.
        let total=ms[0]+ms[1];
        self.estimate=Some(total.max(self.estimate.unwrap_or(0.0)*0.75));true
    }
    pub fn tier(&self)->Tier {self.tier}
    pub fn reset_timing(&mut self){self.good_windows=0;self.estimate=None;self.stale=0;self.denied=0;}
    pub fn guard(half:Duration)->Duration {(half/3).min(Duration::from_millis(2))}
    pub fn available_ms(half:Duration)->f64 {
        half.saturating_sub(Self::guard(half)).as_secs_f64()*1000.0
    }
    /// At most once per diagnostic window, using only a fresh paired timestamp
    /// sample. Hysteresis upgrades slowly and protects against missing samples.
    pub fn observe(&mut self,half:Duration,accepted:u64,missed:u64,fresh_gpu_ms:Option<f64>)->bool {
        let fresh=fresh_gpu_ms.filter(|v|v.is_finite()&&*v>=0.0);
        if let Some(ms)=fresh {
            self.estimate=Some(ms);self.stale=0;
        } else {
            self.stale=self.stale.saturating_add(1);
            if self.stale>=2{self.estimate=None;}
        }
        if self.profile!=Profile::Auto{return false;}
        let budget=Self::available_ms(half);
        let pressure=accepted>=6&&missed.saturating_mul(5)>accepted;
        let loaded=pressure||fresh.is_some_and(|v|v>budget*0.90);
        let good=accepted>=6&&missed.saturating_mul(20)<=accepted&&fresh.is_some_and(|v|v<budget*0.50);
        let old=self.tier;
        if loaded {
            self.tier=self.tier.lower();self.good_windows=0;
        } else if good {
            self.good_windows=self.good_windows.saturating_add(1);
            if self.good_windows>=3 {self.tier=self.tier.higher();self.good_windows=0;}
        } else {self.good_windows=0;}
        if self.tier!=old {self.reset_timing();true} else {false}
    }
    /// A missed midpoint must not enqueue unnecessary compute. In every profile
    /// a stale/over-budget estimate is allowed one bounded probe every eight
    /// eligible attempts, so transient load cannot disable FG indefinitely.
    pub fn admit(&mut self,age:Duration,half:Duration)->Admission {
        let remaining=Self::available_ms(half)-age.as_secs_f64()*1000.0;
        if remaining<=0.75{return Admission::Deadline;}
        if self.estimate.is_some_and(|v|v>remaining*0.90) {
            self.denied=self.denied.saturating_add(1);
            if self.denied>=8&&remaining>=2.0 {self.denied=0;return Admission::Allow;}
            return Admission::EstimatedOverload;
        }
        self.denied=0;Admission::Allow
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    const HALF:Duration=Duration::from_millis(8);
    #[test] fn automatic_degrades_then_recovers_with_hysteresis(){
        let mut c=BudgetController::new(Profile::Auto);
        assert_eq!(c.tier(),Tier::Balanced);
        assert!(c.observe(HALF,60,16,Some(8.0)));assert_eq!(c.tier(),Tier::Performance);
        for _ in 0..2{assert!(!c.observe(HALF,60,0,Some(1.0)));}
        assert!(c.observe(HALF,60,0,Some(1.0)));assert_eq!(c.tier(),Tier::Balanced);
        for _ in 0..2{assert!(!c.observe(HALF,60,0,Some(2.0)));}
        assert!(c.observe(HALF,60,0,Some(2.0)));assert_eq!(c.tier(),Tier::Quality);
    }
    #[test] fn manual_profiles_stay_fixed_and_reject_expired_slots(){
        for p in [Profile::Quality,Profile::Balanced,Profile::Performance]{
            let mut c=BudgetController::new(p);let before=c.tier();
            assert!(!c.observe(HALF,60,30,Some(15.0)));assert_eq!(c.tier(),before);
            assert_eq!(c.admit(Duration::from_millis(1),HALF),Admission::EstimatedOverload);
            assert!(!c.observe(HALF,60,0,Some(1.0)));
            assert_eq!(c.admit(Duration::from_millis(1),HALF),Admission::Allow);
            assert_eq!(c.admit(Duration::from_millis(6),HALF),Admission::Deadline);
        }
    }
    #[test] fn overload_probes_and_stale_sample_recovery(){
        let mut c=BudgetController::new(Profile::Auto);
        c.observe(HALF,60,40,Some(10.0)); // reduce to Performance
        c.observe(HALF,60,40,Some(10.0));
        for _ in 0..7{assert_eq!(c.admit(Duration::ZERO,HALF),Admission::EstimatedOverload);}
        assert_eq!(c.admit(Duration::ZERO,HALF),Admission::Allow);
        assert_eq!(c.admit(Duration::ZERO,HALF),Admission::EstimatedOverload);
        c.observe(HALF,0,0,None);c.observe(HALF,0,0,None);
        assert_eq!(c.admit(Duration::ZERO,HALF),Admission::Allow);
    }
    #[test] fn missing_or_invalid_gpu_timing_never_promotes(){
        let mut c=BudgetController::new(Profile::Auto);
        for v in [None,Some(f64::NAN),Some(-1.0),None] {assert!(!c.observe(HALF,60,0,v));}
        assert_eq!(c.tier(),Tier::Balanced);
    }
    #[test] fn paired_samples_gate_all_profiles_before_next_log(){
        for p in [Profile::Auto,Profile::Quality,Profile::Balanced,Profile::Performance]{
            let mut c=BudgetController::new(p);let tier=c.tier() as u32;
            assert!(!c.sample([1,2],tier,[4.,3.]));
            assert!(!c.sample([2,2],tier+1,[4.,3.]));
            assert!(c.sample([2,2],tier,[4.,3.]));
            for _ in 0..7{assert_eq!(c.admit(Duration::ZERO,HALF),Admission::EstimatedOverload);}
            assert_eq!(c.admit(Duration::from_millis(5),HALF),Admission::EstimatedOverload);
            assert_eq!(c.admit(Duration::from_millis(6),HALF),Admission::Deadline);
        }
    }
    #[test] fn peak_recovers_over_multiple_pairs(){
        let mut c=BudgetController::new(Profile::Balanced);
        assert!(c.sample([1,1],1,[6.,2.]));
        assert!(c.sample([5,5],1,[1.,1.]));
        assert_eq!(c.admit(Duration::ZERO,HALF),Admission::EstimatedOverload);
        assert!(c.sample([9,9],1,[1.,1.]));
        assert_eq!(c.admit(Duration::ZERO,HALF),Admission::Allow);
    }
    #[test] fn no_probe_can_override_a_deadline(){
        let mut c=BudgetController::new(Profile::Auto);
        c.observe(HALF,60,40,Some(10.0));c.observe(HALF,60,40,Some(10.0));
        for _ in 0..16{assert_eq!(c.admit(Duration::from_millis(6),HALF),Admission::Deadline);}
    }
}
