// SPDX-License-Identifier: MIT
#pragma once
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#endif

namespace qw::archive {
namespace fs=std::filesystem;
inline constexpr char const* members[]={"qwfg.log","qwfg-phase.csv","qwfg-trace.csv","qwfg-content.csv"};
inline constexpr size_t maxPayload=32u*1024*1024;
inline void check(bool ok){if(!ok)throw std::runtime_error("Session archive verification failed");}
inline fs::path reserve(const fs::path& root,uint64_t pid){
    fs::create_directories(root);
    auto clock=std::chrono::system_clock::now().time_since_epoch();
    auto stamp=std::chrono::duration_cast<std::chrono::microseconds>(clock).count();
    auto prefix="QWFG-"+std::to_string(stamp)+"-"+std::to_string(pid)+"-";
    for(unsigned i=0;i<1024;++i){
        auto dir=root/(prefix+std::to_string(i));
        auto zip=dir;zip+=".zip";
        if(!fs::exists(zip)&&fs::create_directory(dir))return dir;
    }
    throw std::runtime_error("Cannot reserve session folder under logs");
}

inline uint32_t crc32(std::string_view data){
    static constexpr auto table=[]{
        std::array<uint32_t,256> t{};
        for(uint32_t i=0;i<256;++i){
            uint32_t v=i;
            for(int j=0;j<8;++j)v=(v>>1)^((v&1)?0xedb88320u:0u);
            t[i]=v;
        }
        return t;
    }();
    uint32_t v=0xffffffff;
    for(unsigned char c:data)v=(v>>8)^table[(v^c)&255];
    return ~v;
}
inline std::string read(const fs::path& path,size_t limit){
    check(fs::is_regular_file(fs::symlink_status(path)));
    auto size=fs::file_size(path);
    check(size>0&&size<=limit);
    std::string bytes(size_t(size),'\0');
    std::ifstream in(path,std::ios::binary);
    check(bool(in.read(bytes.data(),std::streamsize(size))));
    check(in.peek()==std::char_traits<char>::eof()&&!in.bad());
    return bytes;
}
struct Entry {
    std::string name;
    uint32_t crc,size,offset;
};
// ZIP32 STORE, known flat ASCII names only. Build entirely after the joins.
struct Store {
    std::string bytes;
    std::vector<Entry> entries;
    size_t payload=0;
    void word(uint32_t x){bytes.push_back(char(x&255));bytes.push_back(char((x>>8)&255));}
    void dword(uint32_t x){word(x);word(x>>16);}
    void header(const Entry& e){
        word(20);word(0);word(0);word(0);word(33); // DOS 1980-01-01
        dword(e.crc);dword(e.size);dword(e.size);
        word(uint32_t(e.name.size()));word(0);
    }
    void add(const fs::path& dir,const char* name){
        auto data=read(dir/name,maxPayload-payload);
        payload+=data.size();
        Entry e{name,crc32(data),uint32_t(data.size()),uint32_t(bytes.size())};
        entries.push_back(e);
        dword(0x04034b50);header(e);bytes+=e.name;bytes+=data;
    }
    void close(){
        auto start=uint32_t(bytes.size());
        for(auto& e:entries){
            dword(0x02014b50);word(20);header(e);
            word(0);word(0);word(0);dword(0);dword(e.offset);bytes+=e.name;
        }
        auto size=uint32_t(bytes.size())-start,n=uint32_t(entries.size());
        dword(0x06054b50);word(0);word(0);word(n);word(n);dword(size);dword(start);word(0);
    }
    void verify(const fs::path& path)const{
        auto disk=read(path,maxPayload+4096);
        check(disk==bytes);
        for(auto& e:entries){
            auto segment=std::string_view(disk).substr(e.offset+30+e.name.size(),e.size);
            check(segment.size()==e.size&&crc32(segment)==e.crc);
        }
    }
};
inline void pack(const fs::path& dir,bool trace){
    Store zip;
    for(auto name:members){
        zip.add(dir,name);
        if(!trace)break;
    }
    zip.close();
    auto tmp=dir/"session.partial";
    auto final=dir;final+=".zip";
    check(!fs::exists(fs::symlink_status(tmp)));
    try{
        std::ofstream out(tmp,std::ios::binary);
        out.write(zip.bytes.data(),std::streamsize(zip.bytes.size()));
        out.close();check(out.good());
        zip.verify(tmp);
        // Same volume, no overwrite, even if another process won the name.
#ifdef _WIN32
        check(MoveFileExW(tmp.c_str(),final.c_str(),MOVEFILE_WRITE_THROUGH)!=0);
#else
        fs::create_hard_link(tmp,final);
        fs::remove(tmp);
#endif
    }catch(...){
        std::error_code ignored;
        fs::remove(tmp,ignored);
        throw;
    }
    // Only remove the files from the verified set, never recurse.
    for(auto& e:zip.entries)fs::remove(dir/e.name);
    fs::remove(dir);
}
}
