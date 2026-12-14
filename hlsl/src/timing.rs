//! Bounded, CPU-side statistics from successful Present calls, not scanout
//! or input-to-photon measurements. No allocations on the capture thread.
use std::collections::VecDeque;
pub struct Samples {values:VecDeque<f64>}
impl Default for Samples {
    fn default()->Self{Self{values:VecDeque::with_capacity(240)}}
}
impl Samples{
    pub fn push(&mut self,v:f64){
        if !v.is_finite()||v<0.0{return;}
        if self.values.len()==240{self.values.pop_front();}
        self.values.push_back(v);
    }
    pub fn reset(&mut self){self.values.clear();}
    pub fn percentiles(&self)->[f64;3]{
        if self.values.is_empty(){return [-1.0;3];}
        let mut data:Vec<_>=self.values.iter().copied().collect();data.sort_by(f64::total_cmp);
        let point=|p:f64|data[((p*data.len() as f64).ceil() as usize).saturating_sub(1).min(data.len()-1)];
        [point(0.50),point(0.95),point(0.99)]
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]fn bounded_percentiles(){
        let mut s=Samples::default();assert_eq!(s.percentiles(),[-1.0;3]);
        for i in 1..=100{s.push(i as f64);}
        assert_eq!(s.percentiles(),[50.,95.,99.]);
        s.push(f64::NAN);s.push(-1.);
        for i in 101..=300{s.push(i as f64);}
        assert_eq!(s.values.len(),240);
        assert_eq!(s.percentiles(),[180.,288.,298.]);
        s.reset();assert_eq!(s.percentiles(),[-1.;3]);
    }
}
