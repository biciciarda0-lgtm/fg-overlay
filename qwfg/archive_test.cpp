// SPDX-License-Identifier: MIT
#include "session_zip.h"
#include <iostream>
using namespace qw::archive;

void fixture(const fs::path& root,bool trace){
    auto dir=reserve(root);
    for(auto name:members){
        std::ofstream out(dir/name,std::ios::binary);
        out<<"test,"<<name<<"\r\n";
        if(!trace)break;
    }
    pack(dir,trace);
    auto zip=dir;zip+=".zip";
    check(!fs::exists(dir)&&fs::is_regular_file(zip));
}
int main(int argc,char** argv){
    check(crc32("123456789")==0xcbf43926u);
    auto root=argc==2?fs::path(argv[1]):reserve(fs::temp_directory_path());
    fixture(root,true);fixture(root,false);
    if(argc==2)return 0;
    auto dir=reserve(root);
    auto path=dir/members[0];
    std::ofstream(path)<<"keep";
    auto reject=[&](bool trace){
        bool failed=false;
        try{pack(dir,trace);}catch(const std::exception&){failed=true;}
        check(failed&&fs::exists(path)&&!fs::exists(dir/"session.partial"));
    };
    reject(true); // missing trace files
    auto zip=dir;zip+=".zip";
    std::ofstream(zip)<<"prior";
    reject(false); // another session owns the name
    check(read(zip,8)=="prior"&&read(path,8)=="keep");
    Store store;store.add(dir,members[0]);store.close();
    bool bad=false;
    try{store.verify(zip);}catch(const std::exception&){bad=true;}
    check(bad);
    fs::resize_file(path,maxPayload+1);
    reject(false);
    check(fs::file_size(path)==maxPayload+1);
    // Exclusive temporary file must never overwrite or delete an existing one.
    auto collision=reserve(root);
    std::ofstream(collision/members[0])<<"raw";
    std::ofstream(collision/"session.partial")<<"existing";
    bool rejected=false;
    try{pack(collision,false);}catch(const std::exception&){rejected=true;}
    check(rejected&&read(collision/"session.partial",16)=="existing"&&read(collision/members[0],16)=="raw");
    rejected=false;
    try{(void)newOutput(collision,members[0]);}catch(const std::exception&){rejected=true;}
    check(rejected);
    // A committed archive is reported as such even when an extra file prevents cleanup.
    auto extra=reserve(root);std::ofstream(extra/members[0])<<"raw";
    std::ofstream(extra/"unrelated.txt")<<"keep";
    check(!pack(extra,false)&&read(extra/"unrelated.txt",16)=="keep");
    auto extraZip=extra;extraZip+=".zip";
    check(fs::is_regular_file(extraZip)&&!fs::exists(extra/members[0]));
    // A linked member is not a valid session log. Never follow or archive it.
    auto outside=root/"unrelated.txt";std::ofstream(outside)<<"private fixture";
    auto hard=reserve(root);std::error_code ec;
    fs::create_hard_link(outside,hard/members[0],ec);
    if(!ec){
        rejected=false;try{pack(hard,false);}catch(const std::exception&){rejected=true;}
        check(rejected&&fs::exists(hard/members[0]));
        fs::remove(hard/members[0]);
        check(read(outside,64)=="private fixture");
    }else std::cout<<"Hard-link test skipped: unsupported by fixture filesystem\n";
    auto linked=reserve(root);ec.clear();
    fs::create_symlink(outside,linked/members[0],ec);
    if(!ec){
        rejected=false;try{pack(linked,false);}catch(const std::exception&){rejected=true;}
        check(rejected&&fs::is_symlink(fs::symlink_status(linked/members[0]))&&read(outside,64)=="private fixture");
    }else std::cout<<"File-link test skipped: creation not permitted\n";
    auto redirected=root/"redirect";
    ec.clear();fs::create_directory_symlink(extra,redirected,ec);
    if(!ec){
        rejected=false;try{(void)reserve(redirected);}catch(const std::exception&){rejected=true;}
        check(rejected);
    }else std::cout<<"Directory-link test skipped: creation not permitted\n";
    fs::remove_all(root); // private fixture created above
    std::cout<<"STORE: CRC, isolation, collisions, corruption, link rejection and retained-file handling passed\n";
}
