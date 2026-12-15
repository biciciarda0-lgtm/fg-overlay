// SPDX-License-Identifier: MIT
#pragma once
#include <array>
#include <random>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace qw::archive {
namespace fs=std::filesystem;
inline constexpr char const* members[]={"qwfg.log","qwfg-phase.csv","qwfg-trace.csv","qwfg-content.csv"};
inline constexpr size_t maxPayload=32u*1024*1024;
inline void check(bool ok){if(!ok)throw std::runtime_error("Session archive verification failed");}
// Treat the selected log root and each session directory as ordinary
// directories, not symlinks/junctions. This is local safety, not an
// isolation boundary against a process with the same account's access.
inline void directory(const fs::path& path){
    check(fs::is_directory(fs::symlink_status(path)));
#ifdef _WIN32
    DWORD attrs=GetFileAttributesW(path.c_str());
    check(attrs!=INVALID_FILE_ATTRIBUTES&&!(attrs&FILE_ATTRIBUTE_REPARSE_POINT));
#endif
}
// Refuse a pre-existing output rather than silently truncate it. Stream
// opening follows this check; it is not race-proof against a same-user
// attacker able to replace paths in an active session folder.
inline fs::path newOutput(const fs::path& dir,const char* name){
    directory(dir.parent_path());
    directory(dir);
    auto path=dir/name;
    check(!fs::exists(fs::symlink_status(path)));
    return path;
}
inline fs::path reserve(const fs::path& root){
    fs::create_directories(root);
    directory(root);
    // Opaque local reservation, without wall-clock or process identifiers.
    std::random_device rng;
    auto prefix="QWFG-"+std::to_string(rng())+"-"+std::to_string(rng())+"-";
    for(unsigned i=0;i<1024;++i){
        auto dir=root/(prefix+std::to_string(i));
        auto zip=dir;zip+=".zip";
        if(!fs::exists(fs::symlink_status(zip))&&fs::create_directory(dir)){
            directory(dir);
            return dir;
        }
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
// Open the exact file without following its final component, then verify
// the opened handle rather than trusting a path-based size/type check.
#ifdef _WIN32
struct File {
    HANDLE handle;
    explicit File(HANDLE h):handle(h){}
    ~File(){if(handle!=INVALID_HANDLE_VALUE)CloseHandle(handle);}
    File(const File&)=delete;
    File& operator=(const File&)=delete;
};
#else
struct File {
    int handle;
    explicit File(int h):handle(h){}
    ~File(){if(handle>=0)::close(handle);}
    File(const File&)=delete;
    File& operator=(const File&)=delete;
};
#endif
inline std::string read(const fs::path& path,size_t limit){
    directory(path.parent_path());
#ifdef _WIN32
    File file(CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,
        OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_SEQUENTIAL_SCAN,nullptr));
    check(file.handle!=INVALID_HANDLE_VALUE);
    BY_HANDLE_FILE_INFORMATION info{};
    check(GetFileType(file.handle)==FILE_TYPE_DISK&&
        GetFileInformationByHandle(file.handle,&info)&&
        !(info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))&&
        info.nNumberOfLinks==1);
    uint64_t size=(uint64_t(info.nFileSizeHigh)<<32)|info.nFileSizeLow;
    check(size>0&&size<=limit);
    std::string bytes(size_t(size),'\0');
    DWORD count=0;
    check(ReadFile(file.handle,bytes.data(),DWORD(size),&count,nullptr)&&count==size);
    char extra=0;
    check(ReadFile(file.handle,&extra,1,&count,nullptr)&&count==0);
#else
    File file(::open(path.c_str(),O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC));
    check(file.handle>=0);
    struct stat st{};
    check(::fstat(file.handle,&st)==0&&S_ISREG(st.st_mode)&&st.st_nlink==1&&
        st.st_size>0&&uint64_t(st.st_size)<=limit);
    std::string bytes(size_t(st.st_size),'\0');
    size_t offset=0;
    while(offset<bytes.size()){
        auto count=::read(file.handle,bytes.data()+offset,bytes.size()-offset);
        if(count<0&&errno==EINTR)continue;
        check(count>0);
        offset+=size_t(count);
    }
    char extra=0;ssize_t count;
    do{count=::read(file.handle,&extra,1);}while(count<0&&errno==EINTR);
    check(count==0);
#endif
    return bytes;
}
// Exclusively create a temporary file. On a name collision never truncate
// or remove someone else's file. Persist the contents before verification.
inline void writeExclusive(const fs::path& path,std::string_view bytes,bool& created){
    directory(path.parent_path());
#ifdef _WIN32
    File file(CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL,nullptr));
    check(file.handle!=INVALID_HANDLE_VALUE);
    created=true;
    DWORD count=0;
    check(WriteFile(file.handle,bytes.data(),DWORD(bytes.size()),&count,nullptr)&&count==bytes.size());
    check(FlushFileBuffers(file.handle)!=0);
#else
    File file(::open(path.c_str(),O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600));
    check(file.handle>=0);
    created=true;
    size_t offset=0;
    while(offset<bytes.size()){
        auto count=::write(file.handle,bytes.data()+offset,bytes.size()-offset);
        if(count<0&&errno==EINTR)continue;
        check(count>0);
        offset+=size_t(count);
    }
    check(::fsync(file.handle)==0);
#endif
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
// Returns whether the raw files were completely removed. A committed
// archive stays valid if post-commit cleanup fails.
inline bool pack(const fs::path& dir,bool trace){
    directory(dir.parent_path());
    directory(dir);
    Store zip;
    for(auto name:members){
        zip.add(dir,name);
        if(!trace)break;
    }
    zip.close();
    auto tmp=dir/"session.partial";
    auto final=dir;final+=".zip";
    bool created=false;
    try{
        writeExclusive(tmp,zip.bytes,created);
        zip.verify(tmp);
        // Same volume, no overwrite, even if another process won the name.
#ifdef _WIN32
        check(MoveFileExW(tmp.c_str(),final.c_str(),MOVEFILE_WRITE_THROUGH)!=0);
#else
        fs::create_hard_link(tmp,final);
        std::error_code ignored;
        fs::remove(tmp,ignored);
#endif
    }catch(...){
        std::error_code ignored;
        if(created)fs::remove(tmp,ignored);
        throw;
    }
    // Never erase a changed source or unknown extra file. After commit,
    // cleanup errors are not archive corruption. This does not promise
    // protection from malicious concurrent replacement of session paths.
    bool complete=true;
    try{
        directory(dir.parent_path());directory(dir);
        for(auto& e:zip.entries){
            try{
                const auto data=read(dir/e.name,e.size);
                const auto expected=std::string_view(zip.bytes).substr(e.offset+30+e.name.size(),e.size);
                if(data!=expected){complete=false;continue;}
                std::error_code ec;
                if(!fs::remove(dir/e.name,ec)||ec)complete=false;
            }catch(const std::exception&){complete=false;}
        }
        std::error_code ec;
        if(!fs::remove(dir,ec)||ec)complete=false;
    }catch(const std::exception&){complete=false;}
    return complete;
}
}
