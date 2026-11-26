#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "build_guard.hpp"
#include "smt_api.hpp"
#include "task_trace.hpp"
#include <cstdio>
#include <cstring>

int wmain(int argc,wchar_t** argv) {
    if(argc!=2) return 2;
    char hash[65];
    if(!smt::sha256_memory("abc",3,hash) || std::strcmp(hash,"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad")) return 3;
    if(!smt::sha256_memory("",0,hash) || std::strcmp(hash,"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855")) return 4;
    HMODULE dll=LoadLibraryExW(argv[1],nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if(!dll) { std::printf("LoadLibrary error %lu\n",GetLastError()); return 5; }
    auto init=reinterpret_cast<DWORD(WINAPI*)(void*)>(GetProcAddress(dll,"SMT_Initialize"));
    auto active=reinterpret_cast<DWORD(WINAPI*)(void*)>(GetProcAddress(dll,"SMT_ActiveFeatures"));
    if(!init || !active) return 6;
    // No feature active: the export answers 0 and writes a zero 64-bit mask over whatever the caller's held.
    auto features=[active](void*) { std::uint64_t mask=~0ull; return active(&mask) || mask || active(nullptr); };
    smt::StartConfig config;
    if(init(nullptr)!=smt::invalid_config) return 7;
    config.features=0x80000000;
    if(init(&config)!=smt::invalid_config) return 8;
    // The 64-bit mask: an unknown bit of the high half is refused, not truncated away.
    static_assert(!(smt::all_features&(1ull<<63)));
    config.features=1ull<<63;
    if(init(&config)!=smt::invalid_config) return 21;
    config.features=(1ull<<63)|smt::byte_compare;
    if(init(&config)!=smt::invalid_config) return 22;
    // A loader built around the retired 32-bit layout (size 16, features 3) is refused by its size alone: read as
    // the current layout these bytes would be a valid request.
    const std::uint32_t retired[6]={smt::api_magic,smt::retired_start_config_size,3,0,0,0};
    if(init(const_cast<std::uint32_t*>(retired))!=smt::invalid_config) return 23;
    config=smt::StartConfig{};config.features=3;config.size=sizeof(config)+8;
    if(init(&config)!=smt::invalid_config) return 24;
    config.size=sizeof(config);config.magic^=1;
    if(init(&config)!=smt::invalid_config) return 25;
    config.magic=smt::api_magic;config.reserved=1;
    if(init(&config)!=smt::invalid_config) return 26;
    config.reserved=0;
    config.features=3;
    if(init(&config)!=smt::unsupported_build || features(nullptr)!=0) return 9;
    if(init(&config)!=smt::unsupported_build) return 10;
    config.features=smt::task_context;
    if(init(&config)!=smt::unsupported_build || features(nullptr)!=0) return 11;
    config.economic_maximum_chunk=1;
    if(init(&config)!=smt::invalid_config) return 12;
    config.features=smt::all_features;config.economic_maximum_chunk=1025;
    if(init(&config)!=smt::invalid_config) return 13;
    config.economic_maximum_chunk=1024;
    if(init(&config)!=smt::unsupported_build || features(nullptr)!=0) return 14;
    config.features=smt::task_trace;config.economic_maximum_chunk=0;
    if(init(&config)!=smt::unsupported_build || features(nullptr)!=0) return 15;
    auto* trace=reinterpret_cast<smt::TraceBuffer*>(GetProcAddress(dll,"SMT_TraceData"));
    if(!trace || trace->header.initialized!=0 || trace->header.claimed!=0) return 16;
    config.features=smt::modifier_scratch;
    if(init(&config)!=smt::unsupported_build || features(nullptr)!=0) return 17;
    config.economic_maximum_chunk=1;
    if(init(&config)!=smt::invalid_config) return 18;
    config.features=smt::resource_scale;config.economic_maximum_chunk=0;
    if(init(&config)!=smt::unsupported_build || features(nullptr)!=0) return 19;
    config.economic_maximum_chunk=1;
    if(init(&config)!=smt::invalid_config) return 20;
    FreeLibrary(dll);
    std::puts("PASS: SHA-256 vectors, invalid configuration rejection (unknown high bits, other struct sizes, wrong magic), unsupported host refusal, zero active hooks.");
}
