//! Host deadlines and optional WGC interval samples: no pixels, no blocking on the GPU.
use std::time::{Duration,Instant};

pub struct SourceLimiter { next: Option<Instant>, period: Duration }
impl SourceLimiter {
    pub fn new(period: Duration) -> Self { Self { next: None, period } }
    pub fn reset(&mut self) { self.next=None; }
    // Maintain an absolute phase, not "last accepted + period".
    // This avoids halving 40-Hz capture when the selected cap is 30.
    pub fn accept(&mut self, now: Instant) -> bool {
        let Some(next)=self.next else {self.next=Some(now+self.period);return true;};
        let tolerance=self.period.mul_f64(0.05);
        if now+tolerance<next {return false;}
        self.next=Some(if now>next+self.period.mul_f64(2.0) {
            now+self.period
        } else {
            let mut due=next+self.period;
            while due<=now+tolerance {due+=self.period;}
            due
        });
        true
    }
}
pub struct SourceClock { ticks:Option<i64>,last: Option<Instant>, estimate: Duration, recent: Duration, nominal: Duration }
impl SourceClock {
    pub fn new(nominal: Duration)->Self {Self{ticks:None,last:None,estimate:nominal,recent:nominal,nominal}}
    pub fn reset(&mut self){self.ticks=None;self.last=None;self.estimate=self.nominal;self.recent=self.nominal;}
    pub fn pair_allowed(&mut self,when:Instant,ticks:Option<i64>,consecutive:bool,pending:bool)->bool {
        if !consecutive{self.reset();}
        let host=self.last.map(|t|when.saturating_duration_since(t));
        // WGC TimeSpan units are 100 ns. Never compare epochs with Instant.
        let source=ticks.zip(self.ticks).map(|(n,p)|Duration::from_nanos(
            (n.saturating_sub(p).max(0) as u64).saturating_mul(100)));
        self.ticks=ticks;self.last=Some(when);
        let limit=self.estimate.mul_f64(2.5).clamp(Duration::from_millis(45),Duration::from_millis(140));
        let valid=|d:Duration|d>=Duration::from_millis(2)&&d<=limit;
        let contiguous=host.is_some_and(valid)&&source.is_none_or(valid);
        if contiguous{
            let d=source.or(host).unwrap();
            // A fast arrival tightens the current slot immediately. One slow
            // interval may only lengthen it through the smoothed estimate.
            // A burst of delayed callbacks may be closer together than their
            // WGC timestamps. Never extend a host slot past that spacing.
            self.recent=d.min(host.unwrap());
            self.estimate=(self.estimate.mul_f64(0.8)+d.mul_f64(0.2))
                .clamp(self.nominal.mul_f64(0.75),Duration::from_millis(100));
        }else{self.estimate=self.nominal;self.recent=self.nominal;}
        contiguous&&!pending
    }
    #[cfg(test)]
    fn observe(&mut self,when:Instant)->bool{self.pair_allowed(when,None,true,false)}
    pub fn window_half(&self)->Duration {(self.estimate/2).clamp(Duration::from_millis(4),Duration::from_millis(45))}
    pub fn half(&self)->Duration {self.window_half().min(self.recent/2)}
    pub fn age_limit(&self)->Duration {self.estimate.mul_f64(3.0).clamp(Duration::from_millis(60),Duration::from_millis(150))}
}
pub fn real_due(arrival:Instant,half:Duration,has_midpoint:bool)->Instant {
    if has_midpoint {arrival+half} else {arrival}
}
pub fn retry_delay(due:Instant,now:Instant)->Duration {
    due.saturating_duration_since(now).clamp(Duration::from_micros(250),Duration::from_millis(8))
}
#[derive(Debug,PartialEq,Eq)]
pub enum SlotAction {Drop, SkipMid, Mid, Real, Wait}
pub fn slot_action(now:Instant, mid:bool, real_due:Instant, mid_deadline:Instant, expire:Instant)->SlotAction {
    if now>=expire {SlotAction::Drop}
    else if mid&&now>=mid_deadline {SlotAction::SkipMid}
    else if mid {SlotAction::Mid}
    else if now>=real_due {SlotAction::Real}
    else {SlotAction::Wait}
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test] fn source_discontinuities_and_host_stalls_reseed(){
        let mut c=SourceClock::new(Duration::from_millis(16));let t=Instant::now();
        for (ms,ticks,ok) in [(0,Some(1),false),(16,Some(160001),true),(32,Some(160001),false),
            (48,Some(10),false),(64,Some(900010),false),(160,Some(1060010),false),(176,None,true)]{
            assert_eq!(c.pair_allowed(t+Duration::from_millis(ms),ticks,true,false),ok);
        }
    }
    #[test] fn irregular_wgc_cadence_limits_the_next_host_deadline(){
        let t=Instant::now();
        let mut c=SourceClock::new(Duration::from_millis(16));
        assert!(!c.pair_allowed(t,Some(0),true,false));
        assert!(c.pair_allowed(t+Duration::from_millis(28),Some(280000),true,false));
        assert!(c.half()<Duration::from_millis(14));
        let arrival=t+Duration::from_millis(39);
        assert!(c.pair_allowed(arrival,Some(360000),true,false));
        assert_eq!(real_due(arrival,c.half(),true),arrival+Duration::from_millis(4));
        assert!(c.pair_allowed(t+Duration::from_millis(42),None,true,false));
        assert_eq!(c.half(),Duration::from_micros(1500));
        assert!(!c.pair_allowed(t+Duration::from_secs(1),None,true,false));
        assert_eq!(c.half(),Duration::from_millis(8));
    }
    #[test] fn no_midpoint_does_not_delay_real_frame(){
        let t=Instant::now();let half=Duration::from_millis(8);
        assert_eq!(real_due(t,half,false),t);
        assert_eq!(real_due(t,half,true),t+half);
        assert_eq!(slot_action(t,false,real_due(t,half,false),t,t+Duration::from_millis(60)),SlotAction::Real);
    }
    #[test] fn deadline_never_shifts_and_real_survives_late_mid(){
        let t=Instant::now();let due=t+Duration::from_millis(10);
        let mid=t+Duration::from_millis(8);let expiry=t+Duration::from_millis(60);
        assert_eq!(slot_action(t,true,due,mid,expiry),SlotAction::Mid);
        assert_eq!(slot_action(mid,true,due,mid,expiry),SlotAction::SkipMid);
        assert_eq!(slot_action(mid,false,due,mid,expiry),SlotAction::Wait);
        assert_eq!(slot_action(due,false,due,mid,expiry),SlotAction::Real);
        assert_eq!(slot_action(expiry,false,due,mid,expiry),SlotAction::Drop);
    }
    #[test] fn midpoint_retry_tracks_guard_and_gap_reseeds(){
        let t=Instant::now();
        assert_eq!(retry_delay(t+Duration::from_micros(320),t),Duration::from_micros(320));
        let mut c=SourceClock::new(Duration::from_millis(16));
        assert!(!c.observe(t));
        assert!(!c.pair_allowed(t+Duration::from_millis(32),None,false,false));
        assert!(!c.pair_allowed(t+Duration::from_millis(48),None,true,true));
        assert!(c.pair_allowed(t+Duration::from_millis(64),None,true,false));
    }
    #[test] fn cap_does_not_halve_40_hz_to_30() {
        let t=Instant::now();
        let mut cap=SourceLimiter::new(Duration::from_secs_f64(1.0/30.0));
        let count=(0..400).filter(|i|cap.accept(t+Duration::from_millis(*i*25))).count();
        assert!((299..=301).contains(&count),"{count}");
    }
    #[test] fn slower_source_is_not_throttled() {
        let t=Instant::now();
        let mut cap=SourceLimiter::new(Duration::from_secs_f64(1.0/60.0));
        assert_eq!((0..120).filter(|i|cap.accept(t+Duration::from_millis(*i*22))).count(),120);
    }
    #[test] fn no_burst_after_long_gap(){
        let t=Instant::now(); let mut cap=SourceLimiter::new(Duration::from_millis(16));
        assert!(cap.accept(t));assert!(cap.accept(t+Duration::from_secs(1)));
        assert!(!cap.accept(t+Duration::from_millis(1001)));
        assert!(cap.accept(t+Duration::from_millis(1016)));
    }
    #[test] fn clock_tracks_actual_rate_and_resets_after_pause(){
        let t=Instant::now();let mut c=SourceClock::new(Duration::from_millis(16));
        assert!(!c.observe(t));
        for i in 1..=20 {assert!(c.observe(t+Duration::from_millis(i*24)));}
        assert!((11..=12).contains(&c.half().as_millis()));
        assert!(!c.observe(t+Duration::from_secs(2)));assert_eq!(c.half(),Duration::from_millis(8));
    }
}
