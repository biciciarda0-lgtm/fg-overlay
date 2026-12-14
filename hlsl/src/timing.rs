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

pub struct ComputeSample{pub id:u64,pub tier:u32,pub ms:[f64;7]}
impl ComputeSample{
    pub fn totals(&self)->[f64;2]{
        if self.id==0||self.tier>2||self.ms.iter().all(|v|*v==0.)||self.ms.iter().any(|v|!v.is_finite()||*v<0.0){return [-1.;2];}
        // Include the entire timeline, even marker intervals for omitted passes.
        [self.ms[..3].iter().sum(),self.ms[3..].iter().sum()]
    }
    pub fn describe(&self)->String{
        let mut line=format!("gpu_pair={} sample_tier={}",self.id,self.tier);
        let valid=self.totals()[0]>=0.0;
        for (i,name) in ["census","global","match","median_scene","detail","hud","warp"].iter().enumerate(){
            let skipped=self.tier<=2&&((i==4&&self.tier==2)||(i==5&&self.tier!=0));
            let value=if skipped{"skipped".into()}else if !valid{"unavailable".into()}else{format!("{:.3}",self.ms[i])};
            line.push_str(&format!(" {name}_ms={value}"));
        }
        line
    }
}
#[test]
fn stage_timing_is_atomic_and_skips_are_explicit(){
    let mut s=ComputeSample{id:17,tier:2,ms:[1.,2.,3.,4.,0.,0.,5.]};
    assert_eq!(s.totals(),[6.,9.]);
    assert!(s.describe().contains("detail_ms=skipped hud_ms=skipped warp_ms=5.000"));
    s.tier=1;s.ms[1]=f64::NAN;
    assert_eq!(s.totals(),[-1.;2]);
    assert!(s.describe().contains("detail_ms=unavailable hud_ms=skipped"));
    s.tier=0;s.ms[1]=2.;
    assert!(!s.describe().contains("skipped"));
    s.ms=[0.;7];assert_eq!(s.totals(),[-1.;2]);
}
