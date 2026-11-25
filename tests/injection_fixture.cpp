#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string>

int wmain(int argc,wchar_t** argv) {
    if(argc!=2)return 2;
    std::wstring prefix=argv[1];
    HANDLE ready=OpenEventW(EVENT_MODIFY_STATE,FALSE,(prefix+L"Ready").c_str());
    HANDLE stop=OpenEventW(SYNCHRONIZE,FALSE,(prefix+L"Stop").c_str());
    if(!ready || !stop)return 3;
    SetEvent(ready);
    DWORD result=WaitForSingleObject(stop,30000);
    CloseHandle(ready);CloseHandle(stop);
    return result==WAIT_OBJECT_0?0:4;
}
