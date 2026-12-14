#include "shaders.h"
#include <cstdio>
#include <fstream>
int main(int argc,char** argv){
    std::ofstream out;
    if(argc>1){out.open(argv[1],std::ios::trunc);if(!out)return 2;out<<"#pragma once\n";}
    const char* entries[]={"Census","GlobalPredict","Match","Median","SceneGate","Warp","GlobalResolve","Detail","HudAge"};
    for(auto entry:entries){
        Microsoft::WRL::ComPtr<ID3DBlob> code;
        std::string error;
        if(FAILED(compile_flow(entry,code,error))){std::fprintf(stderr,"%s: %s\n",entry,error.c_str());return 1;}
        std::printf("%s: %zu bytes\n",entry,code->GetBufferSize());
        if(out.is_open()){
            out<<"static const unsigned char shader_"<<entry<<"[]={";
            auto* bytes=static_cast<const unsigned char*>(code->GetBufferPointer());
            for(size_t i=0;i<code->GetBufferSize();++i){if(i%32==0)out<<"\n";out<<unsigned(bytes[i])<<",";}
            out<<"\n};\n";
        }
    }
    if(out.is_open()&&!out)return 3;
    return 0;
}
