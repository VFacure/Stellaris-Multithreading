#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "kernels.hpp"
#include "build_guard.hpp"
#include "adapters/build_adapters.generated.hpp"
#include "MinHook.h"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

#ifdef SMT_BENCH_REFERENCE
namespace smt_previous {int compare_bytes(const void*,const void*,std::size_t) noexcept;}
#endif
using Compare=int(*)(const void*,const void*,std::size_t);
static void check(bool ok,const char* why){if(!ok){std::fprintf(stderr,"FAIL: %s\n",why);std::exit(1);}}
struct Call {const void* left;const void* right;std::size_t size;};
struct alignas(64) Pair {unsigned char left[4160],right[4160];};
static volatile int sink=0;
// All implementations go through this same non-inlined indirect call site.
// The measured interval includes loop/input-dispatch cost; do not subtract a
// guessed timer/loop overhead or interpret it as standalone instruction latency.
__declspec(noinline) static double sample(Compare target,const std::array<Call,64>& calls,
                                         unsigned iterations,LONGLONG frequency) {
    Compare volatile function=target;
    int sum=0;
    for(const auto& c:calls)sum+=function(c.left,c.right,c.size);
    LARGE_INTEGER start,end;check(QueryPerformanceCounter(&start),"start clock");
    for(unsigned i=0;i<iterations;++i){const auto& c=calls[i&63];sum+=function(c.left,c.right,c.size);}
    check(QueryPerformanceCounter(&end),"end clock");sink=sum;
    return double(end.QuadPart-start.QuadPart)*1e9/double(frequency)/iterations;
}

int main(int argc,char** argv) {
    if(argc!=3){std::fprintf(stderr,"usage: kernels_benchmark FIXTURE OUTPUT_CSV\n");return 2;}
    SetPriorityClass(GetCurrentProcess(),BELOW_NORMAL_PRIORITY_CLASS);
    FILE* input=std::fopen(argv[1],"rb");check(input,"open private fixture");
    char magic[8];std::uint32_t sizes[2];
    check(std::fread(magic,1,8,input)==8 && !std::memcmp(magic,"SMTFIX01",8) &&
          std::fread(sizes,4,2,input)==2 && sizes[0]==199 && sizes[1]==68,"fixture header");
    auto* code=static_cast<unsigned char*>(VirtualAlloc(nullptr,8192,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));
    check(code && std::fread(code,1,199,input)==199,"load comparator");std::fclose(input);
    bool reviewed=false;
    for(const auto* build:smt::supported_builds)reviewed=reviewed||smt::routine_matches(build->byte_compare,code,199);
    check(reviewed,"native comparator fingerprint matches a reviewed build");
    std::memcpy(code+4096,code,199);
    DWORD old;check(VirtualProtect(code,8192,PAGE_EXECUTE_READ,&old) && FlushInstructionCache(GetCurrentProcess(),code,8192),"executable fixture");
    check(MH_Initialize()==MH_OK && MH_CreateHook(code+4096,reinterpret_cast<void*>(&smt::compare_bytes),nullptr)==MH_OK &&
          MH_EnableHook(code+4096)==MH_OK,"install comparator hook on private copy");
    struct Method {const char* name;Compare function;};
    const Method methods[]={{"native",reinterpret_cast<Compare>(code)},
                            {"candidate_direct",&smt::compare_bytes},
                            {"candidate_hooked",reinterpret_cast<Compare>(code+4096)},
#ifdef SMT_BENCH_REFERENCE
                            {"previous_direct",&smt_previous::compare_bytes},
#endif
    };
    constexpr unsigned method_count=sizeof(methods)/sizeof(methods[0]);
    constexpr std::size_t lengths[]={0,1,3,4,7,8,15,16,17,31,32,33,63,64,65,256,4096};
    constexpr unsigned alignments[][2]={{0,0},{1,1},{0,15},{15,0}};
    constexpr unsigned iterations=8192,trials=7;
    constexpr const char* kinds[]={"equal","first_difference","last_difference","varying_difference","same_pointer"};
    auto pairs=std::make_unique<std::array<Pair,64>>();std::array<Call,64> calls;
    std::uint32_t random=0x534d54;
    auto next=[&]{random^=random<<13;random^=random>>17;random^=random<<5;return random;};
    LARGE_INTEGER frequency;check(QueryPerformanceFrequency(&frequency) && frequency.QuadPart>0,"clock frequency");
    FILE* output=std::fopen(argv[2],"wb");check(output,"open benchmark output");
    std::fputs("bytes,left_alignment,right_alignment,case,trial,implementation,iterations,ns_per_call\n",output);
    unsigned scenarios=0;
    auto run=[&](int length,unsigned ax,unsigned ay,const char* kind) {
        for(const auto& call:calls) {
            const int expected=methods[0].function(call.left,call.right,call.size);
            for(const auto& method:methods)check(method.function(call.left,call.right,call.size)==expected,"benchmark input result mismatch");
        }
        for(unsigned trial=0;trial<trials;++trial)for(unsigned j=0;j<method_count;++j) {
            const auto& method=methods[(trial+j)%method_count];
            const double ns=sample(method.function,calls,iterations,frequency.QuadPart);
            check(ns>0,"positive clock interval");
            std::fprintf(output,"%d,%u,%u,%s,%u,%s,%u,%.6f\n",length,ax,ay,kind,trial,method.name,iterations,ns);
        }
        ++scenarios;
    };
    for(auto n:lengths)for(const auto& alignment:alignments)for(unsigned kind=0;kind<5;++kind) {
        for(unsigned i=0;i<64;++i) {
            auto* x=(*pairs)[i].left+alignment[0];auto* y=(*pairs)[i].right+alignment[1];
            for(std::size_t j=0;j<n;++j)x[j]=static_cast<unsigned char>(next());
            std::memcpy(y,x,n);
            if(n && kind && kind!=4)y[kind==1?0:kind==2?n-1:next()%n]^=static_cast<unsigned char>(1+(next()%255));
            calls[i]={x,kind==4?x:y,n};
        }
        run(static_cast<int>(n),alignment[0],alignment[1],kinds[kind]);
    }
    // Uniform synthetic mixture, not a claimed Stellaris length distribution.
    for(unsigned i=0;i<64;++i) {
        const auto n=lengths[next()%(sizeof(lengths)/sizeof(lengths[0]))];
        auto* x=(*pairs)[i].left+(next()%16);auto* y=(*pairs)[i].right+(next()%16);
        for(std::size_t j=0;j<n;++j)x[j]=static_cast<unsigned char>(next());
        std::memcpy(y,x,n);
        if(n && i%3)y[next()%n]^=0x81;
        calls[i]={x,y,n};
    }
    run(-1,0,0,"mixed_lengths");
    check(std::fclose(output)==0,"close benchmark output");
    check(MH_DisableHook(code+4096)==MH_OK && MH_RemoveHook(code+4096)==MH_OK && MH_Uninitialize()==MH_OK,"restore fixture hook");
    VirtualFree(code,0,MEM_RELEASE);
    std::printf("Recorded %u synthetic scenarios, %u paired trials, %u calls per sample, %u implementations. Includes harness cost. No game process.\n",scenarios,trials,iterations,method_count);
}
