#include "build_guard.hpp"
#include <bcrypt.h>
#include <cstring>
#include <algorithm>

namespace smt {
struct Hash {
    BCRYPT_ALG_HANDLE algorithm=nullptr;
    BCRYPT_HASH_HANDLE hash=nullptr;
    bool begin() noexcept {
        return BCryptOpenAlgorithmProvider(&algorithm,BCRYPT_SHA256_ALGORITHM,nullptr,0)>=0 &&
               BCryptCreateHash(algorithm,&hash,nullptr,0,nullptr,0,0)>=0;
    }
    bool add(const void* bytes, ULONG count) noexcept {
        return BCryptHashData(hash,(PUCHAR)bytes,count,0)>=0;
    }
    bool finish(char (&hex)[65]) noexcept {
        unsigned char digest[32];
        if(BCryptFinishHash(hash,digest,32,0)<0) return false;
        constexpr char alphabet[]="0123456789abcdef";
        for(unsigned i=0;i<32;++i) { hex[2*i]=alphabet[digest[i]>>4]; hex[2*i+1]=alphabet[digest[i]&15]; }
        hex[64]=0; return true;
    }
    ~Hash() { if(hash) BCryptDestroyHash(hash); if(algorithm) BCryptCloseAlgorithmProvider(algorithm,0); }
};
bool sha256_memory(const void* bytes, std::size_t size, char (&hex)[65]) noexcept {
    Hash h; if(!h.begin()) return false;
    auto* cursor=static_cast<const unsigned char*>(bytes);
    while(size) {
        ULONG amount=static_cast<ULONG>(std::min(size,std::size_t(1048576)));
        if(!h.add(cursor,amount)) return false;
        cursor+=amount; size-=amount;
    }
    return h.finish(hex);
}
bool sha256_file(const wchar_t* path, char (&hex)[65]) noexcept {
    HANDLE file=CreateFileW(path,GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(file==INVALID_HANDLE_VALUE) return false;
    Hash h;
    bool ok=h.begin();
    unsigned char buffer[65536];
    while(ok) {
        DWORD bytes=0;
        if(!ReadFile(file,buffer,sizeof(buffer),&bytes,nullptr)) { ok=false; break; }
        if(!bytes) break;
        ok=h.add(buffer,bytes);
    }
    if(ok) ok=h.finish(hex);
    CloseHandle(file); return ok;
}
namespace {
// The executable's hash, kept for the start report (host_sha256) whether a manifest knows it or not.
char host_hex[65]={};
const BuildAdapter* look_up_host() noexcept {
    wchar_t path[32768];
    DWORD n=GetModuleFileNameW(nullptr,path,32768);
    if(!n || n>=32768) return nullptr;
    char hex[65];
    if(!sha256_file(path,hex)) return nullptr;
    std::memcpy(host_hex,hex,sizeof(host_hex));
    const BuildAdapter* build=find_build(hex);
    if(!build) return nullptr;
    auto* base=reinterpret_cast<const unsigned char*>(GetModuleHandleW(nullptr));
    auto* dos=reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if(dos->e_magic!=IMAGE_DOS_SIGNATURE || dos->e_lfanew<=0 || dos->e_lfanew>4096) return nullptr;
    auto* nt=reinterpret_cast<const IMAGE_NT_HEADERS64*>(base+dos->e_lfanew);
    const bool identical=nt->Signature==IMAGE_NT_SIGNATURE && nt->FileHeader.Machine==IMAGE_FILE_MACHINE_AMD64 &&
                         nt->OptionalHeader.SizeOfImage==build->image_size && nt->FileHeader.TimeDateStamp==build->image_timestamp;
    return identical?build:nullptr;
}
}
// The executable does not change while the process runs, so its hash is taken once.
const BuildAdapter* supported_host() noexcept {
    static const BuildAdapter* const host=look_up_host();
    return host;
}
const char* host_sha256() noexcept {
    supported_host();  // takes the hash once, on first use
    return host_hex;
}
bool executable_range(const void* address,std::size_t size) noexcept {
    MEMORY_BASIC_INFORMATION info{};
    if(!VirtualQuery(address,&info,sizeof(info)) || info.State!=MEM_COMMIT) return false;
    if(info.Protect & (PAGE_GUARD|PAGE_NOACCESS)) return false;
    if(!(info.Protect & (PAGE_EXECUTE_READ|PAGE_EXECUTE_READWRITE|PAGE_EXECUTE_WRITECOPY))) return false;
    auto begin=reinterpret_cast<std::uintptr_t>(address);
    return size<=info.RegionSize && begin-reinterpret_cast<std::uintptr_t>(info.BaseAddress)<=info.RegionSize-size;
}
FailureNote failure_note=nullptr;
bool expected_code(const void* address,std::size_t size,const char* digest) noexcept {
    if(!executable_range(address,size)) {
        note_failure("reviewed code",address,"it is not executable memory of the reviewed size");
        return false;
    }
    char hex[65];
    if(sha256_memory(address,size,hex) && std::strcmp(hex,digest)==0) return true;
    note_failure("reviewed code",address,"its bytes differ from the reviewed ones (a game update, or a feature wrote "
                 "into it before this check)");
    return false;
}
}
