#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>

extern "C" __declspec(dllexport) DWORD WINAPI Fixture_Initialize(void* input) {
    if(!input)return 100;
    const auto* values=static_cast<const std::uint32_t*>(input);
    return values[0]==0x534d54 && values[1]==0x10203040 ? 12345 : 101;
}
BOOL WINAPI DllMain(HINSTANCE,DWORD,LPVOID){return TRUE;}
