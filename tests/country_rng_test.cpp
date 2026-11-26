// Per-country random streams against the engine's own generator.
//
//   country_rng_test <country_random.bin>
//
// The fixture (tools/extract_parallel_fixtures.py) holds the engine's random entry and the addresses of the globals
// it touches. The routine runs unmodified: code and globals sit at their original distances inside one reserved
// region, with the engine's two thread checks and two reporting paths switched off through its own flags. The test
// fails when a stream would hand a country anything but the engine's own sequence for that seed and counter, when a
// bound stream still touches the engine's state, or when an unbound thread no longer reaches the engine.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "country_rng.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <thread>
#include <vector>

static void check(bool ok,const char* why){if(!ok){std::fprintf(stderr,"FAIL: %s\n",why);std::exit(1);}}

namespace {
constexpr std::uint64_t magic=0x314d4f444e415243ull;
constexpr std::size_t page=0x1000;
// Header order written by the extractor (RANDOM_GLOBALS).
enum Global { thread_check_enabled, thread_check_off, forbidden_area, counter, seed, counter_mirror, log_draws, record_draws, global_count };

struct Engine {
    smt::RandomEntry entry=nullptr;
    unsigned char* at[global_count]{};
    std::uint32_t& word(Global g) const { return *reinterpret_cast<std::uint32_t*>(at[g]); }
    std::uint32_t value(std::uint32_t s,std::uint32_t c) const {
        word(seed)=s; word(counter)=c;
        const std::uint32_t v=entry(nullptr,0);
        check(word(counter)==c+1 && word(counter_mirror)==c+1 && word(seed)==s,"engine advances the counter by one and keeps the seed");
        return v;
    }
};
Engine engine;
std::uint32_t engine_entry(const void* position,std::uint32_t line) { return engine.entry(position,line); }

Engine map_engine(const std::vector<unsigned char>& file) {
    std::uint64_t header[3+global_count];
    check(file.size()>sizeof(header),"fixture holds a header and a routine");
    std::memcpy(header,file.data(),sizeof(header));
    const std::size_t rva=header[1], size=header[2];
    check(header[0]==magic && file.size()==sizeof(header)+size,"fixture is a random-entry fixture of the stated size");
    std::size_t low=rva, high=rva+size;
    for(int g=0;g<global_count;++g) { const std::size_t a=header[3+g]; low=a<low?a:low; high=a+8>high?a+8:high; }
    low&=~(page-1);
    auto* region=static_cast<unsigned char*>(VirtualAlloc(nullptr,high-low+page,MEM_RESERVE,PAGE_NOACCESS));
    check(region!=nullptr,"reserve the code-to-globals span");
    unsigned char* base=region-low;
    Engine e;
    for(int g=0;g<global_count;++g) {
        check(VirtualAlloc(base+(header[3+g]&~(page-1)),page,MEM_COMMIT,PAGE_READWRITE)!=nullptr,"commit a global's page");
        e.at[g]=base+header[3+g];
    }
    auto* code=static_cast<unsigned char*>(VirtualAlloc(base+(rva&~(page-1)),page*2,MEM_COMMIT,PAGE_READWRITE));
    check(code!=nullptr,"commit the code pages");
    std::memcpy(base+rva,file.data()+sizeof(header),size);
    DWORD old=0;
    check(VirtualProtect(code,page*2,PAGE_EXECUTE_READ,&old)!=0,"make the routine executable");
    FlushInstructionCache(GetCurrentProcess(),code,page*2);
    e.entry=reinterpret_cast<smt::RandomEntry>(base+rva);
    *e.at[thread_check_enabled]=0; *e.at[thread_check_off]=1;   // neither thread check reports
    *e.at[forbidden_area]=0; *e.at[log_draws]=0; *e.at[record_draws]=0;
    return e;
}

std::uint32_t next(std::uint64_t& state) {   // test-side case generator, unrelated to the engine's
    state=state*6364136223846793005ull+1442695040888963407ull;
    return static_cast<std::uint32_t>(state>>32);
}
}

