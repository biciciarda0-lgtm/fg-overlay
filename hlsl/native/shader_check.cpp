#include "shaders.h"
#include <cstdio>
int main(){
    const char* entries[]={"Census","Match","Median","Warp"};
    for(auto entry:entries){
        Microsoft::WRL::ComPtr<ID3DBlob> code;
        std::string error;
        if(FAILED(compile_flow(entry,code,error))){std::fprintf(stderr,"%s: %s\n",entry,error.c_str());return 1;}
        std::printf("%s: %zu bytes\n",entry,code->GetBufferSize());
    }
    return 0;
}
