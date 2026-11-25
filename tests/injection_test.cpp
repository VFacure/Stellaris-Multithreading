#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "inject.hpp"
#include <string>
#include <cstdio>

int wmain(int argc,wchar_t** argv) {
    if(argc!=3)return 2;
    wchar_t prefix[128];std::swprintf(prefix,128,L"Local\\SMTFixture%lu",GetCurrentProcessId());
    std::wstring name=prefix;
    HANDLE ready=CreateEventW(nullptr,TRUE,FALSE,(name+L"Ready").c_str());
    HANDLE stop=CreateEventW(nullptr,TRUE,FALSE,(name+L"Stop").c_str());
    if(!ready || !stop)return 3;
    std::wstring command=L"\""+std::wstring(argv[1])+L"\" "+name;
    STARTUPINFOW start{};start.cb=sizeof(start);
    PROCESS_INFORMATION process{};
    if(!CreateProcessW(argv[1],command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW|BELOW_NORMAL_PRIORITY_CLASS,nullptr,nullptr,&start,&process))return 4;
    int result=0;
    if(WaitForSingleObject(ready,5000)!=WAIT_OBJECT_0)result=5;
    if(!result) {
        std::uint32_t input[]={0x534d54,0x10203040};
        auto r=smt::inject(process.dwProcessId,argv[2],"Fixture_Initialize",input,sizeof(input));
        if(!r.completed || r.initialization_status!=12345 || r.loader_error || !r.module_base) {
            std::printf("injection failed: complete=%d init=%lu error=%lu pending=%lu\n",r.completed,r.initialization_status,r.loader_error,r.pending_thread);
            result=6;
        }
        auto duplicate=smt::inject(process.dwProcessId,argv[2],"Fixture_Initialize",input,sizeof(input));
        if(duplicate.completed || duplicate.loader_error!=ERROR_ALREADY_EXISTS)result=7;
    }
    SetEvent(stop);
    if(WaitForSingleObject(process.hProcess,5000)!=WAIT_OBJECT_0)result=8;
    CloseHandle(process.hThread);CloseHandle(process.hProcess);CloseHandle(ready);CloseHandle(stop);
    if(!result)std::puts("PASS: DLL loaded into owned test process, remote export ran with correct arguments, duplicate rejected. No game process.");
    return result;
}
