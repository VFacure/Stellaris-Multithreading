// Multiplayer guard: the DLL's reader against the game's own is_multiplayer evaluator.
//
//   parallel_guard_test <build-id> <multiplayer_flag.bin>
//
// The extracted evaluator runs unmodified. Its one RIP-relative load is satisfied by placing the code and a fake
// pointer global at their original distance inside one reserved region, so the instruction bytes stay exactly the
// reviewed ones. For every state of {pointer null or not} x {flag byte} the engine's answer to "is_multiplayer = yes"
// must equal read_multiplayer(), and parallel_work_allowed() must follow the flag live. Mutated guards (wrong offset,
// wrong global, null treated as multiplayer) are shown to disagree with the engine, so this test catches them.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "build_adapter.hpp"
#include "parallel_guard.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

static void check(bool ok,const char* why){if(!ok){std::fprintf(stderr,"FAIL: %s\n",why);std::exit(1);}}

namespace {
using Evaluator=unsigned char(*)(void* trigger);
struct Image {
    unsigned char* region=nullptr;   // reserved span covering code and global
    unsigned char* base=nullptr;     // fake module base: base+rva is where the game would have the byte
    Evaluator evaluate=nullptr;
    unsigned char** global=nullptr;
};
constexpr std::size_t page=0x1000;

Image map_image(const smt::MultiplayerGuard& guard,const std::vector<unsigned char>& code) {
    const std::uintptr_t low=guard.routine.rva&~(page-1);
    check(guard.global_rva>guard.routine.rva,"global lies after the routine in this layout");
    const std::size_t span=((guard.global_rva+8-low)+page-1)&~(page-1);
    Image image;
    image.region=static_cast<unsigned char*>(VirtualAlloc(nullptr,span,MEM_RESERVE,PAGE_NOACCESS));
    check(image.region!=nullptr,"reserve the code-to-global span");
    image.base=image.region-low;
    auto* code_page=static_cast<unsigned char*>(VirtualAlloc(image.base+(guard.routine.rva&~(page-1)),page*2,MEM_COMMIT,PAGE_READWRITE));
    auto* data_page=static_cast<unsigned char*>(VirtualAlloc(image.base+(guard.global_rva&~(page-1)),page,MEM_COMMIT,PAGE_READWRITE));
    check(code_page && data_page,"commit the code and global pages");
    std::memcpy(image.base+guard.routine.rva,code.data(),code.size());
    DWORD old=0;
    check(VirtualProtect(code_page,page*2,PAGE_EXECUTE_READ,&old)!=0,"make the evaluator executable");
    FlushInstructionCache(GetCurrentProcess(),code_page,page*2);
    image.evaluate=reinterpret_cast<Evaluator>(image.base+guard.routine.rva);
    image.global=reinterpret_cast<unsigned char**>(image.base+guard.global_rva);
    return image;
}

// The engine's own answer to `is_multiplayer = yes`: the boolean trigger's expected value lives at +0x220.
bool engine_says_multiplayer(const Image& image) {
    alignas(16) unsigned char trigger[0x228]{};
    trigger[0x220]=1;
    const unsigned char yes=image.evaluate(trigger);
    trigger[0x220]=0;
    const unsigned char no=image.evaluate(trigger);
    check((yes==1)!=(no==1) && yes<=1 && no<=1,"evaluator answers yes and no consistently");
    return yes==1;
}
}

int main(int argc,char** argv) {
    check(argc==3,"usage: parallel_guard_test <build-id> <multiplayer_flag.bin>");
    const smt::BuildAdapter* build=smt::find_build_id(argv[1]);
    check(build!=nullptr,"known build id");
    const auto& guard=build->multiplayer;
    check(guard.routine.size!=0,"build has a multiplayer guard");
    std::ifstream file(argv[2],std::ios::binary);
    std::vector<unsigned char> code((std::istreambuf_iterator<char>(file)),std::istreambuf_iterator<char>());
    check(code.size()==guard.routine.size && smt::routine_matches(guard.routine,code.data(),code.size()),
          "fixture is this build's reviewed guard routine");
    std::int32_t displacement=0;
    std::memcpy(&displacement,code.data()+3,4);
    check(guard.routine.rva+7+displacement==guard.global_rva,"routine's RIP load reaches the adapter's global");

    Image image=map_image(guard,code);
    alignas(64) static unsigned char application[0x1000];
    const unsigned char flags[]={0,1,2,0x7f,0x80,0xfe,0xff};
    unsigned cases=0;

    check(!smt::parallel_work_allowed(),"no parallel work before the guard is armed");
    check(smt::armed_multiplayer_state()==smt::MultiplayerState::unknown,"unarmed guard reads unknown");
    smt::arm_multiplayer_guard(image.base,guard);

    *image.global=nullptr;
    for(unsigned char flag:flags) {
        application[guard.flag_offset]=flag;     // ignored while the pointer is null
        const bool engine=engine_says_multiplayer(image);
        check(!engine,"null application pointer is single-player for the engine");
        check(smt::read_multiplayer(image.base,guard)==smt::MultiplayerState::single_player,"reader agrees: null pointer");
        check(smt::parallel_work_allowed(),"parallel work allowed with a null pointer");
        ++cases;
    }
    *image.global=application;
    for(unsigned char flag:flags) for(unsigned char neighbour:flags) {
        std::memset(application,neighbour,sizeof(application));
        application[guard.flag_offset]=flag;
        const bool engine=engine_says_multiplayer(image);
        check(engine==(flag!=0),"engine reads the flag byte alone");
        const auto state=smt::read_multiplayer(image.base,guard);
        check(state==(engine?smt::MultiplayerState::multiplayer:smt::MultiplayerState::single_player),"reader agrees with the engine");
        check(smt::parallel_work_allowed()==!engine,"live gate follows the engine flag");
        check(smt::armed_multiplayer_state()==state,"armed state equals the reader");
        ++cases;
    }

    // Mutation witnesses: each wrong guard must disagree with the engine in at least one state.
    auto disagrees=[&](const smt::MultiplayerGuard& mutant) {
        for(int null_pointer=0;null_pointer<2;++null_pointer) for(unsigned char flag:flags) for(unsigned char neighbour:flags) {
            *image.global=null_pointer?nullptr:application;
            std::memset(application,neighbour,sizeof(application));
            application[guard.flag_offset]=flag;
            const bool engine=engine_says_multiplayer(image);
            const auto state=smt::read_multiplayer(image.base,mutant);
            if((state==smt::MultiplayerState::multiplayer)!=engine) return true;
        }
        return false;
    };
    auto wrong_offset=guard; wrong_offset.flag_offset+=1;
    auto wrong_global=guard; wrong_global.global_rva+=8;  // committed page, holds zero: always single-player
    check(disagrees(wrong_offset),"a guard with the wrong flag offset is caught");
    check(disagrees(wrong_global),"a guard with the wrong global is caught");
    auto unverified=guard; unverified.routine.size=0;
    check(smt::read_multiplayer(image.base,unverified)==smt::MultiplayerState::unknown,"a guard without a routine reads unknown");
    *image.global=application; application[guard.flag_offset]=1;
    check(!smt::parallel_work_allowed(),"multiplayer at the end blocks parallel work");

    std::printf("parallel_guard_test: %s: %u engine-evaluator cases agree; 2 mutated guards caught\n",build->id,cases);
    return 0;
}
