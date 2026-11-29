#pragma once
// Where the loader starts the extension: the game's WinMain, found from the entry point.
//
// The game is built with Microsoft's static C runtime. Its entry point is the runtime's start-up stub,
//     sub rsp,28h ; call __security_init_cookie ; add rsp,28h ; jmp __scrt_common_main_seh
// and the common main sets up the runtime (the heap, the C++ static constructors, the command line) before it calls
//     lea rcx,[__ImageBase] ; call WinMain
// The `lea` of the image base, directly followed by a call, appears once in the common main. That call's target is
// WinMain, and when it runs the runtime is fully started: allocation works, and every routine of the game can be called.
// Starting before it is what crashed the game (backlog I10): the runtime's heap handle was still null, and the first
// allocation made by a feature as it started faulted inside RtlAllocateHeap.
//
// Every read stays inside the image and inside an executable section. Any other shape answers 0, and the loader then
// starts nothing.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>
#include <cstring>

namespace smt {
// How far into the common main the WinMain call may sit (it is at +0xfa in 4.6.0).
constexpr std::uint32_t game_start_window=0x400;
// The bytes the loader replaces at WinMain: jmp qword ptr [rip+0] ; dq target.
constexpr std::uint32_t game_start_jump_size=14;

namespace game_start_detail {
inline std::int32_t rel32(const unsigned char* at) noexcept { std::int32_t v; std::memcpy(&v,at,sizeof(v)); return v; }

// True when [rva, rva+size) lies inside one section that holds code.
inline bool executable(const IMAGE_NT_HEADERS64* nt, std::uint64_t rva, std::uint64_t size) noexcept {
    const auto* section=IMAGE_FIRST_SECTION(nt);
    for(unsigned i=0;i<nt->FileHeader.NumberOfSections;++i,++section) {
        const std::uint64_t start=section->VirtualAddress, end=start+section->Misc.VirtualSize;
        if(rva>=start && rva+size<=end) return (section->Characteristics&(IMAGE_SCN_MEM_EXECUTE|IMAGE_SCN_CNT_CODE))!=0;
    }
    return false;
}

// How many bytes from `rva` to the end of its section, when that section holds code; 0 otherwise.
inline std::uint64_t code_left(const IMAGE_NT_HEADERS64* nt, std::uint64_t rva) noexcept {
    const auto* section=IMAGE_FIRST_SECTION(nt);
    for(unsigned i=0;i<nt->FileHeader.NumberOfSections;++i,++section) {
        const std::uint64_t start=section->VirtualAddress, end=start+section->Misc.VirtualSize;
        if(rva>=start && rva<end) return (section->Characteristics&(IMAGE_SCN_MEM_EXECUTE|IMAGE_SCN_CNT_CODE))?end-rva:0;
    }
    return 0;
}
}

// The RVA of the game's WinMain, or 0 when the entry point and the common main do not have the shape above.
// `base` is the image as Windows mapped it; `mapped_size` is how many bytes from `base` may be read.
inline std::uint32_t find_game_main(const unsigned char* base, std::uint64_t mapped_size) noexcept {
    using namespace game_start_detail;
    if(!base || mapped_size<sizeof(IMAGE_DOS_HEADER)) return 0;
    const auto* dos=reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if(dos->e_magic!=IMAGE_DOS_SIGNATURE || dos->e_lfanew<=0 || static_cast<std::uint64_t>(dos->e_lfanew)+sizeof(IMAGE_NT_HEADERS64)>mapped_size)
        return 0;
    const auto* nt=reinterpret_cast<const IMAGE_NT_HEADERS64*>(base+dos->e_lfanew);
    if(nt->Signature!=IMAGE_NT_SIGNATURE || nt->FileHeader.Machine!=IMAGE_FILE_MACHINE_AMD64 ||
       nt->OptionalHeader.Magic!=IMAGE_NT_OPTIONAL_HDR64_MAGIC) return 0;
    const std::uint64_t image=nt->OptionalHeader.SizeOfImage<mapped_size?nt->OptionalHeader.SizeOfImage:mapped_size;
    const std::uint64_t headers_end=static_cast<std::uint64_t>(dos->e_lfanew)+offsetof(IMAGE_NT_HEADERS64,OptionalHeader)+
                                    nt->FileHeader.SizeOfOptionalHeader+nt->FileHeader.NumberOfSections*sizeof(IMAGE_SECTION_HEADER);
    if(headers_end>image) return 0;

    // The start-up stub: 48 83 EC 28 | E8 rel32 | 48 83 C4 28 | E9 rel32.
    constexpr std::uint32_t stub_size=18;
    const std::uint64_t entry=nt->OptionalHeader.AddressOfEntryPoint;
    if(!entry || entry+stub_size>image || !executable(nt,entry,stub_size)) return 0;
    const unsigned char* stub=base+entry;
    static constexpr unsigned char sub_rsp[]={0x48,0x83,0xec,0x28}, add_rsp[]={0x48,0x83,0xc4,0x28};
    if(std::memcmp(stub,sub_rsp,4)!=0 || stub[4]!=0xe8 || std::memcmp(stub+9,add_rsp,4)!=0 || stub[13]!=0xe9) return 0;
    const std::int64_t common=static_cast<std::int64_t>(entry)+stub_size+rel32(stub+14);
    if(common<=0 || static_cast<std::uint64_t>(common)>=image) return 0;

    // The common main, up to the window or the end of its section: exactly one lea rcx,[rip+x] that lands on the
    // image base (48 8D 0D rel32), directly followed by a call (E8 rel32).
    std::uint64_t window=code_left(nt,static_cast<std::uint64_t>(common));
    if(window>game_start_window) window=game_start_window;
    if(static_cast<std::uint64_t>(common)+window>image) window=image-static_cast<std::uint64_t>(common);
    if(window<12) return 0;
    std::uint32_t found=0;
    unsigned matches=0;
    for(std::uint64_t i=0;i+12<=window;++i) {
        const unsigned char* at=base+common+i;
        if(at[0]!=0x48 || at[1]!=0x8d || at[2]!=0x0d || at[7]!=0xe8) continue;
        const std::int64_t lea_target=static_cast<std::int64_t>(common+i+7)+rel32(at+3);
        if(lea_target!=0) continue;
        const std::int64_t target=static_cast<std::int64_t>(common+i+12)+rel32(at+8);
        if(target<=0 || !executable(nt,static_cast<std::uint64_t>(target),game_start_jump_size)) return 0;
        found=static_cast<std::uint32_t>(target);
        ++matches;
    }
    return matches==1?found:0;
}
}
