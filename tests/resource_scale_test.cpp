#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "resource_scale.hpp"
#include "build_guard.hpp"
#include "build_adapter.hpp"
#include "MinHook.h"
#include <array>
#include <bit>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

static void check(bool ok,const char* why){if(!ok){std::fprintf(stderr,"FAIL: %s\n",why);std::exit(1);}}
template<class T> static T get(const void* p,std::size_t off=0){T value;std::memcpy(&value,static_cast<const std::byte*>(p)+off,sizeof(value));return value;}
template<class T> static void put(void* p,std::size_t off,T value){std::memcpy(static_cast<std::byte*>(p)+off,&value,sizeof(value));}
struct Descriptor {
    void* data;std::uint32_t capacity=0x5a5a5a5a;std::int32_t count;
};
static_assert(sizeof(Descriptor)==16 && offsetof(Descriptor,count)==12);
static std::uint64_t random_state=0x534d54525343;
static std::uint64_t next(){random_state^=random_state<<13;random_state^=random_state>>7;random_state^=random_state<<17;return random_state;}
static constexpr std::int64_t values[]={INT64_MIN,INT64_MIN+1,-6074000999LL,-3037000500LL,-3037000499LL,
    -100001,-100000,-99999,-2,-1,0,1,2,49999,50000,99999,100000,100001,200000,
    3037000498LL,3037000499LL,3037000500LL,6074000999LL,INT64_MAX-1,INT64_MAX};
static unsigned scalar_cases=0,vector_cases=0,guard_cases=0;
static void scalar(smt::ResourceScale native,smt::ResourceScale candidate,std::int64_t value,std::int64_t factor) {
    std::int64_t a=value,b=value,multiplier=factor;
    Descriptor ad{&a,0,1},bd{&b,0,1},fd{&multiplier,0,-17};
    auto* av=&ad;auto* bv=&bd;auto* fv=&fd;
    const auto saved_ad=ad,saved_bd=bd,saved_fd=fd;
    native(&av,&fv);candidate(&bv,&fv);
    check(a==b,"scalar result differs from native fixed-point arithmetic");
    check(multiplier==factor && !std::memcmp(&ad,&saved_ad,16) && !std::memcmp(&bd,&saved_bd,16) &&
          !std::memcmp(&fd,&saved_fd,16),"scalar descriptor/factor mutation");
    ++scalar_cases;
}
struct Page {
    std::byte* base;
    Page(){base=static_cast<std::byte*>(VirtualAlloc(nullptr,12288,MEM_RESERVE,PAGE_NOACCESS));
        check(base && VirtualAlloc(base+4096,4096,MEM_COMMIT,PAGE_READWRITE),"guarded resource page");}
    ~Page(){VirtualFree(base,0,MEM_RELEASE);}
    std::byte* begin(){return base+4096;}
    std::byte* end(){return base+8192;}
    void readonly(){DWORD old;check(VirtualProtect(begin(),4096,PAGE_READONLY,&old),"read-only resource page");}
    void writable(){DWORD old;check(VirtualProtect(begin(),4096,PAGE_READWRITE,&old),"writable resource page");}
};
static void vectors(smt::ResourceScale native,smt::ResourceScale candidate) {
    Page a,b,f;
    for(int n=0;n<=129;++n)for(unsigned alignment=0;alignment<8;++alignment)for(unsigned pattern=0;pattern<5;++pattern) {
        auto* x=a.end()-n*8-alignment;auto* y=b.end()-n*8-alignment;auto* factors=f.end()-n*8-(7-alignment);
        for(int i=0;i<n;++i) {
            const auto value=pattern==0?std::uint64_t(0):next();
            const auto factor=pattern==1?std::uint64_t(100000):pattern==2?std::uint64_t(values[next()%std::size(values)]):
                              pattern==3?next()%1000001:next();
            put(x,i*8,value);put(y,i*8,value);put(factors,i*8,factor);
        }
        std::vector<std::byte> factors_before(factors,factors+n*8);
        Descriptor xd{x,0,n},yd{y,0,n},fd{factors,0,-123};auto* xv=&xd;auto* yv=&yd;auto* fv=&fd;
        native(&xv,&fv);candidate(&yv,&fv);
        check(!std::memcmp(x,y,n*8),"guarded unaligned resource vector");
        check(!n || !std::memcmp(factors,factors_before.data(),n*8),"factor vector is read only");
        ++vector_cases;
    }
    // Sequential overlap can feed an earlier result into a later factor. This
    // intentionally rejects naive snapshotting or unconditional SIMD updates.
    for(int n:{1,2,7,16,31,64})for(int distance:{-7,-2,-1,0,1,2,7})for(int pattern=0;pattern<4;++pattern) {
        std::array<std::int64_t,96> left,right;
        for(auto& value:left)value=pattern==0?50000:pattern==1?200000:pattern==2?std::bit_cast<std::int64_t>(next()):std::int64_t(next()%300001);
        right=left;const auto base=8;
        Descriptor ld{left.data()+base,0,n},rd{right.data()+base,0,n},lf{left.data()+base+distance,0,n},rf{right.data()+base+distance,0,n};
        auto* lv=&ld;auto* rv=&rd;auto* lfv=&lf;auto* rfv=&rf;
        native(&lv,&lfv);candidate(&rv,&rfv);
        check(left==right,"sequential overlapping factor/output buffers");++vector_cases;
    }
    // A destination can overlap its count field. The initial count is retained
    // even after the first multiplication changes its in-memory value to zero.
    alignas(8) std::array<std::byte,32> left{},right{};
    std::int64_t factors[]={0,50000};Descriptor fd{factors,0,2};auto* fv=&fd;
    for(auto* data:{left.data(),right.data()}){put(data,0,data+8);put(data,12,std::int32_t(2));put(data,16,std::int64_t(400000));}
    auto* lv=left.data();auto* rv=right.data();native(&lv,&fv);candidate(&rv,&fv);
    check(!std::memcmp(left.data()+8,right.data()+8,24) && get<std::int64_t>(right.data(),16)==200000,"count captured before overlapping writes");
    ++vector_cases;
}
static void guarded_skips(smt::ResourceScale task) {
    Page destination,factors,descriptors;
    auto* view=descriptors.end()-8;
    auto* descriptor=descriptors.end()-32;
    put(view,0,descriptor);
    put(descriptor,0,destination.end());
    for(auto count:{INT_MIN,-1,0}) {
        put(descriptor,12,count);task(view,factors.end());++guard_cases;
    }
    // Both zero values and unity factors preserve a read-only destination.
    auto* data=destination.end()-64;
    auto* multipliers=factors.end()-64;
    for(auto value:{std::int64_t(0),std::int64_t(-100001),INT64_MAX}) {
        destination.writable();factors.writable();
        for(unsigned i=0;i<8;++i){put(data,i*8,value);put(multipliers,i*8,std::int64_t(100000));}
        destination.readonly();factors.readonly();
        put(descriptor,0,data);put(descriptor,12,8);
        Descriptor fd{multipliers,0,8};auto* fv=&fd;
        task(view,value==0?static_cast<void*>(factors.end()):static_cast<void*>(&fv));
        for(unsigned i=0;i<8;++i)check(get<std::int64_t>(data,i*8)==value,"no-op branch avoids writes");
        ++guard_cases;
    }
}

