#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "inject.hpp"
#include "build_adapter.hpp"
#include "build_guard.hpp"
#include "release_defaults.hpp"
#include "smt_api.hpp"
#include "parallel_guard.hpp"
#include "watch_choice.hpp"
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

// One mask word: decimal, or hexadecimal with a 0x prefix, ending at `stop`. Overflow and other text are refused.
// `defaults+name+name`: the release defaults with more features added by their settings-file names (feature_names.hpp),
// as the owner's sitting adds what its diagnostic shows clean (tools/owner_sitting.ps1). Empty after `defaults` adds
// nothing. False for an unknown name, a repeated one, and an injector-only feature (the watch needs its choice).
static bool parse_added(const wchar_t* text,smt::FeatureSet& added) {
    added={};
    while(*text) {
        if(*text!=L'+') return false;
        const wchar_t* name=++text;
        while(*text && *text!=L'+') ++text;
        const smt::FeatureName* found=nullptr;
        for(const auto& feature:smt::feature_names) {
            const std::size_t length=static_cast<std::size_t>(text-name);
            if(feature.name.size()!=length) continue;
            bool same=true;
            for(std::size_t i=0;i<length && same;++i) same=name[i]==static_cast<wchar_t>(feature.name[i]);
            if(same) { found=&feature; break; }
        }
        if(!found || (added&found->bit) || (found->bit&smt::injector_only_features)) return false;
        added|=found->bit;
    }
    return true;
}

static bool parse_word(const wchar_t* text,wchar_t stop,std::uint64_t& word,const wchar_t*& after) {
    if(!std::iswdigit(text[0])) return false;
    const bool hexadecimal=text[0]==L'0' && (text[1]==L'x' || text[1]==L'X');
    wchar_t* end=nullptr;
    errno=0;
    word=std::wcstoull(text,&end,hexadecimal?16:10);
    after=end;
    return errno!=ERANGE && (*end==0 || *end==stop);
}

int wmain(int argc,wchar_t** argv) {
    if(argc<4 || argc>6) {
        std::fprintf(stderr,"usage: smt_inject PID ABSOLUTE_DLL_PATH FEATURES[,FEATURES2]|defaults[+NAME...] [ECONOMIC_MAX_CHUNK [WATCH]]\nFEATURES and FEATURES2 are the two 64-bit words of the feature mask, each decimal or 0x hexadecimal; FEATURES2 is 0 when left out. `defaults` starts the release defaults of the running build (every qualified feature but the observers, the write watch and the features that wait for the sitting's evidence; FEATURES.md); `defaults+save_split+piece_research` adds features by their stellaris_mt.ini names. First-word bits: 1=byte comparator, 2=string equality, 4=experimental economic batching, 8=experimental task-context lookup, 16=task timing only, 32=experimental modifier scratch-cache hits, 64=experimental resource scaling; 0=validate only. Second-word bits: 1=country write watch (diagnostic). Chunk 0 preserves native size; 1..1024 caps it. WATCH goes with the country write watch only: the subtrees to watch, by the build's names, joined by commas, `reads` to trap reads too, and `heap` to fence the heap and the game's own data as well, and `save` to watch each section of a save (for example research,diplomacy,save,heap). Each supported game build offers only the features qualified for it. Does not launch the game.\n");
        return 2;
    }
    wchar_t* end=nullptr;
    DWORD pid=std::wcstoul(argv[1],&end,10);
    if(!pid || *end)return 2;
    smt::StartConfig config;
    // Unknown bits of either word are refused here, before the game is opened.
    const wchar_t* after=nullptr;
    // `defaults`: the release defaults, resolved once the build is known (release_defaults.hpp).
    const bool defaults=std::wcsncmp(argv[3],L"defaults",8)==0;
    smt::FeatureSet added;
    if(defaults && !parse_added(argv[3]+8,added)) return 2;
    if(!defaults) {
        if(!parse_word(argv[3],L',',config.features,after) || (config.features & ~smt::all_features))return 2;
        if(*after==L',' && (!parse_word(after+1,0,config.features2,after) || (config.features2 & ~smt::all_features2)))return 2;
    }
    const bool watching=(config.features2&smt::bit(smt::Feature2::country_write_watch))!=0;
    if(argc>=5) {
        config.economic_maximum_chunk=std::wcstoul(argv[4],&end,10);
        if(*end || config.economic_maximum_chunk>1024 || (!defaults && config.economic_maximum_chunk && !(config.features&smt::economic_batch)))return 2;
    }
    // The watch needs its choice, and the choice needs the watch.
    if(watching!=(argc==6))return 2;
    HANDLE target=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|PROCESS_VM_READ|SYNCHRONIZE,FALSE,pid);
    if(!target){std::fprintf(stderr,"Cannot open target: %lu\n",GetLastError());return 3;}
    wchar_t path[32768];DWORD size=32768;
    char hash[65];
    const smt::BuildAdapter* build=QueryFullProcessImageNameW(target,0,path,&size) && smt::sha256_file(path,hash)?
                                   smt::find_build(hash):nullptr;
    if(!build){CloseHandle(target);std::fprintf(stderr,"Unsupported executable; no DLL loaded.\n");return 4;}
    if(defaults) {
        const auto release=smt::release_features(*build)|added;
        config.features=release.first;
        config.features2=release.second;
        if(config.economic_maximum_chunk && !(config.features&smt::economic_batch)){CloseHandle(target);return 2;}
    }
    if(const auto missing=smt::unavailable_features(*build,config.requested())) {
        CloseHandle(target);
        std::fprintf(stderr,"Feature bits %llu,%llu are not qualified for %s (%s); available: %llu,%llu. No DLL loaded.\n",
                     static_cast<unsigned long long>(missing.first),static_cast<unsigned long long>(missing.second),
                     build->game_label,build->id,static_cast<unsigned long long>(build->features),
                     static_cast<unsigned long long>(build->features2));
        return 8;
    }
    if(watching && !smt::parse_watch_choice(argv[5],build->country_write_watch,config.write_watch)) {
        CloseHandle(target);
        std::fprintf(stderr,"WATCH must name at least one of this build's subtrees:");
        for(std::size_t i=0;i<build->country_write_watch.candidate_count;++i)
            std::fprintf(stderr," %s",build->country_write_watch.candidates[i].name);
        std::fprintf(stderr,"; and may add reads. No DLL loaded.\n");
        return 2;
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
