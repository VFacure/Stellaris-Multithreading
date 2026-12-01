// The loader's start finder (src/loader/game_start.hpp; an earlier change, backlog I10) on the real game's start-up bytes.
//
// Usage: game_start_test.exe <build-id> <loader_start.bin>
// The fixture (tools/loader_start.py --fixture) holds the executable's headers, its entry stub, the common main's window
// and WinMain's first bytes, each at its RVA. They are put back into an empty image of the executable's size, as Windows
// maps it, and the finder must answer the WinMain the tool decoded. Then each rule it relies on is broken once, and each
// break must make it answer 0 (start nothing).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "loader/game_start.hpp"
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

static int failures=0;
static void check(bool ok,const std::string& why){ if(!ok){ std::fprintf(stderr,"FAIL: %s\n",why.c_str()); ++failures; } }

struct Chunk { std::uint32_t rva; std::vector<unsigned char> bytes; };
struct Fixture { std::uint32_t image_size=0, winmain=0; std::vector<Chunk> chunks; };

static bool read_fixture(const char* path,Fixture& f) {
    FILE* in=std::fopen(path,"rb");
    if(!in) return false;
    char magic[8];
    std::uint32_t count=0;
    bool ok=std::fread(magic,1,8,in)==8 && !std::memcmp(magic,"SMTGST01",8) && std::fread(&f.image_size,4,1,in)==1 &&
            std::fread(&f.winmain,4,1,in)==1 && std::fread(&count,4,1,in)==1 && count<=16;
    for(std::uint32_t i=0;ok && i<count;++i) {
        Chunk c; std::uint32_t size=0;
        ok=std::fread(&c.rva,4,1,in)==1 && std::fread(&size,4,1,in)==1 && size<=0x10000;
        c.bytes.resize(size);
        ok=ok && std::fread(c.bytes.data(),1,size,in)==size && static_cast<std::uint64_t>(c.rva)+size<=f.image_size;
        f.chunks.push_back(std::move(c));
    }
    ok=ok && std::fgetc(in)==EOF;
    std::fclose(in);
    return ok;
}

struct Image {
    unsigned char* base=nullptr; std::uint32_t size=0;
    explicit Image(const Fixture& f):size(f.image_size) {
        base=static_cast<unsigned char*>(VirtualAlloc(nullptr,size,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));
        if(base) for(const auto& c:f.chunks) std::memcpy(base+c.rva,c.bytes.data(),c.bytes.size());
    }
    ~Image() { if(base) VirtualFree(base,0,MEM_RELEASE); }
    Image(const Image&)=delete;
    std::uint32_t find() const { return smt::find_game_main(base,size); }
    IMAGE_NT_HEADERS64* nt() const {
        return reinterpret_cast<IMAGE_NT_HEADERS64*>(base+reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    }
    std::uint32_t entry() const { return nt()->OptionalHeader.AddressOfEntryPoint; }
    std::uint32_t common() const { std::int32_t rel; std::memcpy(&rel,base+entry()+14,4); return entry()+18+rel; }
    // The offset of the one lea rcx,[__ImageBase] in the common main's window.
    std::uint32_t lea() const {
        for(std::uint32_t i=0;i+12<=smt::game_start_window;++i) {
            const unsigned char* at=base+common()+i;
            std::int32_t rel; std::memcpy(&rel,at+3,4);
            if(at[0]==0x48 && at[1]==0x8d && at[2]==0x0d && at[7]==0xe8 && static_cast<std::int64_t>(common()+i+7)+rel==0) return i;
        }
        return ~0u;
    }
};

int main(int argc,char** argv) {
    if(argc!=3) { std::fprintf(stderr,"usage: game_start_test <build-id> <loader_start.bin>\n"); return 2; }
    Fixture fixture;
    if(!read_fixture(argv[2],fixture)) { std::fprintf(stderr,"FAIL: the fixture %s cannot be read\n",argv[2]); return 1; }
    check(std::string(argv[1])!="4_6_0_6b23d65a" || fixture.winmain==0x221efa0,"4.6.0's WinMain is at 0x221efa0 (the tool decoded "+
          std::to_string(fixture.winmain)+")");
    {
        Image image(fixture);
        check(image.base!=nullptr,"an empty image of the executable's size");
        if(!image.base) return 1;
        check(image.find()==fixture.winmain,"the finder answers the game's WinMain");
        check(image.lea()!=~0u,"the common main holds the lea of the image base");
    }
    // Each break of a rule answers 0.
    struct Break { const char* why; void (*apply)(Image&); };
    const Break breaks[]={
        {"an entry stub whose jmp is another instruction",[](Image& i){ i.base[i.entry()+13]=0xeb; }},
        {"an entry stub without its sub rsp",[](Image& i){ i.base[i.entry()+3]=0x38; }},
        {"a lea that does not land on the image base",[](Image& i){ i.base[i.common()+i.lea()+3]^=0x10; }},
        {"a lea not directly followed by a call",[](Image& i){ i.base[i.common()+i.lea()+7]=0x90; }},
        {"a second lea of the image base with a call in the window",[](Image& i){
            // The same 12 bytes again, 0x20 further on, re-aimed so the lea still lands on the image base.
            const std::uint32_t from=i.common()+i.lea(),to=from+0x20;
            std::memcpy(i.base+to,i.base+from,12);
            std::int32_t rel; std::memcpy(&rel,i.base+to+3,4); rel-=0x20; std::memcpy(i.base+to+3,&rel,4);
        }},
        {"a WinMain outside every code section",[](Image& i){
            const std::uint32_t at=i.common()+i.lea()+8;
            std::int32_t rel; std::memcpy(&rel,i.base+at,4);
            rel=static_cast<std::int32_t>(i.size-0x10)-static_cast<std::int32_t>(at+4);   // the last bytes of the image
            std::memcpy(i.base+at,&rel,4);
        }},
        {"a common main in a section that is not code",[](Image& i){
            auto* section=IMAGE_FIRST_SECTION(i.nt());
            for(unsigned k=0;k<i.nt()->FileHeader.NumberOfSections;++k,++section)
                if(i.common()>=section->VirtualAddress && i.common()<section->VirtualAddress+section->Misc.VirtualSize)
                    section->Characteristics&=~static_cast<DWORD>(IMAGE_SCN_MEM_EXECUTE|IMAGE_SCN_CNT_CODE);
        }},
        {"an image cut short before the headers end",[](Image& i){ i.size=0x100; }},
    };
    unsigned caught=0;
    for(const auto& b:breaks) {
        Image image(fixture);
        if(!image.base) { check(false,"an empty image for a break"); continue; }
        b.apply(image);
        const bool answered_zero=image.find()==0;
        check(answered_zero,std::string("the finder answers 0 for ")+b.why);
        caught+=answered_zero;
    }
    check(caught==sizeof(breaks)/sizeof(breaks[0]),"every break is caught");
    if(failures) return 1;
    std::printf("game start: the finder answers WinMain 0x%x on %s; %u of %u breaks answer 0\n",fixture.winmain,argv[1],caught,
                static_cast<unsigned>(sizeof(breaks)/sizeof(breaks[0])));
    return 0;
}
