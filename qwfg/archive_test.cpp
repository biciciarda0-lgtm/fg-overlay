// SPDX-License-Identifier: MIT
#include "session_zip.h"
#include <iostream>
using namespace qw::archive;

void fixture(const fs::path& root,bool trace){
    auto dir=reserve(root);
    auto folder=dir.filename().string();
    check(folder.starts_with("QWFG-")&&folder.find('-',5)==folder.rfind('-')&&folder.rfind('-')>4);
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
    auto partial=dir/"session.partial";
    std::ofstream(partial)<<"existing";
    bool refused=false;
    try{pack(dir,false);}catch(const std::exception&){refused=true;}
    check(refused&&read(partial,8)=="existing"&&read(path,8)=="keep");
    fs::remove(partial);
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
    fs::remove_all(root); // private fixture created above
    std::cout<<"STORE: CRC, session isolation, collisions, corruption and fallback passed\n";
}
