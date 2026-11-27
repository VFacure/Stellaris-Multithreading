// The safety net's sub-page fence (country_safety_net.hpp, FenceRange::owner): objects smaller than a page, several to a
// page (fleets are about 1.1 KB), each the own range of one run.
//
//   safety_net_owner_test
//
// Forty model objects of 0x460 bytes sit 0x480 apart (a 0x20-byte gap after each, which no range holds) in one block,
// so most pages hold parts of three or four objects and some objects straddle a page boundary. A shared block (no owner)
// follows them. Each pass gives every run its object as its own range, and the shared block to nobody. The work is
// engine code (this test's `.engine` section). Each run increments two fields of its own object (on both sides of a
// page boundary when the object straddles one), then, by a random behaviour, does nothing more, writes the next
// object, writes its gap, or writes the shared block. The serial call does exactly the same with the fence down.
//
// The test fails unless, over many passes, with and without step_neighbours:
//   - the block equals a reference that ran every run's serial call in order (so a discarded run's own writes were put
//     back before its serial call, and a kept run's landed once);
//   - exactly the runs that wrote another object or the shared block were discarded as violations, the gap writers were
//     discarded (or, with step_neighbours, kept and stepped), and own writes were stepped;
//   - every page has its protection back after each pass.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "country_safety_net.hpp"
#include "parallel_pool.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

static void check(bool ok,const char* why){if(!ok){std::fprintf(stderr,"FAIL: %s\n",why);std::exit(1);}}

namespace {
#define ENGINE __attribute__((section(".engine"),noinline))
constexpr std::size_t objects=40, object_size=0x460, stride=0x480, shared_size=0x40;
constexpr std::size_t counter_offset=0x10, far_offset=0x440, poke_offset=0x100;
enum Behaviour : int { clean=0, next_object=1, gap=2, shared_block=3 };

unsigned char* block=nullptr;           // the objects, then the shared block
std::size_t block_size=0;
int behaviours[objects];

unsigned char* object(unsigned char* base,std::size_t i) { return base+i*stride; }
unsigned char* shared(unsigned char* base) { return base+objects*stride; }
template<class T> volatile T& at(unsigned char* p) { return *reinterpret_cast<volatile T*>(p); }

ENGINE void act(unsigned char* base,std::size_t i) {
    at<std::uint64_t>(object(base,i)+counter_offset)=at<std::uint64_t>(object(base,i)+counter_offset)+1;
    at<std::uint64_t>(object(base,i)+far_offset)=at<std::uint64_t>(object(base,i)+far_offset)+i;
    switch(behaviours[i]) {
    case next_object: at<std::uint32_t>(object(base,(i+1)%objects)+poke_offset)=at<std::uint32_t>(object(base,(i+1)%objects)+poke_offset)+1; break;
    case gap: at<std::uint8_t>(object(base,i)+object_size+3)=at<std::uint8_t>(object(base,i)+object_size+3)+1; break;
    case shared_block: at<std::uint64_t>(shared(base))=at<std::uint64_t>(shared(base))+1; break;
    default: break;
    }
}
ENGINE void work(void*,std::size_t i) { act(block,i); }
void serial(void*,std::size_t i) { act(block,i); }

const IMAGE_SECTION_HEADER* section(const char* name) {
    auto* base=reinterpret_cast<const unsigned char*>(GetModuleHandleW(nullptr));
    auto* nt=reinterpret_cast<const IMAGE_NT_HEADERS*>(base+reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    const IMAGE_SECTION_HEADER* s=IMAGE_FIRST_SECTION(nt);
    for(unsigned i=0;i<nt->FileHeader.NumberOfSections;++i) if(!std::strncmp(reinterpret_cast<const char*>(s[i].Name),name,8)) return &s[i];
    return nullptr;
}
}

int main() {
    const IMAGE_SECTION_HEADER* engine=section(".engine");
    check(engine!=nullptr,"the model engine has its own section");
    check(smt::configure_safety_net(reinterpret_cast<unsigned char*>(GetModuleHandleW(nullptr))+engine->VirtualAddress,engine->Misc.VirtualSize),
          "the net installs its handler");
    smt::allow_parallel_without_guard_for_tests(true);
    smt::start_parallel_pool(6);
    block_size=objects*stride+shared_size;
    block=static_cast<unsigned char*>(VirtualAlloc(nullptr,block_size,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));
    check(block!=nullptr,"allocate the objects");
    std::vector<unsigned char> reference(block_size,0);
    bool straddles=false;
    for(std::size_t i=0;i<objects;++i)
        straddles|=((reinterpret_cast<std::uintptr_t>(object(block,i))+counter_offset)>>12)!=((reinterpret_cast<std::uintptr_t>(object(block,i))+far_offset)>>12);
    check(straddles,"some object's two fields lie on different pages");

    std::vector<smt::FenceRange> fence;
    for(std::size_t i=0;i<objects;++i) {
        const auto begin=reinterpret_cast<std::uintptr_t>(object(block,i));
        fence.push_back({begin,begin+object_size,i});
    }
    fence.push_back({reinterpret_cast<std::uintptr_t>(shared(block)),reinterpret_cast<std::uintptr_t>(shared(block))+shared_size,smt::no_owner});

    std::mt19937 random(20261127);
    std::uint64_t own_steps=0, neighbour_steps=0;
    for(int pass_number=0;pass_number<400;++pass_number) {
        const bool step=pass_number%2==1;
        std::size_t violators=0, gap_writers=0;
        for(std::size_t i=0;i<objects;++i) {
            behaviours[i]=static_cast<int>(random()%4);
            violators+=behaviours[i]==next_object || behaviours[i]==shared_block;
            gap_writers+=behaviours[i]==gap;
        }
        for(std::size_t i=0;i<objects;++i) act(reference.data(),i);
        smt::SafetyNetPass pass;
        pass.count=objects;
        pass.work=work;
        pass.serial=serial;
        pass.fence=fence.data();
        pass.fence_count=fence.size();
        pass.step_neighbours=step;
        const smt::SafetyNetStats stats=smt::run_guarded_country_split(pass);
        check(stats.unfenced_passes==0,"the fence goes up");
        check(std::memcmp(block,reference.data(),block_size)==0,"the objects equal the serial run");
        check(stats.violations==violators,"exactly the runs that wrote another object or the shared block are violations");
        if(step) check(stats.neighbour_writes==0 && stats.neighbour_steps>=gap_writers,"with step_neighbours a gap write is stepped");
        else check(stats.neighbour_writes==gap_writers,"without it a gap write discards the run");
        check(stats.kept+stats.fallbacks==objects && stats.fallbacks==violators+(step?0:gap_writers),"kept and discarded add up");
        check(stats.own_steps>=2*stats.kept,"own writes are stepped");
        own_steps+=stats.own_steps; neighbour_steps+=stats.neighbour_steps;
        MEMORY_BASIC_INFORMATION info{};
        for(std::uintptr_t p=reinterpret_cast<std::uintptr_t>(block);p<reinterpret_cast<std::uintptr_t>(block)+block_size;p+=0x1000)
            check(VirtualQuery(reinterpret_cast<void*>(p),&info,sizeof(info)) && (info.Protect&0xff)==PAGE_READWRITE,"every page has its protection back");
    }
    std::printf("safety net owners: 400 passes, %llu own steps, %llu neighbour steps\n",
                static_cast<unsigned long long>(own_steps),static_cast<unsigned long long>(neighbour_steps));
    return 0;
}
