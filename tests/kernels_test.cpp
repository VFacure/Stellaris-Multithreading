#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "kernels.hpp"
#include "build_adapter.hpp"
#include "MinHook.h"
#include <cstdio>
#include <cstdlib>
#include <vector>
#include <cstring>
#include <random>
#include <algorithm>

using Compare = int(*)(const void*, const void*, std::size_t);
using Equal = bool(*)(const smt::EngineString*, const smt::EngineString*);
static std::size_t cases = 0;
static void require(bool value, const char* message) {
    if (!value) { std::fprintf(stderr,"FAIL: %s, case %zu\n",message,cases); std::exit(1); }
}
static void benchmark(Compare original, Compare replacement, const char* output_path) {
    FILE* output=std::fopen(output_path,"wb");require(output,"benchmark output");
    std::fputs("bytes,alignment,case,original_median_ns,replacement_median_ns,speedup\n",output);
    LARGE_INTEGER frequency;QueryPerformanceFrequency(&frequency);
    alignas(64) unsigned char left[4160],right[4160];
    for(unsigned i=0;i<sizeof(left);++i)left[i]=right[i]=static_cast<unsigned char>(i*17);
    static volatile int sink=0;
    auto timed=[&](Compare function,const unsigned char* x,const unsigned char* y,std::size_t n) {
        LARGE_INTEGER start,end;int sum=0;
        QueryPerformanceCounter(&start);
        for(unsigned i=0;i<10000;++i)sum+=function(x,y,n);
        QueryPerformanceCounter(&end);sink=sum;
        return (end.QuadPart-start.QuadPart)*1e9/frequency.QuadPart/10000.0;
    };
    for(std::size_t n:{1u,7u,15u,16u,32u,64u,256u,4096u})for(unsigned align:{0u,1u})for(unsigned kind:{0u,1u,2u}) {
        auto* x=left+align;auto* y=right+align;
        std::memcpy(y,x,n);
        if(kind)y[kind==1?0:n-1]^=1;
        double a[5],b[5];
        for(unsigned i=0;i<5;++i) {
            if(i%2){b[i]=timed(replacement,x,y,n);a[i]=timed(original,x,y,n);}
            else{a[i]=timed(original,x,y,n);b[i]=timed(replacement,x,y,n);}
        }
        std::sort(a,a+5);std::sort(b,b+5);
        std::fprintf(output,"%zu,%u,%s,%.3f,%.3f,%.3f\n",n,align,kind==0?"equal":kind==1?"first_difference":"last_difference",a[2],b[2],a[2]/b[2]);
    }
    (void)sink;std::fclose(output);
}
struct Region {
    unsigned char* base;
    Region() : base(static_cast<unsigned char*>(VirtualAlloc(nullptr,12288,MEM_COMMIT|MEM_RESERVE,PAGE_NOACCESS))) {
        require(base!=nullptr,"allocate guard pages");
        DWORD old;
        require(VirtualProtect(base+4096,4096,PAGE_READWRITE,&old),"guard middle page");
    }
    ~Region() { VirtualFree(base,0,MEM_RELEASE); }
};

static smt::EngineString string_view(const unsigned char* p, std::size_t n, bool heap) {
    smt::EngineString s{}; s.length=n;
    s.capacity=heap ? std::max(std::size_t(16),n) : 15;
    if (heap) s.storage.pointer=reinterpret_cast<const char*>(p);
    else std::memcpy(s.storage.small,p,n);
    return s;
}

