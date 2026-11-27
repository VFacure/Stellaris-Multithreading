// What one pass of the safety net costs (M-63, Melchior): the number that decides whether a small serial stretch is
// worth putting on the net (research/Market Split.md).
//
// The model is the game's: `countries` country objects of the 4.6.0 size (0x3c48 bytes), each its own heap block, plus
// three small globals, fenced exactly as research_split fences the registry. Each country's work is a spin of a chosen
// length in this executable's `.engine` section (the net's "engine code"); it reads its country and writes only its own
// result slot. For each shape the benchmark times the same work run serially on the calling thread and through
// run_guarded_country_split on the pool, and prints both with the net's fixed cost (a pass whose work is empty).
//
// Usage: safety_net_overhead_benchmark [workers]   (default 7 workers beside the calling thread)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "country_safety_net.hpp"
#include "parallel_pool.hpp"
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#define ENGINE __attribute__((section(".engine"),noinline))

namespace {
constexpr std::size_t country_size=0x3c48;
constexpr int repeats=200;

struct World {
    std::vector<unsigned char*> countries;
    std::vector<std::uint64_t> results;
    std::vector<smt::FenceRange> fence;
    unsigned char* globals=nullptr;
    std::uint64_t spin=0;            // iterations of the model work per country
};
World world;

const IMAGE_SECTION_HEADER* section(const char* name) {
    auto* base=reinterpret_cast<unsigned char*>(GetModuleHandleW(nullptr));
    auto* nt=reinterpret_cast<IMAGE_NT_HEADERS64*>(base+reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
    auto* sections=IMAGE_FIRST_SECTION(nt);
    for(unsigned i=0;i<nt->FileHeader.NumberOfSections;++i)
        if(std::strncmp(reinterpret_cast<const char*>(sections[i].Name),name,8)==0) return &sections[i];
    return nullptr;
}

// The model engine work: reads its country, spins, writes its own result slot (outside the fence).
ENGINE std::uint64_t model_work(const unsigned char* country,std::uint64_t spin) {
    std::uint64_t x=*reinterpret_cast<const volatile std::uint64_t*>(country+0x100);
    for(std::uint64_t i=0;i<spin;++i) x=x*6364136223846793005ull+1442695040888963407ull;
    return x;
}
void work(void*,std::size_t index) { world.results[index]=model_work(world.countries[index],world.spin); }
void serial(void*,std::size_t index) { world.results[index]=model_work(world.countries[index],world.spin); }

double now_us() {
    static LARGE_INTEGER frequency{};
    if(!frequency.QuadPart) QueryPerformanceFrequency(&frequency);
    LARGE_INTEGER t; QueryPerformanceCounter(&t);
    return static_cast<double>(t.QuadPart)*1e6/static_cast<double>(frequency.QuadPart);
}

double median(std::vector<double> v) { std::sort(v.begin(),v.end()); return v[v.size()/2]; }

void build(std::size_t count) {
    for(auto* c:world.countries) HeapFree(GetProcessHeap(),0,c);
    world.countries.clear(); world.fence.clear();
    world.results.assign(count,0);
    for(std::size_t i=0;i<count;++i) {
        auto* c=static_cast<unsigned char*>(HeapAlloc(GetProcessHeap(),HEAP_ZERO_MEMORY,country_size));
        if(!c) { std::fprintf(stderr,"FAIL: allocate a country\n"); std::exit(1); }
        world.countries.push_back(c);
        const auto b=reinterpret_cast<std::uintptr_t>(c);
        world.fence.push_back({b,b+country_size});
    }
    const auto g=reinterpret_cast<std::uintptr_t>(world.globals);
    world.fence.push_back({g,g+8}); world.fence.push_back({g+0x100,g+0x104}); world.fence.push_back({g+0x200,g+0xf00});
}

struct Timing { double serial_us=0, net_us=0; std::uint64_t kept=0, fallbacks=0, unfenced=0; };

Timing measure(std::uint64_t spin) {
    world.spin=spin;
    smt::SafetyNetPass pass;
    pass.count=world.countries.size(); pass.work=&work; pass.serial=&serial;
    pass.fence=world.fence.data(); pass.fence_count=world.fence.size();
    std::vector<double> serial_times, net_times;
    Timing t;
    for(int r=0;r<repeats;++r) {
        double start=now_us();
        for(std::size_t i=0;i<pass.count;++i) serial(nullptr,i);
        serial_times.push_back(now_us()-start);
        start=now_us();
        const auto stats=smt::run_guarded_country_split(pass);
        net_times.push_back(now_us()-start);
        t.kept+=stats.kept; t.fallbacks+=stats.fallbacks; t.unfenced+=stats.unfenced_passes;
    }
    t.serial_us=median(serial_times); t.net_us=median(net_times);
    return t;
}
}

int main(int argc,char** argv) {
    const std::size_t workers=argc>1?static_cast<std::size_t>(std::atoi(argv[1])):7;
    const IMAGE_SECTION_HEADER* engine=section(".engine");
    auto* base=reinterpret_cast<unsigned char*>(GetModuleHandleW(nullptr));
    if(!engine || !smt::configure_safety_net(base+engine->VirtualAddress,engine->Misc.VirtualSize,2000)) {
        std::fprintf(stderr,"FAIL: the net cannot be configured\n"); return 1;
    }
    smt::allow_parallel_without_guard_for_tests(true);
    const std::size_t started=smt::start_parallel_pool(workers);
    world.globals=static_cast<unsigned char*>(VirtualAlloc(nullptr,0x1000,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));

    // Calibrate the spin to microseconds of work per country on this machine.
    world.countries.push_back(static_cast<unsigned char*>(HeapAlloc(GetProcessHeap(),HEAP_ZERO_MEMORY,country_size)));
    double start=now_us();
    volatile std::uint64_t sink=model_work(world.countries[0],10000000);
    const double per_iteration=(now_us()-start)/1e7;
    (void)sink;

    // Warm-up: the pool's threads, the handler and the page tables, so the first shape measured is not the coldest.
    build(128);
    measure(0);
    std::printf("safety net pass cost: %zu workers beside the caller, median of %d passes, country 0x%zx bytes\n",
                started,repeats,country_size);
    std::printf("%9s %14s %12s %12s %10s %8s\n","countries","work/country","serial us","net us","net/serial","kept");
    for(std::size_t count:{64u,128u,256u}) {
        build(count);
        for(double work_us:{0.0,1.0,5.0,20.0,100.0}) {
            const auto spin=static_cast<std::uint64_t>(work_us/per_iteration);
            const Timing t=measure(spin);
            if(t.unfenced) { std::fprintf(stderr,"FAIL: a pass could not put the fence up\n"); return 1; }
            std::printf("%9zu %11.1f us %12.1f %12.1f %10.2f %8llu\n",count,work_us,t.serial_us,t.net_us,
                        t.serial_us>0?t.net_us/t.serial_us:0.0,static_cast<unsigned long long>(t.kept/repeats));
        }
    }
    return 0;
}