int main(int argc,char** argv) {
    check(argc==2,"usage: country_rng_test <country_random.bin>");
    std::ifstream in(argv[1],std::ios::binary);
    const std::vector<unsigned char> file((std::istreambuf_iterator<char>(in)),std::istreambuf_iterator<char>());
    engine=map_engine(file);

    // 1. The mix equals the engine's routine for edge and scattered states.
    const std::uint32_t edges[]={0,1,2,0xff,0x100,0x7fffffff,0x80000000,0xfffffffe,0xffffffff,0x4ad685b3,0x68e31da4};
    unsigned long long cases=0;
    for(std::uint32_t s:edges) for(std::uint32_t c:edges) {
        check(engine.value(s,c)==smt::random_value(s,c),"mix equals the engine on an edge state"); ++cases;
    }
    std::uint64_t state=0x5eed;
    for(int i=0;i<200000;++i) {
        const std::uint32_t s=next(state), c=next(state), v=engine.value(s,c);
        check(v==smt::random_value(s,c),"mix equals the engine on a scattered state");
        check(v<=0x7fffffffu,"a draw is a 31-bit value");
        ++cases;
    }

    // 2. A stream is the engine's own sequence from its seed and counter, across the counter's wrap.
    for(std::uint32_t start:{0u,5u,0xfffffff0u}) for(std::uint32_t s:edges) {
        smt::RandomStream stream{s,start};
        engine.word(seed)=s; engine.word(counter)=start;
        for(int i=0;i<64;++i) check(smt::draw(stream)==engine.entry(nullptr,0),"stream follows the engine's sequence");
        check(stream.counter==engine.word(counter),"stream counter advances like the engine's");
    }

    // 3. The entry replacement: unbound it is the engine, bound it leaves the engine's state alone.
    check(smt::bound_random_stream()==nullptr,"no stream bound at start");
    engine.word(seed)=0x1234567; engine.word(counter)=77;
    check(smt::random_entry(engine_entry,nullptr,0)==smt::random_value(0x1234567,77) && engine.word(counter)==78,
          "an unbound thread draws from the engine");
    smt::RandomStream own{0xabcdef,3};
    smt::bind_random_stream(&own);
    check(smt::bound_random_stream()==&own,"bound stream is reported");
    check(smt::random_entry(engine_entry,nullptr,0)==smt::random_value(0xabcdef,3) && own.counter==4,"a bound thread draws from its stream");
    check(engine.word(counter)==78 && engine.word(counter_mirror)==78 && engine.word(seed)==0x1234567,"a bound draw leaves the engine's state untouched");
    smt::bind_random_stream(nullptr);
    check(smt::random_entry(engine_entry,nullptr,0)==smt::random_value(0x1234567,78),"unbinding returns the thread to the engine");

    // 4. Streams are per thread: four workers draw from their own streams while this thread draws from the engine.
    constexpr int workers=4, draws=20000;
    std::vector<std::vector<std::uint32_t>> seen(workers);
    std::vector<std::thread> threads;
    for(int w=0;w<workers;++w) threads.emplace_back([w,&seen]{
        smt::RandomStream stream{0x9000u+static_cast<std::uint32_t>(w),0};
        smt::bind_random_stream(&stream);
        for(int i=0;i<draws;++i) seen[w].push_back(smt::random_entry(engine_entry,nullptr,0));
        smt::bind_random_stream(nullptr);
    });
    engine.word(seed)=42; engine.word(counter)=0;
    for(int i=0;i<draws;++i) check(smt::random_entry(engine_entry,nullptr,0)==smt::random_value(42,static_cast<std::uint32_t>(i)),"main thread keeps the engine's sequence");
    for(auto& t:threads) t.join();
    check(engine.word(counter)==draws,"workers with a stream never advance the engine's counter");
    for(int w=0;w<workers;++w) for(int i=0;i<draws;++i)
        check(seen[w][i]==smt::random_value(0x9000u+static_cast<std::uint32_t>(w),static_cast<std::uint32_t>(i)),"each worker sees only its own stream");

    std::printf("country_rng_test: %llu engine states agree; streams, entry replacement and %d worker streams pass\n",cases,workers);
    return 0;
}
