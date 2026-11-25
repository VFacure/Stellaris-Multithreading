#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "inject.hpp"
#include "build_adapter.hpp"
#include "build_guard.hpp"
#include "smt_api.hpp"
#include <cstdio>
#include <cstdlib>
#include <cwchar>

int wmain(int argc,wchar_t** argv) {
    if(argc!=4 && argc!=5) {
        std::fprintf(stderr,"usage: smt_inject PID ABSOLUTE_DLL_PATH FEATURES [ECONOMIC_MAX_CHUNK]\nFeature bits: 1=byte comparator, 2=string equality, 4=experimental economic batching, 8=experimental task-context lookup, 16=task timing only, 32=experimental modifier scratch-cache hits, 64=experimental resource scaling; 0=validate only. Chunk 0 preserves native size; 1..1024 caps it. Each supported game build offers only the features qualified for it. Does not launch the game.\n");
        return 2;
    }
    wchar_t* end=nullptr;
    DWORD pid=std::wcstoul(argv[1],&end,10);
    if(!pid || *end)return 2;
    smt::StartConfig config;
    config.features=std::wcstoul(argv[3],&end,10);
    if(*end || (config.features & ~smt::all_features))return 2;
    if(argc==5) {
        config.economic_maximum_chunk=std::wcstoul(argv[4],&end,10);
        if(*end || config.economic_maximum_chunk>1024 || !(config.features&smt::economic_batch))return 2;
    }
    HANDLE target=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,pid);
    if(!target){std::fprintf(stderr,"Cannot open target: %lu\n",GetLastError());return 3;}
    wchar_t path[32768];DWORD size=32768;
    char hash[65];
    const smt::BuildAdapter* build=QueryFullProcessImageNameW(target,0,path,&size) && smt::sha256_file(path,hash)?
                                   smt::find_build(hash):nullptr;
    if(!build){CloseHandle(target);std::fprintf(stderr,"Unsupported executable; no DLL loaded.\n");return 4;}
    if(const auto missing=smt::unavailable_features(*build,config.features)) {
        CloseHandle(target);
        std::fprintf(stderr,"Feature bits %lu are not qualified for %s (%s); available: %lu. No DLL loaded.\n",
                     static_cast<unsigned long>(missing),build->game_label,build->id,static_cast<unsigned long>(build->features));
        return 8;
    }
    // Holding the original process handle prevents PID reuse during injection.
    if(WaitForSingleObject(target,0)!=WAIT_TIMEOUT){CloseHandle(target);return 5;}
    wchar_t absolute[32768];
    DWORD n=GetFullPathNameW(argv[2],32768,absolute,nullptr);
    if(!n || n>=32768){CloseHandle(target);return 6;}
    auto result=smt::inject(pid,absolute,"SMT_Initialize",&config,sizeof(config));
    CloseHandle(target);
    std::printf("{\"completed\":%s,\"loader_error\":%lu,\"initialization_status\":%lu,\"pending_thread\":%lu,\"module_base\":%llu}\n",
                result.completed?"true":"false",result.loader_error,result.initialization_status,result.pending_thread,
                static_cast<unsigned long long>(result.module_base));
    if(result.pending_thread)std::fprintf(stderr,"Remote operation is still pending or its state is uncertain. Do not retry or free its arguments.\n");
    return result.completed && result.initialization_status==smt::ok?0:7;
}