static void benchmark(smt::ResourceScale native,smt::ResourceScale direct,smt::ResourceScale hooked,const char* path) {
    FILE* output=std::fopen(path,"wb");check(output,"benchmark output");
    std::fputs("elements,case,trial,implementation,iterations,ns_per_call\n",output);
    struct Method{const char* name;smt::ResourceScale task;};
    const Method methods[]={{"native",native},{"candidate_direct",direct},{"candidate_hooked",hooked}};
    constexpr unsigned calls=1024,trials=7;
    LARGE_INTEGER frequency;check(QueryPerformanceFrequency(&frequency),"benchmark frequency");
    for(unsigned n:{0,1,8,32,64,256})for(unsigned pattern=0;pattern<6;++pattern) {
        constexpr const char* names[]={"zero_values","unity_factors","ordinary_positive","half_factors","wide_signed","mixed"};
        std::vector<std::int64_t> initial(calls*n),data(calls*n),factors(calls*n);
        std::vector<Descriptor> ds(calls),fs(calls);std::vector<Descriptor*> dv(calls),fv(calls);
        for(unsigned i=0;i<calls*n;++i) {
            initial[i]=pattern==0?0:pattern==4?std::bit_cast<std::int64_t>(next()):std::int64_t(next()%2000000001)-1000000000;
            factors[i]=pattern==1?100000:pattern==3?50000:pattern==4?std::bit_cast<std::int64_t>(next()):
                       pattern==5?values[next()%std::size(values)]:std::int64_t(next()%200001);
        }
        for(unsigned i=0;i<calls;++i){ds[i]={n?data.data()+i*n:nullptr,0,std::int32_t(n)};fs[i]={n?factors.data()+i*n:nullptr,0,std::int32_t(n)};dv[i]=&ds[i];fv[i]=&fs[i];}
        for(unsigned trial=0;trial<trials;++trial)for(unsigned offset=0;offset<3;++offset) {
            const auto& method=methods[(trial+offset)%3];
            if(n)std::memcpy(data.data(),initial.data(),initial.size()*sizeof(initial[0]));
            // Each destination is used once per measured sample, and reset
            // outside the timer. Repeated scaling would converge to zeros.
            smt::ResourceScale volatile function=method.task;
            LARGE_INTEGER begin,end;QueryPerformanceCounter(&begin);
            for(unsigned i=0;i<calls;++i)function(&dv[i],&fv[i]);
            QueryPerformanceCounter(&end);
            std::fprintf(output,"%u,%s,%u,%s,%u,%.6f\n",n,names[pattern],trial,method.name,calls,
                         double(end.QuadPart-begin.QuadPart)*1e9/double(frequency.QuadPart)/calls);
        }
    }
    check(std::fclose(output)==0,"close benchmark output");
    std::puts("Recorded 36 synthetic resource-scaling scenarios, seven paired trials; reset excluded, harness included. No game speedup inferred.");
}

