// The multiplayer latch: single-player never shuts down; multiplayer or an unreadable flag shuts down once, retries
// until the shutdown completes, and never re-arms when the flag drops back; the real watcher thread does it on time.
#include "multiplayer_latch.hpp"
#include <windows.h>
#include <atomic>
#include <cstdio>
#include <string>

static int failures=0;
static void check(bool ok,const std::string& why){ if(!ok){ std::fprintf(stderr,"FAIL: %s\n",why.c_str()); ++failures; } }

struct Fake {
    std::atomic<smt::MultiplayerState> state{smt::MultiplayerState::single_player};
    std::atomic<int> refusals_left{0};   // shutdown attempts that report "not yet" (a thread inside a patch)
    std::atomic<int> attempts{0};
    std::atomic<int> completed{0};
};
static smt::MultiplayerState fake_read(void* context) { return static_cast<Fake*>(context)->state.load(); }
static bool fake_shut_down(void* context) {
    auto& fake=*static_cast<Fake*>(context);
    ++fake.attempts;
    if(fake.refusals_left>0) { --fake.refusals_left; return false; }
    ++fake.completed;
    return true;
}

int main() {
    {
        Fake fake;
        const smt::LatchActions actions{&fake_read,&fake_shut_down,&fake};
        bool tripped=false;
        for(int i=0;i<1000;++i) check(!smt::latch_poll(actions,tripped),"single-player polls do not finish the latch");
        check(fake.attempts==0 && !tripped,"single-player never shuts down");
        fake.state=smt::MultiplayerState::multiplayer;
        fake.refusals_left=3;
        int polls=0;
        while(!smt::latch_poll(actions,tripped)) {
            ++polls;
            fake.state=smt::MultiplayerState::single_player;  // the flag drops while the shutdown is retried
        }
        check(polls==3 && fake.attempts==4 && fake.completed==1,"a refused shutdown is retried until it completes, even after the flag drops");
    }
    {
        Fake fake;
        fake.state=smt::MultiplayerState::unknown;
        bool tripped=false;
        check(smt::latch_poll({&fake_read,&fake_shut_down,&fake},tripped) && fake.completed==1,"an unreadable flag counts as multiplayer");
    }
    {
        // The real watcher thread: idle in single-player, shut down within a few polls of a multiplayer session.
        static Fake fake;
        const auto before=smt::multiplayer_latch_shutdowns();
        check(smt::start_multiplayer_latch({&fake_read,&fake_shut_down,&fake}),"the watcher thread starts");
        Sleep(5*smt::latch_poll_milliseconds);
        check(fake.attempts==0,"the watcher leaves a single-player game alone");
        fake.state=smt::MultiplayerState::multiplayer;
        const ULONGLONG start=GetTickCount64();
        while(fake.completed==0 && GetTickCount64()-start<5000) Sleep(5);
        const ULONGLONG waited=GetTickCount64()-start;
        check(fake.completed==1,"the watcher shuts down after multiplayer appears");
        check(waited<=4*smt::latch_poll_milliseconds,"the watcher shuts down within a few polls ("+std::to_string(waited)+" ms)");
        fake.state=smt::MultiplayerState::single_player;
        Sleep(5*smt::latch_poll_milliseconds);
        check(fake.completed==1 && fake.attempts==1,"the latch never re-arms");
        check(smt::multiplayer_latch_shutdowns()==before+1,"the shutdown is counted once");
    }
    if(failures) return 1;
    std::printf("multiplayer latch: single-player idle, multiplayer and unknown shut down once with retries, watcher on time\n");
    return 0;
}
