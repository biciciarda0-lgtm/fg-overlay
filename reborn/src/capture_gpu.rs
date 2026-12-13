//! Thin owner of the capture-side D3D11 staging ring.
use std::{ffi::c_void,sync::Arc,time::{Duration,Instant}};
use windows::core::Interface;
use windows_capture::frame::Frame;
type Create=unsafe extern "C" fn()->*mut c_void;
type Destroy=unsafe extern "C" fn(*mut c_void);
type Read=unsafe extern "C" fn(*mut c_void,*mut c_void,*mut c_void,u32,u32,u64,*mut u8,usize,*mut u64,*mut *mut c_void,*mut f64)->i32;
// The native object is a shared_ptr to an immutable, published GPU texture.
// Dropping the reference does not call the D3D immediate context.
pub struct GpuFrame { handle: usize, release: Destroy, _library: Arc<libloading::Library> }
impl GpuFrame { pub fn raw(&self)->*mut c_void { self.handle as *mut c_void } }
impl Drop for GpuFrame { fn drop(&mut self) { unsafe{(self.release)(self.raw())}; } }
pub struct Reader {
    // Only used by the capture handler; the native object owns COM references.
    handle: usize,
    read_fn: Read, destroy: Destroy, reset_fn: Destroy,
    origin: Instant, scratch: Vec<u8>, release: Destroy, _library: Arc<libloading::Library>,
}
impl Reader {
    pub fn new()->Result<Self,String>{
        let exe=std::env::current_exe().map_err(|e|e.to_string())?;
        let dll=exe.parent().ok_or("Missing EXE directory")?.join("larpfg_rife.dll");
        let library=Arc::new(unsafe{libloading::Library::new(dll)}.map_err(|e|e.to_string())?);
        unsafe{
            let create=*library.get::<Create>(b"lf_capture_create\0").map_err(|e|e.to_string())?;
            let destroy=*library.get::<Destroy>(b"lf_capture_destroy\0").map_err(|e|e.to_string())?;
            let reset_fn=*library.get::<Destroy>(b"lf_capture_reset\0").map_err(|e|e.to_string())?;
            let read_fn=*library.get::<Read>(b"lf_capture_read\0").map_err(|e|e.to_string())?;
            let release=*library.get::<Destroy>(b"lf_gpu_frame_release\0").map_err(|e|e.to_string())?;
            let handle=create() as usize;
            if handle==0{return Err("Capture ring allocation failed".into());}
            Ok(Self{handle,read_fn,destroy,reset_fn,origin:Instant::now(),scratch:Vec::new(),release,_library:library})
        }
    }
    pub fn reset(&mut self){unsafe{(self.reset_fn)(self.handle as *mut c_void)}}
    pub fn read(&mut self,frame:&Frame<'_>,size:[usize;2],arrival:Instant)->Result<Option<(Vec<u8>,Instant,Option<Arc<GpuFrame>>,f64)>,String>{
        let [w,h]=size;
        let bytes=w*h*4;
        self.scratch.resize(bytes,0);
        let token=arrival.saturating_duration_since(self.origin).as_nanos() as u64;
        let mut captured=0;
        let mut gpu=std::ptr::null_mut();
        let mut gpu_ms=-1.0;
        let result=unsafe{(self.read_fn)(self.handle as *mut c_void,frame.as_raw_texture().as_raw(),frame.device_context().as_raw(),w as u32,h as u32,token,self.scratch.as_mut_ptr(),bytes,&mut captured,&mut gpu,&mut gpu_ms)};
        let frame=if gpu.is_null(){None}else{Some(Arc::new(GpuFrame{handle:gpu as usize,release:self.release,_library:self._library.clone()}))};
        match result {
            0=>Ok(None),
            1=>Ok(Some((std::mem::take(&mut self.scratch),self.origin+Duration::from_nanos(captured),frame,gpu_ms))),
            e=>Err(format!("D3D11 capture readback status {e}"))
        }
    }
}
impl Drop for Reader{fn drop(&mut self){unsafe{(self.destroy)(self.handle as *mut c_void)}}}