int main(int argc,char** argv) {
    SetPriorityClass(GetCurrentProcess(),BELOW_NORMAL_PRIORITY_CLASS);
    if(argc!=3 && argc!=4)return 2;
    const smt::BuildAdapter* build=smt::find_build_id(argv[1]);check(build,"named build is reviewed");
    FILE* input=std::fopen(argv[2],"rb");check(input,"open resource fixture");
    char magic[8];check(std::fread(magic,1,8,input)==8 && !std::memcmp(magic,"SMTRSC01",8),"resource fixture header");
    auto* code=static_cast<std::byte*>(VirtualAlloc(nullptr,8192,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));
    constexpr std::size_t code_size=297;
    check(code && std::fread(code,1,code_size,input)==code_size && std::fgetc(input)==EOF,"read resource fixture");std::fclose(input);
    check(smt::routine_matches(build->resource_scale,code,code_size),"resource fixture fingerprint matches the named build");
    std::printf("Fixture build: %s\n",build->id);
    std::memcpy(code+4096,code,code_size);
    DWORD old;check(VirtualProtect(code,8192,PAGE_EXECUTE_READ,&old) && FlushInstructionCache(GetCurrentProcess(),code,8192),"executable resource fixture");
    auto native=reinterpret_cast<smt::ResourceScale>(code),hooked=reinterpret_cast<smt::ResourceScale>(code+4096);
    for(auto value:values)for(auto factor:values)scalar(native,&smt::scale_resources,value,factor);
    for(unsigned i=0;i<100000;++i)scalar(native,&smt::scale_resources,std::bit_cast<std::int64_t>(next()),std::bit_cast<std::int64_t>(next()));
    for(unsigned i=0;i<20000;++i)scalar(native,&smt::scale_resources,std::int64_t(next()%6200000001ULL)-3100000000LL,std::int64_t(next()%3100000001ULL));
    // A wide product followed by division is not the native overflow contract.
    std::int64_t extreme=INT64_MAX,factor=INT64_MAX;
    Descriptor ed{&extreme,0,1},fd{&factor,0,1};auto* ev=&ed;auto* fv=&fd;
    native(&ev,&fv);
    const auto wide=std::uint64_t((__int128(INT64_MAX)*INT64_MAX)/100000);
    check(std::bit_cast<std::uint64_t>(extreme)!=wide,"widened multiply has a native non-equivalence witness");
    vectors(native,&smt::scale_resources);guarded_skips(native);guarded_skips(&smt::scale_resources);
    check(MH_Initialize()==MH_OK,"initialize resource hook");smt::ResourceScale trampoline=nullptr;
    check(MH_CreateHook(code+4096,reinterpret_cast<void*>(&smt::scale_resources),reinterpret_cast<void**>(&trampoline))==MH_OK && MH_EnableHook(code+4096)==MH_OK,"install resource hook");
    for(auto value:values)for(auto factor:values){scalar(native,hooked,value,factor);scalar(native,trampoline,value,factor);}
    vectors(native,hooked);
    guarded_skips(hooked);guarded_skips(trampoline);
    if(argc==4)benchmark(native,&smt::scale_resources,hooked,argv[3]);
    check(MH_DisableHook(code+4096)==MH_OK && MH_RemoveHook(code+4096)==MH_OK && MH_Uninitialize()==MH_OK,"restore resource hook");
    for(auto value:values)for(auto factor:values)scalar(native,hooked,value,factor);
    VirtualFree(code,0,MEM_RELEASE);
    std::printf("PASS: %u resource scalar cases, %u vector/overlap cases, %u guarded skip cases, hook/trampoline/restore. Native fixed-point overflow retained; no game process.\n",scalar_cases,vector_cases,guard_cases);
}
