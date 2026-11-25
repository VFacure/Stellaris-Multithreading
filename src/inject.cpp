#define WIN32_LEAN_AND_MEAN
#include "inject.hpp"
#include <tlhelp32.h>
#include <string>
#include <cwchar>

namespace smt {
struct Handle {
    HANDLE value=nullptr;
    explicit Handle(HANDLE h=nullptr):value(h){}
    ~Handle(){if(value && value!=INVALID_HANDLE_VALUE)CloseHandle(value);}
    Handle(const Handle&)=delete;
};
static std::wstring filename(const wchar_t* path) {
    const wchar_t* a=std::wcsrchr(path,L'\\'); const wchar_t* b=std::wcsrchr(path,L'/');
    const wchar_t* slash=a; if(b && (!a || b>a))slash=b;
    return slash?slash+1:path;
}
static std::uintptr_t module(DWORD pid,const wchar_t* name,DWORD* size=nullptr) {
    HANDLE raw=INVALID_HANDLE_VALUE;
    for(unsigned i=0;i<3;++i) {
        raw=CreateToolhelp32Snapshot(TH32CS_SNAPMODULE,pid);
        if(raw!=INVALID_HANDLE_VALUE || GetLastError()!=ERROR_BAD_LENGTH)break;
    }
    Handle snap(raw);
    if(raw==INVALID_HANDLE_VALUE)return 0;
    MODULEENTRY32W row{}; row.dwSize=sizeof(row);
    if(Module32FirstW(raw,&row))do {
        if(_wcsicmp(row.szModule,name)==0) {
            if(size)*size=row.modBaseSize;
            return reinterpret_cast<std::uintptr_t>(row.modBaseAddr);
        }
    }while(Module32NextW(raw,&row));
    return 0;
}
static bool run(HANDLE process,std::uintptr_t entry,void* argument,DWORD& exit,DWORD& pending,DWORD& error) {
    DWORD tid=0;
    Handle thread(CreateRemoteThread(process,nullptr,0,reinterpret_cast<LPTHREAD_START_ROUTINE>(entry),argument,0,&tid));
    if(!thread.value){error=GetLastError();return false;}
    DWORD wait=WaitForSingleObject(thread.value,10000);
    if(wait!=WAIT_OBJECT_0){pending=tid;error=wait==WAIT_TIMEOUT?WAIT_TIMEOUT:GetLastError();return false;}
    if(!GetExitCodeThread(thread.value,&exit)){error=GetLastError();return false;}
    return true;
}
InjectionResult inject(DWORD pid,const wchar_t* dll,const char* exported_init,const void* config,SIZE_T config_bytes) {
    InjectionResult result;
    Handle process(OpenProcess(PROCESS_CREATE_THREAD|PROCESS_QUERY_INFORMATION|PROCESS_VM_OPERATION|PROCESS_VM_WRITE|PROCESS_VM_READ|SYNCHRONIZE,FALSE,pid));
    if(!process.value){result.loader_error=GetLastError();return result;}
    USHORT target_machine=0,native_machine=0;
    auto machine_query=reinterpret_cast<BOOL(WINAPI*)(HANDLE,USHORT*,USHORT*)>(
        GetProcAddress(GetModuleHandleW(L"kernel32.dll"),"IsWow64Process2"));
    if(!machine_query || !machine_query(process.value,&target_machine,&native_machine) ||
       target_machine!=IMAGE_FILE_MACHINE_UNKNOWN || native_machine!=IMAGE_FILE_MACHINE_AMD64) {
        result.loader_error=ERROR_BAD_EXE_FORMAT;return result;
    }
    auto dll_name=filename(dll);
    if(module(pid,dll_name.c_str())){result.loader_error=ERROR_ALREADY_EXISTS;return result;}
    // Resolve forwarded LoadLibraryW to its actual local containing module, then
    // relocate that RVA against the target module. Never assume identical ASLR.
    void* load=reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"),"LoadLibraryW"));
    MEMORY_BASIC_INFORMATION info{};
    wchar_t containing[32768];
    if(!load || !VirtualQuery(load,&info,sizeof(info)) ||
       !GetModuleFileNameW(static_cast<HMODULE>(info.AllocationBase),containing,32768)) {
        result.loader_error=ERROR_PROC_NOT_FOUND;return result;
    }
    auto offset=reinterpret_cast<std::uintptr_t>(load)-reinterpret_cast<std::uintptr_t>(info.AllocationBase);
    DWORD remote_size=0;
    auto remote_module=module(pid,filename(containing).c_str(),&remote_size);
    if(!remote_module || offset>=remote_size){result.loader_error=ERROR_MOD_NOT_FOUND;return result;}
    // Map only to inspect the export; DllMain and dependencies are not executed.
    HMODULE mapped=LoadLibraryExW(dll,nullptr,DONT_RESOLVE_DLL_REFERENCES);
    if(!mapped){result.loader_error=GetLastError();return result;}
    auto init=GetProcAddress(mapped,exported_init);
    auto* dos=reinterpret_cast<IMAGE_DOS_HEADER*>(mapped);
    auto* nt=reinterpret_cast<IMAGE_NT_HEADERS64*>(reinterpret_cast<unsigned char*>(mapped)+dos->e_lfanew);
    auto init_rva=reinterpret_cast<std::uintptr_t>(init)-reinterpret_cast<std::uintptr_t>(mapped);
    bool valid=init && nt->FileHeader.Machine==IMAGE_FILE_MACHINE_AMD64 && init_rva<nt->OptionalHeader.SizeOfImage;
    FreeLibrary(mapped);
    if(!valid){result.loader_error=ERROR_PROC_NOT_FOUND;return result;}
    SIZE_T path_bytes=(std::wcslen(dll)+1)*sizeof(wchar_t);
    void* remote_path=VirtualAllocEx(process.value,nullptr,path_bytes,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE);
    if(!remote_path){result.loader_error=GetLastError();return result;}
    SIZE_T written=0;
    if(!WriteProcessMemory(process.value,remote_path,dll,path_bytes,&written) || written!=path_bytes) {
        result.loader_error=GetLastError();VirtualFreeEx(process.value,remote_path,0,MEM_RELEASE);return result;
    }
    DWORD exit=0;
    bool loaded=run(process.value,remote_module+offset,remote_path,exit,result.pending_thread,result.loader_error);
    if(!result.pending_thread)VirtualFreeEx(process.value,remote_path,0,MEM_RELEASE);
    if(!loaded)return result;
    // A remote thread's DWORD exit code truncates a 64-bit HMODULE. Enumerate it.
    result.module_base=module(pid,dll_name.c_str());
    if(!result.module_base){result.loader_error=ERROR_DLL_INIT_FAILED;return result;}
    void* remote_config=VirtualAllocEx(process.value,nullptr,config_bytes,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE);
    if(!remote_config){result.loader_error=GetLastError();return result;}
    if(!WriteProcessMemory(process.value,remote_config,config,config_bytes,&written) || written!=config_bytes) {
        result.loader_error=GetLastError();VirtualFreeEx(process.value,remote_config,0,MEM_RELEASE);return result;
    }
    result.completed=run(process.value,result.module_base+init_rva,remote_config,result.initialization_status,result.pending_thread,result.loader_error);
    if(!result.pending_thread)VirtualFreeEx(process.value,remote_config,0,MEM_RELEASE);
    return result;
}
}
