#pragma once
#include <windows.h>
#include <cstdint>

namespace smt {
struct InjectionResult {
    bool completed=false;
    DWORD loader_error=0;
    DWORD initialization_status=0xffffffff;
    DWORD pending_thread=0;
    std::uintptr_t module_base=0;
};
// Caller owns target authorization and executable verification. Never launches it.
// On timeout the remote argument is retained, since the thread may still use it.
InjectionResult inject(DWORD pid,const wchar_t* dll,const char* exported_init,
                       const void* config,SIZE_T config_bytes);
}
