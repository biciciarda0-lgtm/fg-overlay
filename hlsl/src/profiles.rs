//! Explicitly saved, local executable-specific game preferences. No upload,
//! no window-title or command-line persistence and no file IO in the FG loop.
use crate::budget::Profile;
use std::{collections::BTreeMap,fs,path::PathBuf};

#[derive(Clone,Copy,Debug,PartialEq,Eq)]
pub struct Saved {pub fps:u32,pub mode:u8,pub profile:Profile}
impl Saved {
    fn parse(line:&str)->Option<(String,Self)> {
        let mut parts=line.split('\t');
        let key=parts.next()?;
        if key.is_empty()||key.len()>32768||key.len()%2!=0||!key.bytes().all(|b|b.is_ascii_hexdigit()){return None;}
        let fps=parts.next()?.parse().ok()?;
        if ![24,30,45,60,72].contains(&fps){return None;}
        let mode=parts.next()?.parse().ok()?;if mode>2{return None;}
        let profile=match parts.next()?{"Auto"=>Profile::Auto,"Quality"=>Profile::Quality,"Balanced"=>Profile::Balanced,"Performance"=>Profile::Performance,_=>return None};
        if parts.next().is_some(){return None;}
        Some((key.to_ascii_lowercase(),Self{fps,mode,profile}))
    }
}
fn key(path:&str)->String {
    // Hex escapes tabs/newlines and other potential separators. Windows
    // executable paths are case-insensitive for ordinary game installations.
    path.to_lowercase().as_bytes().iter().map(|b|format!("{b:02x}")).collect()
}
#[cfg(windows)]
pub fn executable_key(pid:u32)->Option<String>{
    // Query only metadata with least privilege, never process memory.
    #[link(name="kernel32")]
    extern "system" {
        fn OpenProcess(access:u32,inherit:i32,pid:u32)->*mut std::ffi::c_void;
        fn QueryFullProcessImageNameW(process:*mut std::ffi::c_void,flags:u32,buffer:*mut u16,size:*mut u32)->i32;
        fn CloseHandle(handle:*mut std::ffi::c_void)->i32;
    }
    unsafe {
        let process=OpenProcess(0x1000,0,pid); // PROCESS_QUERY_LIMITED_INFORMATION
        if process.is_null(){return None;}
        let mut buffer=vec![0u16;32768];let mut size=buffer.len() as u32;
        let ok=QueryFullProcessImageNameW(process,0,buffer.as_mut_ptr(),&mut size);
        CloseHandle(process);
        if ok==0||size==0||size as usize>buffer.len(){return None;}
        Some(key(&String::from_utf16_lossy(&buffer[..size as usize])))
    }
}
#[cfg(not(windows))]
pub fn executable_key(_:u32)->Option<String>{None}

pub struct Profiles {path:Option<PathBuf>,values:BTreeMap<String,Saved>}
impl Default for Profiles {
    fn default()->Self{
        let path=std::env::var_os("LOCALAPPDATA").map(|p|PathBuf::from(p).join("LarpFG").join("profiles.tsv"));
        let values=path.as_ref().and_then(|p|{
            if fs::metadata(p).ok()?.len()>1024*1024{return None;}
            fs::read_to_string(p).ok()
        }).map(|s|parse(&s)).unwrap_or_default();
        Self{path,values}
    }
}
fn parse(s:&str)->BTreeMap<String,Saved>{s.lines().filter_map(Saved::parse).take(1024).collect()}
impl Profiles{
    pub fn get(&self,k:&str)->Option<Saved>{self.values.get(k).copied()}
    pub fn save(&mut self,k:&str,value:Saved)->Result<(),String>{
        let path=self.path.as_ref().ok_or("LOCALAPPDATA unavailable")?;
        let mut values=self.values.clone();values.insert(k.into(),value);
        if values.len()>1024{return Err("Profile limit reached".into());}
        let mut body=String::new();
        for (k,v) in &values{
            use std::fmt::Write;
            let _=writeln!(body,"{}\t{}\t{}\t{}",k,v.fps,v.mode,v.profile.name());
        }
        if body.len()>1024*1024{return Err("Profile file too large".into());}
        fs::create_dir_all(path.parent().ok_or("Profile folder missing")?).map_err(|e|e.to_string())?;
        let tmp=path.with_extension(format!("{}.tmp",std::process::id()));
        fs::write(&tmp,body).map_err(|e|e.to_string())?;
        if let Err(e)=fs::rename(&tmp,path){let _=fs::remove_file(&tmp);return Err(e.to_string());}
        self.values=values;Ok(())
    }
}
#[cfg(test)]
mod tests{
    use super::*;
    #[test]fn profile_keys_and_parse(){
        let k=key("C:\\Games\\Example.EXE");
        assert_eq!(k,key("c:\\games\\example.exe"));
        let p=parse(&format!("{k}\t72\t0\tBalanced\ninvalid\t999\t4\tX\n{k}\t-1\t0\tAuto\n"));
        assert_eq!(p.len(),1);assert_eq!(p[&k],Saved{fps:72,mode:0,profile:Profile::Balanced});
    }
    #[test]fn disk_roundtrip(){
        let folder=std::env::temp_dir().join(format!("larpfg-profile-test-{}",std::process::id()));
        let path=folder.join("profiles.tsv");let mut p=Profiles{path:Some(path.clone()),values:BTreeMap::new()};
        let k=key("game.exe");p.save(&k,Saved{fps:60,mode:0,profile:Profile::Auto}).unwrap();
        p.save(&k,Saved{fps:72,mode:0,profile:Profile::Quality}).unwrap();
        assert_eq!(parse(&fs::read_to_string(path).unwrap())[&k].fps,72);
        let _=fs::remove_dir_all(folder);
    }
}