int main(int argc, char** argv) {
    SetPriorityClass(GetCurrentProcess(),BELOW_NORMAL_PRIORITY_CLASS);
    if (argc!=3 && argc!=4) { std::fprintf(stderr,"usage: kernels_test BUILD_ID fixture.bin [microbenchmark.csv]\n"); return 2; }
    const smt::BuildAdapter* build=smt::find_build_id(argv[1]); require(build,"named build is reviewed");
    FILE* f=std::fopen(argv[2],"rb"); require(f,"open private fixture");
    char magic[8]; std::uint32_t sizes[2];
    require(std::fread(magic,1,8,f)==8 && std::memcmp(magic,"SMTFIX01",8)==0,"fixture header");
    require(std::fread(sizes,4,2,f)==2 && sizes[0]==0xc7 && sizes[1]==0x44,"fixture sizes");
    auto* code=static_cast<unsigned char*>(VirtualAlloc(nullptr,4096,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));
    require(code,"allocate isolated fixture");
    require(std::fread(code,1,sizes[0],f)==sizes[0] && std::fread(code+512,1,sizes[1],f)==sizes[1],"fixture data");
    std::fclose(f);
    require(smt::routine_matches(build->byte_compare,code,sizes[0]) &&
            smt::routine_matches(build->string_equal,code+512,sizes[1]),"fixture routines match the named build");
    std::printf("Fixture build: %s\n",build->id);
    // The only external reference in equality is the comparator call at +0x2d (every reviewed build).
    std::int32_t displacement=-std::int32_t(512+0x2d+5);
    std::memcpy(code+512+0x2e,&displacement,4);
    DWORD old; require(VirtualProtect(code,4096,PAGE_EXECUTE_READ,&old),"fixture RX");
    require(FlushInstructionCache(GetCurrentProcess(),code,4096),"flush fixture");
    auto original=reinterpret_cast<Compare>(code);
    auto original_equal=reinterpret_cast<Equal>(code+512);
    std::mt19937 rng(0x534d54);
    Region a,b;
    std::vector<std::size_t> lengths;
    for(std::size_t n=0;n<=80;++n) lengths.push_back(n);
    for(std::size_t n=81;n<4095;n+=31) lengths.push_back(n);
    lengths.push_back(4095); lengths.push_back(4096);
    for (std::size_t n : lengths) {
        for (unsigned alignment=0; alignment<16; ++alignment) {
            if (n+alignment>4096) continue;
            auto* x=a.base+8192-n-alignment;
            auto* y=b.base+8192-n-alignment;
            for(std::size_t i=0;i<n;++i) x[i]=y[i]=static_cast<unsigned char>(rng());
            // Equal, early/late/random mismatch, both lexicographic directions.
            for (unsigned kind=0; kind<8; ++kind) {
                if(n && kind) { auto pos=kind==1?0:kind==2?n-1:rng()%n; y[pos]^=0x81; }
                ++cases;
                require(original(x,y,n)==smt::compare_bytes(x,y,n),"comparator differs from original machine code");
                require(original(y,x,n)==smt::compare_bytes(y,x,n),"reverse comparator mismatch");
                require(smt::compare_bytes(x,x,n)==0,"alias comparator");
                for (unsigned storage=0;storage<4;++storage) {
                    if(n>15 && storage!=3) continue;
                    auto sx=string_view(x,n,storage&1), sy=string_view(y,n,storage&2);
                    auto before_x=sx,before_y=sy;
                    require(original_equal(&sx,&sy)==smt::equal_strings(&sx,&sy),"string equality differs from original machine code");
                    require(std::memcmp(&sx,&before_x,sizeof(sx))==0 && std::memcmp(&sy,&before_y,sizeof(sy))==0,"input mutation");
                    if(n) { sy.length--; require(!smt::equal_strings(&sx,&sy),"length mismatch"); }
                }
            }
        }
    }
    // Exhaust the first-difference position around scalar/vector block sizes.
    // Independently place buffers against either guard page, with distinct
    // alignments, so overlapping tail loads cannot depend on readable padding.
    for(std::size_t n=0;n<=192;++n)for(unsigned placement=0;placement<4;++placement) {
        auto* x=placement&1?a.base+4096:a.base+8192-n;
        auto* y=placement&2?b.base+4096+(n%16):b.base+8192-n;
        for(std::size_t i=0;i<n;++i)x[i]=y[i]=static_cast<unsigned char>(rng());
        ++cases;require(original(x,y,n)==smt::compare_bytes(x,y,n),"independent guard placement equality");
        // String equality has its own kernel for 16 to 128 bytes: the same placements, as heap strings.
        const auto sx=string_view(x,n,true),sy=string_view(y,n,true);
        require(original_equal(&sx,&sy) && smt::equal_strings(&sx,&sy),"string equality of equal strings at independent guard placements");
        for(std::size_t position=0;position<n;++position) {
            y[position]^=0x81;++cases;
            require(original(x,y,n)==smt::compare_bytes(x,y,n),"every mismatch position at independent guard placements");
            require(original(y,x,n)==smt::compare_bytes(y,x,n),"reverse guarded mismatch");
            require(!original_equal(&sx,&sy) && !smt::equal_strings(&sx,&sy) && !smt::equal_strings(&sy,&sx),
                    "string equality sees a difference at every position");
            y[position]^=0x81;
        }
    }
    for(std::size_t n=0;n<=256;++n)for(unsigned distance:{1u,7u,16u,31u}) {
        auto* x=a.base+8192-n-distance;auto* y=x+distance;
        for(std::size_t i=0;i<n+distance;++i)x[i]=static_cast<unsigned char>(rng());
        std::vector<unsigned char> before(x,x+n+distance);++cases;
        require(original(x,y,n)==smt::compare_bytes(x,y,n) && original(y,x,n)==smt::compare_bytes(y,x,n),"partially overlapping read-only inputs");
        require(!std::memcmp(x,before.data(),before.size()),"overlapping input bytes unchanged");
    }
    if(argc==4)benchmark(original,&smt::compare_bytes,argv[3]);
    // Confirm actual MinHook redirection, trampoline, and restoration on private fixtures.
    require(MH_Initialize()==MH_OK,"initialize hooks");
    Compare trampoline=nullptr;
    require(MH_CreateHook(code,reinterpret_cast<void*>(&smt::compare_bytes),reinterpret_cast<void**>(&trampoline))==MH_OK,"create comparator hook");
    require(MH_EnableHook(code)==MH_OK,"enable comparator hook");
    require(original("abc","abd",3)==-1 && trampoline("abc","abd",3)==-1,"hook and trampoline results");
    auto sx=string_view(reinterpret_cast<const unsigned char*>("abc"),3,false);
    auto sy=string_view(reinterpret_cast<const unsigned char*>("abd"),3,false);
    require(!original_equal(&sx,&sy),"original equality calling hooked comparator");
    Equal eq_trampoline=nullptr;
    require(MH_CreateHook(code+512,reinterpret_cast<void*>(&smt::equal_strings),reinterpret_cast<void**>(&eq_trampoline))==MH_OK,"create equality hook");
    require(MH_EnableHook(code+512)==MH_OK,"enable equality hook");
    require(!original_equal(&sx,&sy) && original_equal(&sx,&sx) && !eq_trampoline(&sx,&sy),"equality hook and trampoline");
    require(MH_DisableHook(code+512)==MH_OK && MH_RemoveHook(code+512)==MH_OK,"restore equality");
    require(MH_DisableHook(code)==MH_OK,"disable comparator hook");
    require(MH_RemoveHook(code)==MH_OK && MH_Uninitialize()==MH_OK,"remove hooks");
    require(original("abd","abc",3)==1,"restored comparator");
    VirtualFree(code,0,MEM_RELEASE);
    std::printf("PASS: %zu differential cases, guarded buffers, input immutability, hook/trampoline/restore. No game process.\n",cases);
}
