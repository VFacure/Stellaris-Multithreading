#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "inject.hpp"
#include "build_adapter.hpp"
#include "build_guard.hpp"
#include "smt_api.hpp"
#include "parallel_guard.hpp"
#include <tlhelp32.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cwchar>
#include <cwctype>

// The target's own is_multiplayer answer, read without running code in it: the guard routine's bytes must match the
// reviewed hash, then the pointer global and the flag byte are read. Any failure is `unknown`.
static smt::MultiplayerState remote_multiplayer(HANDLE target,DWORD pid,const smt::BuildAdapter& build) {
    const auto& guard=build.multiplayer;
    if(!guard.routine.size || guard.routine.size>256) return smt::MultiplayerState::unknown;
    HANDLE snap=CreateToolhelp32Snapshot(TH32CS_SNAPMODULE,pid);
    if(snap==INVALID_HANDLE_VALUE) return smt::MultiplayerState::unknown;
    MODULEENTRY32W row{}; row.dwSize=sizeof(row);
    const bool found=Module32FirstW(snap,&row);  // The first module is the executable image.
    CloseHandle(snap);
    if(!found || row.modBaseSize<guard.global_rva+8) return smt::MultiplayerState::unknown;
    auto* base=row.modBaseAddr;
    unsigned char code[256]; char hash[65]; SIZE_T got=0;
    if(!ReadProcessMemory(target,base+guard.routine.rva,code,guard.routine.size,&got) || got!=guard.routine.size ||
       !smt::sha256_memory(code,guard.routine.size,hash) || std::strcmp(hash,guard.routine.sha256)!=0)
        return smt::MultiplayerState::unknown;
    std::uintptr_t object=0;
    if(!ReadProcessMemory(target,base+guard.global_rva,&object,sizeof(object),&got) || got!=sizeof(object))
        return smt::MultiplayerState::unknown;
    if(!object) return smt::MultiplayerState::single_player;
    unsigned char flag=0;
    if(!ReadProcessMemory(target,reinterpret_cast<void*>(object+guard.flag_offset),&flag,1,&got) || got!=1)
        return smt::MultiplayerState::unknown;
    return flag?smt::MultiplayerState::multiplayer:smt::MultiplayerState::single_player;
}

int wmain(int argc,wchar_t** argv) {
    if(argc!=4 && argc!=5) {
        std::fprintf(stderr,"usage: smt_inject PID ABSOLUTE_DLL_PATH FEATURES [ECONOMIC_MAX_CHUNK]\nFEATURES is a 64-bit mask, decimal or 0x hexadecimal. Feature bits: 1=byte comparator, 2=string equality, 4=experimental economic batching, 8=experimental task-context lookup, 16=task timing only, 32=experimental modifier scratch-cache hits, 64=experimental resource scaling; 0=validate only. Chunk 0 preserves native size; 1..1024 caps it. Each supported game build offers only the features qualified for it. Does not launch the game.\n");
        return 2;
    }
    wchar_t* end=nullptr;
    DWORD pid=std::wcstoul(argv[1],&end,10);
    if(!pid || *end)return 2;
    smt::StartConfig config;
    // Decimal, or hexadecimal with a 0x prefix. Overflow and unknown bits are refused.
    const bool hexadecimal=argv[3][0]==L'0' && (argv[3][1]==L'x' || argv[3][1]==L'X');
    if(!std::iswdigit(argv[3][0]))return 2;
    errno=0;
    config.features=std::wcstoull(argv[3],&end,hexadecimal?16:10);
    if(*end || errno==ERANGE || (config.features & ~smt::all_features))return 2;
    if(argc==5) {
        config.economic_maximum_chunk=std::wcstoul(argv[4],&end,10);
        if(*end || config.economic_maximum_chunk>1024 || !(config.features&smt::economic_batch))return 2;
    }
    HANDLE target=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|PROCESS_VM_READ|SYNCHRONIZE,FALSE,pid);
    if(!target){std::fprintf(stderr,"Cannot open target: %lu\n",GetLastError());return 3;}
    wchar_t path[32768];DWORD size=32768;
    char hash[65];
    const smt::BuildAdapter* build=QueryFullProcessImageNameW(target,0,path,&size) && smt::sha256_file(path,hash)?
                                   smt::find_build(hash):nullptr;
    if(!build){CloseHandle(target);std::fprintf(stderr,"Unsupported executable; no DLL loaded.\n");return 4;}
    if(const auto missing=smt::unavailable_features(*build,config.features)) {
        CloseHandle(target);
        std::fprintf(stderr,"Feature bits %llu are not qualified for %s (%s); available: %llu. No DLL loaded.\n",
                     static_cast<unsigned long long>(missing),build->game_label,build->id,static_cast<unsigned long long>(build->features));
        return 8;
    }
    // Single-player only. A build with the guard must read single-player; the DLL checks again inside the game.
    if(build->multiplayer.routine.size) {
        const auto state=remote_multiplayer(target,pid,*build);
        if(state==smt::MultiplayerState::multiplayer) {
            CloseHandle(target);
            std::fprintf(stderr,"REFUSED: the game is in a multiplayer session. This mod is single-player only. No DLL loaded.\n");
            return 9;
        }
        if(state!=smt::MultiplayerState::single_player) {
            CloseHandle(target);
            std::fprintf(stderr,"Cannot read the game's multiplayer flag (guard routine missing or modified). No DLL loaded.\n");
            return 9;
        }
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
