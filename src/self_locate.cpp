// Self-location at start (self_locate.hpp). The same rules, in the same order, as tools/self_locate.py's `locate`:
// that file explains each rule and is the reference the tests compare this one with.
#include "self_locate.hpp"
#include "build_guard.hpp"
#include "adapters/self_locate.generated.hpp"
#include <windows.h>
#include <algorithm>
#include <array>
#include <climits>
#include <cstdio>
#include <cstring>
#include <memory>
#include <tuple>
#include <map>
#include <optional>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <vector>
// Phase timings on stderr when built with -DSMT_SELF_LOCATE_PROFILE (tests/self_locate_test.cpp, by hand); nothing
// otherwise.
#ifdef SMT_SELF_LOCATE_PROFILE
#include <chrono>
static double prof_ms(){ using namespace std::chrono; static auto t0=steady_clock::now(); return duration<double,std::milli>(steady_clock::now()-t0).count(); }
#define PROF(x) std::fprintf(stderr,"%8.1f ms %s%c",prof_ms(),x,10)
#else
#define PROF(x) ((void)0)
#endif

namespace smt::self_locate {
namespace {
constexpr std::uint64_t fnv_offset=0xcbf29ce484222325ull, fnv_prime=0x100000001b3ull;
constexpr std::size_t prefix_bytes=16;
constexpr std::size_t reverse_limit=64;
constexpr int max_rounds=12;

std::uint64_t fnv64(const unsigned char* data, std::size_t size, std::uint64_t h=fnv_offset) noexcept {
    for(std::size_t i=0;i<size;++i) h=(h^data[i])*fnv_prime;
    return h;
}

struct Section { std::uint32_t va, size, raw; bool code; };

// The mapped image's facts: sections, unwind ranges, the pointers its base relocations list, RTTI vtables.
struct View {
    const unsigned char* base=nullptr;
    std::uint32_t size=0, timestamp=0;
    std::vector<Section> sections;
    using Pair=std::pair<std::uint32_t,std::uint32_t>;
    std::vector<Pair> ranges;          // unwind ranges (start, end), sorted, distinct
    std::vector<Pair> len_starts;      // (length, start), sorted
    std::vector<Pair> pointers;        // (slot, value): the 64-bit pointers the base relocations list, sorted by slot
    std::vector<Pair> value_slots;     // (value, slot), sorted

    // The end of the last range that starts at `start` (the reference keeps the last of equal starts).
    std::optional<std::uint32_t> range_end_of(std::uint32_t start) const noexcept {
        auto it=std::upper_bound(ranges.begin(),ranges.end(),Pair{start,0xffffffffu});
        if(it==ranges.begin() || (--it)->first!=start) return std::nullopt;
        return it->second;
    }
    // The starts of the ranges `length` long, in address order.
    std::pair<std::vector<Pair>::const_iterator,std::vector<Pair>::const_iterator> starts_of_length(std::uint32_t length) const noexcept {
        return {std::lower_bound(len_starts.begin(),len_starts.end(),Pair{length,0}),
                std::upper_bound(len_starts.begin(),len_starts.end(),Pair{length,0xffffffffu})};
    }
    std::optional<std::uint32_t> pointer(std::uint32_t slot) const noexcept {
        auto it=std::lower_bound(pointers.begin(),pointers.end(),Pair{slot,0});
        if(it==pointers.end() || it->first!=slot) return std::nullopt;
        return it->second;
    }
    // How many slots hold `value`; the first of them in `*first`.
    std::size_t slots_holding(std::uint32_t value, std::uint32_t* first) const noexcept {
        auto lo=std::lower_bound(value_slots.begin(),value_slots.end(),Pair{value,0});
        auto hi=std::upper_bound(value_slots.begin(),value_slots.end(),Pair{value,0xffffffffu});
        if(lo!=hi && first) *first=lo->second;
        return static_cast<std::size_t>(hi-lo);
    }
    std::optional<std::unordered_map<std::uint64_t,std::uint32_t>> vtables_;
    std::vector<std::uint32_t> vtable_addresses_;

    bool read(std::int64_t rva, std::size_t n, const unsigned char** out) const noexcept {
        if(rva<0 || static_cast<std::uint64_t>(rva)+n>size) return false;
        *out=base+rva; return true;
    }
    bool in_data(std::int64_t rva) const noexcept {
        for(const auto& s:sections) if(!s.code && rva>=s.va && rva<static_cast<std::int64_t>(s.va)+s.size) return true;
        return false;
    }
    bool parse(const unsigned char* image) noexcept {
        base=image;
        auto* dos=reinterpret_cast<const IMAGE_DOS_HEADER*>(image);
        if(dos->e_magic!=IMAGE_DOS_SIGNATURE || dos->e_lfanew<=0 || dos->e_lfanew>4096) return false;
        auto* nt=reinterpret_cast<const IMAGE_NT_HEADERS64*>(image+dos->e_lfanew);
        if(nt->Signature!=IMAGE_NT_SIGNATURE || nt->FileHeader.Machine!=IMAGE_FILE_MACHINE_AMD64) return false;
        size=nt->OptionalHeader.SizeOfImage;
        timestamp=nt->FileHeader.TimeDateStamp;
        auto* section=IMAGE_FIRST_SECTION(nt);
        for(unsigned i=0;i<nt->FileHeader.NumberOfSections;++i) {
            const auto& s=section[i];
            // The bytes a scan reads: the file's raw data, within the pages the section maps.
            const std::uint32_t mapped=(std::max<std::uint32_t>(s.Misc.VirtualSize,s.SizeOfRawData)+0xfff)&~0xfffu;
            sections.push_back({s.VirtualAddress,std::max<std::uint32_t>(s.Misc.VirtualSize,s.SizeOfRawData),
                                std::min<std::uint32_t>(s.SizeOfRawData,mapped),(s.Characteristics&IMAGE_SCN_MEM_EXECUTE)!=0});
        }
        const auto& exceptions=nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
        const unsigned char* p=nullptr;
        if(!read(exceptions.VirtualAddress,exceptions.Size,&p)) return false;
        ranges.reserve(exceptions.Size/12);
        for(std::uint32_t k=0;k+12<=exceptions.Size;k+=12) {
            std::uint32_t b,e; std::memcpy(&b,p+k,4); std::memcpy(&e,p+k+4,4);
            ranges.push_back({b,e});
        }
        std::sort(ranges.begin(),ranges.end());
        ranges.erase(std::unique(ranges.begin(),ranges.end()),ranges.end());
        len_starts.reserve(ranges.size());
        for(const auto& [b,e]:ranges) len_starts.push_back({e-b,b});
        std::sort(len_starts.begin(),len_starts.end());
        const auto& relocs=nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
        if(!read(relocs.VirtualAddress,relocs.Size,&p)) return false;
        for(std::uint32_t o=0;o+8<=relocs.Size;) {
            std::uint32_t page,block; std::memcpy(&page,p+o,4); std::memcpy(&block,p+o+4,4);
            if(block<8) break;
            for(std::uint32_t k=8;k+2<=block;k+=2) {
                std::uint16_t entry; std::memcpy(&entry,p+o+k,2);
                if((entry>>12)!=IMAGE_REL_BASED_DIR64) continue;
                const std::uint32_t slot=page+(entry&0xfff);
                const unsigned char* q=nullptr;
                if(!read(slot,8,&q)) continue;
                std::uint64_t value; std::memcpy(&value,q,8);
                const std::int64_t rva=static_cast<std::int64_t>(value-reinterpret_cast<std::uintptr_t>(base));
                if(rva>=0 && rva<size) pointers.push_back({slot,static_cast<std::uint32_t>(rva)});
            }
            o+=block;
        }
        // One entry a slot (a slot listed twice holds one value).
        std::stable_sort(pointers.begin(),pointers.end(),[](const Pair& a,const Pair& b) { return a.first<b.first; });
        pointers.erase(std::unique(pointers.begin(),pointers.end(),[](const Pair& a,const Pair& b) { return a.first==b.first; }),
                       pointers.end());
        value_slots.reserve(pointers.size());
        for(const auto& [slot,value]:pointers) value_slots.push_back({value,slot});
        std::sort(value_slots.begin(),value_slots.end());
        return true;
    }
    // fnv64 of the printable string at rva (4 bytes or more, in a data section), none for a build checksum.
    std::optional<std::uint64_t> string_hash(std::int64_t rva) const noexcept {
        if(!in_data(rva)) return std::nullopt;
        const unsigned char* p=nullptr;
        std::size_t n=0;
        while(n<256 && read(rva+n,1,&p) && *p) ++n;
        if(!read(rva,n,&p) || n<4) return std::nullopt;
        bool hex_only=n==32 || n==40 || n==64;
        for(std::size_t i=0;i<n;++i) {
            if(p[i]<32 || p[i]>126) return std::nullopt;
            if(!((p[i]>='0' && p[i]<='9') || (p[i]>='a' && p[i]<='f'))) hex_only=false;
        }
        if(hex_only) return std::nullopt;
        const unsigned char nul=0;
        return fnv64(&nul,1,fnv64(p,n));
    }
    bool is_locator(std::uint32_t col) const noexcept {
        const unsigned char* q=nullptr;
        if(!read(col,24,&q)) return false;
        std::uint32_t signature,own; std::memcpy(&signature,q,4); std::memcpy(&own,q+20,4);
        return signature==1 && own==col;
    }
    bool is_locator_slot(std::uint32_t slot) const noexcept {
        auto value=pointer(slot);
        return value && is_locator(*value);
    }
    const std::unordered_map<std::uint64_t,std::uint32_t>& vtables() {
        if(vtables_) return *vtables_;
        PROF("  vtables start");
        std::unordered_map<std::uint64_t,std::vector<std::uint32_t>> found;
        for(const auto& [slot,col]:pointers) {
            const unsigned char* q=nullptr;
            if(!read(col,24,&q)) continue;
            std::uint32_t signature,offset,cd,td,own;
            std::memcpy(&signature,q,4); std::memcpy(&offset,q+4,4); std::memcpy(&cd,q+8,4); std::memcpy(&td,q+12,4);
            std::memcpy(&own,q+20,4);
            if(signature!=1 || own!=col) continue;
            const unsigned char* name=nullptr;
            std::size_t n=0;
            while(n<256 && read(static_cast<std::int64_t>(td)+16+n,1,&name) && *name) ++n;
            if(!read(static_cast<std::int64_t>(td)+16,n,&name) || n<3 || std::memcmp(name,".?A",3)) continue;
            unsigned char tail[8]; std::memcpy(tail,&offset,4); std::memcpy(tail+4,&cd,4);
            found[fnv64(tail,8,fnv64(name,n))].push_back(slot+8);
        }
        vtables_.emplace();
        for(const auto& [k,v]:found) if(v.size()==1) (*vtables_)[k]=v[0];
        vtable_addresses_.reserve(vtables_->size());
        for(const auto& [k,vt]:*vtables_) vtable_addresses_.push_back(vt);
        std::sort(vtable_addresses_.begin(),vtable_addresses_.end());
        PROF("  vtables done");
        return *vtables_;
    }
    // The vtables' addresses, sorted.
    const std::vector<std::uint32_t>& vtable_addresses() {
        vtables();
        return vtable_addresses_;
    }
    template<class F> void each_code(F&& f) const {
        for(const auto& s:sections) if(s.code && s.raw>=8) f(s.va,base+s.va,s.raw);
    }
    static std::int32_t i32(const unsigned char* p) noexcept { std::int32_t v; std::memcpy(&v,p,4); return v; }
    // Every RIP-relative lea or mov (8d/8b, modrm mod 00 rm 101): (target, field rva), sorted: built once.
    std::vector<std::pair<std::uint32_t,std::uint32_t>> rip_targets_;
    bool rip_built_=false;
    // Every e8/e9 rel32 in the code: (target, field rva), sorted by target then field: built once.
    std::vector<std::pair<std::uint32_t,std::uint32_t>> branch_index_;
    bool branch_built_=false;
    void build_rip_targets() {
        if(rip_built_) return;
        rip_built_=true;
        PROF("  rip index start");
        each_code([&](std::uint32_t va,const unsigned char* a,std::uint32_t n) {
            for(std::uint32_t j=0;j+6<=n;++j) {
                if((a[j]!=0x8d && a[j]!=0x8b) || (a[j+1]&0xc7)!=0x05) continue;
                const std::int64_t t=static_cast<std::int64_t>(va)+j+6+i32(a+j+2);
                if(t>=0 && t<=0xffffffffll) rip_targets_.push_back({static_cast<std::uint32_t>(t),va+j+2});
            }
        });
        std::sort(rip_targets_.begin(),rip_targets_.end());
        PROF("  rip index done");
    }
    void build_branch_index() {
        if(branch_built_) return;
        branch_built_=true;
        each_code([&](std::uint32_t va,const unsigned char* a,std::uint32_t n) {
            for(std::uint32_t i=0;i+5<=n;++i) {
                if(a[i]!=0xe8 && a[i]!=0xe9) continue;
                const std::int64_t t=static_cast<std::int64_t>(va)+i+5+i32(a+i+1);
                if(t>=0 && t<=0xffffffffll) branch_index_.push_back({static_cast<std::uint32_t>(t),va+i+1});
            }
        });
        std::sort(branch_index_.begin(),branch_index_.end());
        PROF("  branch index done");
    }
    // Targets a RIP-relative lea or mov reaches, of those in `targets`.
    std::unordered_set<std::uint32_t> rip_referenced(const std::unordered_set<std::uint32_t>& targets) {
        build_rip_targets();
        std::unordered_set<std::uint32_t> found;
        for(std::uint32_t t:targets) {
            auto lo=std::lower_bound(rip_targets_.begin(),rip_targets_.end(),std::make_pair(t,std::uint32_t{0}));
            if(lo!=rip_targets_.end() && lo->first==t) found.insert(t);
        }
        return found;
    }
    // Every RIP-relative lea or mov reaching one of `targets`: target -> field rvas, in address order.
    std::unordered_map<std::uint32_t,std::vector<std::uint32_t>> rip_lea_fields_to(const std::unordered_set<std::uint32_t>& targets) {
        build_rip_targets();
        std::unordered_map<std::uint32_t,std::vector<std::uint32_t>> out;
        for(std::uint32_t t:targets) {
            auto lo=std::lower_bound(rip_targets_.begin(),rip_targets_.end(),std::make_pair(t,std::uint32_t{0}));
            for(auto it=lo;it!=rip_targets_.end() && it->first==t;++it) out[t].push_back(it->second);
        }
        return out;
    }
    // Every e8/e9 rel32 reaching one of `targets`: target -> field rvas, in address order.
    std::unordered_map<std::uint32_t,std::vector<std::uint32_t>> branch_sites(const std::unordered_set<std::uint32_t>& targets) {
        build_branch_index();
        std::unordered_map<std::uint32_t,std::vector<std::uint32_t>> out;
        for(std::uint32_t t:targets) {
            auto lo=std::lower_bound(branch_index_.begin(),branch_index_.end(),std::make_pair(t,std::uint32_t{0}));
            for(auto it=lo;it!=branch_index_.end() && it->first==t;++it) out[t].push_back(it->second);
        }
        return out;
    }
    // The strings in the data sections hashing to one of `hashes`: hash -> rvas.
    std::unordered_map<std::uint64_t,std::vector<std::uint32_t>> strings_with(const std::unordered_set<std::uint64_t>& hashes) const {
        std::unordered_map<std::uint64_t,std::vector<std::uint32_t>> out;
        for(const auto& s:sections) {
            if(s.code) continue;
            const unsigned char* a=base+s.va;
            std::uint32_t start=0;
            while(start<s.raw) {
                const void* nul=std::memchr(a+start,0,s.raw-start);
                if(!nul) break;
                const std::uint32_t end=static_cast<std::uint32_t>(static_cast<const unsigned char*>(nul)-a);
                if(end-start>=4 && end-start<256) {
                    const std::uint64_t h=fnv64(a+start,end-start+1);
                    if(hashes.count(h)) out[h].push_back(s.va+start);
                }
                start=end+1;
            }
        }
        return out;
    }
};
}

// Everything one match produced; the relocator and the start report read it.
struct Located {
    const Plan* plan=nullptr;
    View view;
    char exe_sha256[65]{};
    std::vector<std::optional<std::vector<std::uint32_t>>> candidates;
    std::unordered_map<std::uint32_t,std::uint32_t> located;      // fingerprint index -> new start
    std::vector<std::uint32_t> order;                            // acceptance order
    std::unordered_map<std::int64_t,std::int64_t> mapping;       // old -> new, after the final check
    std::unordered_set<std::int64_t> bad_targets;
    std::unordered_set<std::uint32_t> unusable;
    std::unordered_map<std::uint32_t,std::uint32_t> tls_map;     // old TLS offset -> new, every located routine agreeing
    std::vector<std::tuple<std::uint32_t,std::uint32_t,std::uint32_t>> spans;   // old begin, old end, new begin
    std::vector<bool> normalised;
    std::map<std::pair<std::uintptr_t,std::size_t>,std::array<char,65>> hashes;
    std::vector<RowOutcome> rows;
    mutable bool failed=false;
    bool all=false;

    std::optional<std::int64_t> resolve(std::int64_t v) const noexcept {
        auto it=std::upper_bound(spans.begin(),spans.end(),v,[](std::int64_t x,const auto& s) { return x<std::get<0>(s); });
        while(it!=spans.begin()) {
            --it;
            if(std::get<0>(*it)>v) continue;
            if(v<std::get<1>(*it)) return std::get<2>(*it)+(v-std::get<0>(*it));
            if(std::get<0>(*it)+0x100000<v) break;          // spans are routines: none reaches that far back
        }
        if(bad_targets.count(v)) return std::nullopt;
        auto m=mapping.find(v);
        if(m==mapping.end()) return std::nullopt;
        return m->second;
    }
};

namespace {
const Field& field_of(const Plan& plan, const Fingerprint& fp, std::uint32_t k) noexcept { return plan.fields[fp.field_begin+k]; }
bool is_target(const Field& f) noexcept { return f.kind<=static_cast<std::uint8_t>(Kind::abs); }
bool is_relative(const Field& f) noexcept { return f.kind==static_cast<std::uint8_t>(Kind::rip) || f.kind==static_cast<std::uint8_t>(Kind::branch); }

std::optional<std::int64_t> field_value(const View& v, std::int64_t start, const Field& f) noexcept {
    const unsigned char* p=nullptr;
    if(!v.read(start+f.offset,f.width,&p)) return std::nullopt;
    if(f.kind==static_cast<std::uint8_t>(Kind::abs)) {
        std::uint64_t x; std::memcpy(&x,p,8);
        return static_cast<std::int64_t>(x-reinterpret_cast<std::uintptr_t>(v.base));
    }
    std::int64_t value=0;
    if(is_relative(f)) {
        if(f.width==1) value=static_cast<std::int8_t>(p[0]);
        else { std::int32_t x; std::memcpy(&x,p,4); value=x; }
        return start+f.end+value;
    }
    std::uint32_t x=0; std::memcpy(&x,p,std::min<std::size_t>(f.width,4));
    return x;
}

// The offset of the first 16-byte block of the fingerprint's masked bytes that differs at `start`, or 0xffffffff.
std::uint32_t first_difference(const View& v, const Plan& plan, const Fingerprint& fp, std::int64_t start) {
    const unsigned char* p=nullptr;
    std::size_t have=fp.size;
    while(have && !v.read(start,have,&p)) have=have>16?have-16:0;
    if(have<fp.size) return static_cast<std::uint32_t>(have/16*16);
    std::vector<unsigned char> body(p,p+fp.size);
    for(std::uint32_t k=0;k<fp.field_count;++k) {
        const Field& f=field_of(plan,fp,k);
        if(f.offset+f.width<=fp.size) std::memset(body.data()+f.offset,0,f.width);
    }
    for(std::uint32_t at=0;at<fp.size;at+=16) {
        const auto h=static_cast<std::uint32_t>(fnv64(body.data()+at,std::min<std::size_t>(16,fp.size-at)));
        if(h!=plan.blocks[fp.block_begin+at/16]) return at;
    }
    return 0xffffffffu;
}

// True when the bytes at `start` equal the fingerprint's with its fields zeroed (quick hashes first, then SHA-256).
bool body_matches(const View& v, const Plan& plan, const Fingerprint& fp, std::int64_t start, std::vector<unsigned char>& buffer) {
    const unsigned char* p=nullptr;
    if(!v.read(start,fp.size,&p)) return false;
    // The first bytes first: most candidates differ there, before the whole body is copied.
    const std::size_t head=std::min<std::size_t>(prefix_bytes,fp.size);
    unsigned char prefix[prefix_bytes];
    std::memcpy(prefix,p,head);
    for(std::uint32_t k=0;k<fp.field_count;++k) {
        const Field& f=field_of(plan,fp,k);
        if(f.offset>=head) break;                                     // fields are in offset order
        std::memset(prefix+f.offset,0,std::min<std::size_t>(f.width,head-f.offset));
    }
    if(fnv64(prefix,head)!=fp.prefix) return false;
    buffer.assign(p,p+fp.size);
    for(std::uint32_t k=0;k<fp.field_count;++k) {
        const Field& f=field_of(plan,fp,k);
        if(f.offset+f.width<=fp.size) std::memset(buffer.data()+f.offset,0,f.width);
    }
    if(fnv64(buffer.data(),fp.size)!=fp.full) return false;
    char hex[65];
    return sha256_memory(buffer.data(),fp.size,hex) && std::strncmp(hex,fp.sha,32)==0;
}

class Matcher {
public:
    Matcher(const Plan& plan, Located& out) : plan_(plan), out_(out), v_(out.view) {}

    void run() {
        const auto n=plan_.fingerprint_count;
        out_.candidates.assign(n,std::nullopt);
        PROF("run start");
        for(std::uint32_t i=0;i<n;++i) index_of_[plan_.fingerprints[i].rva]=i;
        // Candidates: the ranges of the fingerprint's unwind length whose masked bytes hash the same.
        for(std::uint32_t i=0;i<n;++i) {
            const auto& fp=plan_.fingerprints[i];
            if(!fp.first_len) continue;
            std::vector<std::uint32_t> found;
            auto [lo,hi]=v_.starts_of_length(fp.first_len);
            for(auto it=lo;it!=hi;++it) if(body_matches(v_,plan_,fp,it->second,buffer_)) found.push_back(it->second);
            out_.candidates[i]=std::move(found);
        }
        PROF("candidates done");
        for(int round=0;round<max_rounds;++round) {
            bool progress=false;
            PROF("round");
            for(std::uint32_t i=0;i<n;++i) {
                const auto& c=out_.candidates[i];
                if(!is_located(i) && c && c->size()==1 && agrees(i,(*c)[0])) { accept(i,(*c)[0]); progress=true; }
            }
            PROF(" unique done");
            for(;;) {
                build_map();
                std::vector<std::pair<std::uint32_t,std::uint32_t>> settled;
                for(std::uint32_t i=0;i<n;++i) {
                    if(is_located(i)) continue;
                    if(auto s=settle(i)) settled.push_back({i,*s});
                }
                if(settled.empty()) break;
                for(const auto& [i,s]:settled) accept(i,s);
                progress=true;
            }
            PROF(" settle done");
            if(reverse()) progress=true;
            PROF(" reverse done");
            if(strings()) progress=true;
            PROF(" strings done");
            if(!progress) break;
        }
    }
    const std::unordered_map<std::int64_t,std::int64_t>& known() const noexcept { return known_; }

private:
    const Plan& plan_;
    Located& out_;
    View& v_;
    std::unordered_map<std::uint32_t,std::uint32_t> index_of_;
    std::unordered_map<std::int64_t,std::int64_t> known_;
    std::map<std::pair<std::uint32_t,std::uint32_t>,bool> start_cache_;
    std::vector<unsigned char> buffer_;

    bool is_located(std::uint32_t i) const noexcept { return out_.located.count(i)!=0; }
    void accept(std::uint32_t i, std::uint32_t start) { out_.located[i]=start; out_.order.push_back(i); }
    bool verify(std::uint32_t i, std::int64_t start) {
        const auto& fp=plan_.fingerprints[i];
        if(fp.first_len) {
            if(start<0 || start>0xffffffffll) return false;
            auto end=v_.range_end_of(static_cast<std::uint32_t>(start));
            if(!end || *end!=start+fp.first_len) return false;
        }
        return body_matches(v_,plan_,fp,start,buffer_);
    }
    bool agrees(std::uint32_t i, std::int64_t start) const {
        const auto& fp=plan_.fingerprints[i];
        for(std::uint32_t k=0;k<fp.field_count;++k) {
            const Field& f=field_of(plan_,fp,k);
            if(!is_target(f)) continue;
            auto now=field_value(v_,start,f);
            if(!now) return false;
            auto m=known_.find(f.value);
            if(m!=known_.end() && m->second!=*now) return false;
        }
        // The strings target fields reference, each read through its own field: one pass over the strings, not one per
        // field (a large routine holds tens of thousands of fields and thousands of strings).
        for(std::uint32_t s=0;s<fp.string_count;++s) {
            const auto& sh=plan_.strings[fp.string_begin+s];
            if(sh.field>=fp.field_count) continue;
            const Field& f=field_of(plan_,fp,sh.field);
            if(!is_target(f)) continue;
            auto now=field_value(v_,start,f);
            auto h=now?v_.string_hash(*now):std::nullopt;
            if(!h || *h!=sh.hash) return false;
        }
        return true;
    }
    bool referenced_start(std::uint32_t new_start, std::uint32_t slot) {
        auto key=std::make_pair(new_start,slot);
        auto it=start_cache_.find(key);
        if(it!=start_cache_.end()) return it->second;
        std::unordered_set<std::uint32_t> span;
        for(std::uint32_t s=new_start;s<=slot;s+=8) span.insert(s);
        auto hit=v_.rip_referenced(span);
        const auto& vts=v_.vtable_addresses();
        for(auto vt=std::lower_bound(vts.begin(),vts.end(),new_start);vt!=vts.end() && *vt<=slot;++vt)
            if((*vt-new_start)%8==0) hit.insert(*vt);
        const bool ok=hit.size()==1 && hit.count(new_start);
        start_cache_[key]=ok;
        return ok;
    }
    void build_map() {
        known_.clear();
        const auto& vt=v_.vtables();
        for(std::uint32_t t=0;t<plan_.table_count;++t) {
            const auto& tb=plan_.tables[t];
            if(!tb.has_rtti) continue;
            auto it=vt.find(tb.rtti);
            if(it!=vt.end()) known_.emplace(tb.start,it->second);
        }
        for(std::uint32_t i:out_.order) known_.emplace(plan_.fingerprints[i].rva,out_.located[i]);
        for(std::uint32_t i:out_.order) {
            const auto& fp=plan_.fingerprints[i];
            for(std::uint32_t k=0;k<fp.field_count;++k) {
                const Field& f=field_of(plan_,fp,k);
                if(!is_target(f)) continue;
                if(auto now=field_value(v_,out_.located[i],f)) known_.emplace(f.value,*now);
            }
        }
        for(std::uint32_t t=0;t<plan_.table_count;++t) {
            const auto& tb=plan_.tables[t];
            auto it=known_.find(tb.start);
            if(it==known_.end()) continue;
            const std::int64_t base_new=it->second;
            for(std::uint32_t k=0;k<tb.slot_count;++k) {
                auto p=v_.pointer(static_cast<std::uint32_t>(base_new+8*k));
                if(!p || (k && v_.is_locator_slot(static_cast<std::uint32_t>(base_new+8*k)))) break;
                known_.emplace(static_cast<std::int64_t>(tb.start)+8*k,base_new+8*k);
                known_.emplace(plan_.table_slots[tb.slot_begin+k],*p);
            }
        }
        for(std::uint32_t i:out_.order) {
            const auto& fp=plan_.fingerprints[i];
            for(std::uint32_t r=0;r<fp.slot_count;++r) {
                const auto& ref=plan_.slots[fp.slot_begin+r];
                const auto& tb=plan_.tables[ref.table];
                std::uint32_t same=0;
                for(std::uint32_t k=0;k<tb.slot_count;++k) same+=plan_.table_slots[tb.slot_begin+k]==fp.rva;
                if(same!=1) continue;
                std::uint32_t place=0;
                if(v_.slots_holding(out_.located[i],&place)!=1) continue;
                const std::int64_t new_start=static_cast<std::int64_t>(place)-8ll*ref.index;
                if(new_start>=0 && referenced_start(static_cast<std::uint32_t>(new_start),place))
                    known_.emplace(tb.start,new_start);
            }
        }
    }
    std::optional<std::uint32_t> settle(std::uint32_t i) {
        const auto& fp=plan_.fingerprints[i];
        const auto& cands=out_.candidates[i];
        std::optional<std::int64_t> n;
        if(auto it=known_.find(fp.rva);it!=known_.end()) n=it->second;
        if(!n && cands && cands->size()>1) {
            bool any_known=false;
            for(std::uint32_t k=0;k<fp.field_count && !any_known;++k) {
                const Field& f=field_of(plan_,fp,k);
                any_known=is_target(f) && known_.count(f.value);
            }
            if(any_known) {
                std::vector<std::uint32_t> agree;
                for(std::uint32_t c:*cands) if(agrees(i,c)) agree.push_back(c);
                if(agree.size()==1) n=agree[0];
            }
        }
        if(!n && cands && !cands->empty() && fp.copy_listed && fp.copy_total==cands->size() &&
           fp.copy_listed==fp.copy_total-1) {
            bool all_located=true;
            std::set<std::uint32_t> claimed;
            for(std::uint32_t k=0;k<fp.copy_listed;++k) {
                const std::uint32_t j=plan_.copies[fp.copy_begin+k];
                auto it=out_.located.find(j);
                if(it==out_.located.end()) { all_located=false; break; }
                claimed.insert(it->second);
            }
            if(all_located && claimed.size()==fp.copy_listed) {
                std::vector<std::uint32_t> left;
                for(std::uint32_t c:*cands) if(!claimed.count(c)) left.push_back(c);
                if(left.size()==1) n=left[0];
            }
        }
        if(!n) {
            for(std::uint32_t r=0;r<fp.slot_count && !n;++r) {
                const auto& ref=plan_.slots[fp.slot_begin+r];
                const auto& tb=plan_.tables[ref.table];
                for(std::uint32_t sk=0;sk<tb.slot_count;++sk) {
                    auto j=index_of_.find(plan_.table_slots[tb.slot_begin+sk]);
                    if(j==index_of_.end() || !is_located(j->second)) continue;
                    std::uint32_t place=0;
                    if(v_.slots_holding(out_.located[j->second],&place)!=1) continue;
                    auto p=v_.pointer(static_cast<std::uint32_t>(static_cast<std::int64_t>(place)-8ll*sk+8ll*ref.index));
                    if(p) n=*p;
                    break;
                }
            }
        }
        if(!n || *n<0) return std::nullopt;
        if(cands && !std::binary_search(cands->begin(),cands->end(),static_cast<std::uint32_t>(*n))) return std::nullopt;
        if(verify(i,*n) && agrees(i,*n)) return static_cast<std::uint32_t>(*n);
        return std::nullopt;
    }
    bool reverse() {
        // Users by new target, the targets in first-insertion order.
        std::vector<std::int64_t> targets;
        std::unordered_map<std::int64_t,std::vector<std::pair<std::uint32_t,std::uint32_t>>> users;   // (i, field k)
        std::unordered_set<std::uint32_t> wanted;
        for(std::uint32_t i=0;i<plan_.fingerprint_count;++i) {
            if(is_located(i)) continue;
            const auto& fp=plan_.fingerprints[i];
            for(std::uint32_t k=0;k<fp.field_count;++k) {
                const Field& f=field_of(plan_,fp,k);
                if(f.kind!=static_cast<std::uint8_t>(Kind::branch) || f.width!=4) continue;
                auto it=known_.find(f.value);
                if(it==known_.end() || it->second<0) continue;
                if(!users.count(it->second)) targets.push_back(it->second);
                users[it->second].push_back({i,k});
                wanted.insert(static_cast<std::uint32_t>(it->second));
            }
        }
        if(wanted.empty()) return false;
        auto reach=v_.branch_sites(wanted);
        bool progress=false;
        for(std::int64_t target:targets) for(const auto& [i,k]:users[target]) {
            if(is_located(i)) continue;
            const Field& f=field_of(plan_,plan_.fingerprints[i],k);
            // The candidates: each field reaching the target, less the field's offset in the routine.
            static const std::vector<std::uint32_t> none;
            auto r=reach.find(static_cast<std::uint32_t>(target));
            const std::vector<std::uint32_t>& fields=r!=reach.end()?r->second:none;   // in address order
            std::set<std::int64_t> good;
            const auto& known_cands=out_.candidates[i];
            if(known_cands) {
                // Already hash-checked candidates: the ones whose field is among the fields reaching the target.
                for(std::uint32_t c:*known_cands)
                    if(std::binary_search(fields.begin(),fields.end(),c+f.offset)) good.insert(c);
            }
            else if(fields.size()<=reverse_limit) {
                for(std::uint32_t site:fields) if(verify(i,static_cast<std::int64_t>(site)-f.offset)) good.insert(static_cast<std::int64_t>(site)-f.offset);
            }
            else continue;
            std::set<std::int64_t> agreeing;
            for(std::int64_t c:good) if(agrees(i,c)) agreeing.insert(c);
            if(agreeing.size()==1 && *agreeing.begin()>=0) { accept(i,static_cast<std::uint32_t>(*agreeing.begin())); progress=true; }
        }
        return progress;
    }
    // The places of every string a leaf fingerprint holds, and the RIP references to them: found once per match (what
    // a hash's places are does not depend on which fingerprints are still pending).
    bool strings_found_=false;
    std::unordered_map<std::uint64_t,std::vector<std::uint32_t>> places_;
    std::unordered_map<std::uint32_t,std::vector<std::uint32_t>> sites_;
    bool strings() {
        std::vector<std::pair<std::uint32_t,std::uint32_t>> leaf;   // (i, string entry)
        for(std::uint32_t i=0;i<plan_.fingerprint_count;++i) {
            const auto& fp=plan_.fingerprints[i];
            if(is_located(i) || fp.first_len) continue;
            for(std::uint32_t s=0;s<fp.string_count;++s) leaf.push_back({i,s});
        }
        if(leaf.empty()) return false;
        if(!strings_found_) {
            strings_found_=true;
            std::unordered_set<std::uint64_t> hashes;
            for(std::uint32_t i=0;i<plan_.fingerprint_count;++i) {
                const auto& fp=plan_.fingerprints[i];
                if(fp.first_len) continue;
                for(std::uint32_t s=0;s<fp.string_count;++s) hashes.insert(plan_.strings[fp.string_begin+s].hash);
            }
            PROF("  strings start");
            places_=v_.strings_with(hashes);
            PROF("  strings_with done");
            std::unordered_set<std::uint32_t> all;
            for(const auto& [h,rvas]:places_) for(std::uint32_t r:rvas) all.insert(r);
            sites_=v_.rip_lea_fields_to(all);
        }
        const auto& places=places_;
        const auto& sites=sites_;
        bool progress=false;
        for(const auto& [i,s]:leaf) {
            if(is_located(i)) continue;
            const auto& fp=plan_.fingerprints[i];
            const auto& sh=plan_.strings[fp.string_begin+s];
            const Field& f=field_of(plan_,fp,sh.field);
            if(f.kind!=static_cast<std::uint8_t>(Kind::rip)) continue;
            std::set<std::int64_t> cands;
            if(auto p=places.find(sh.hash);p!=places.end())
                for(std::uint32_t r:p->second) if(auto q=sites.find(r);q!=sites.end())
                    for(std::uint32_t field:q->second) cands.insert(static_cast<std::int64_t>(field)-f.offset);
            std::vector<std::int64_t> good;
            for(std::int64_t c:cands) if(verify(i,c) && agrees(i,c)) good.push_back(c);
            if(good.size()==1 && good[0]>=0) { accept(i,static_cast<std::uint32_t>(good[0])); progress=true; }
        }
        return progress;
    }
};

// The final check and the rows (tools/self_locate.py, _final).
void finish(const Plan& plan, Located& out, const std::unordered_map<std::int64_t,std::int64_t>& known_tables) {
    auto& map=out.mapping;
    std::unordered_map<std::int64_t,std::set<std::uint32_t>> by;
    for(std::uint32_t i:out.order) { map[plan.fingerprints[i].rva]=out.located[i]; by[plan.fingerprints[i].rva].insert(i); }
    for(std::uint32_t i:out.order) {
        const auto& fp=plan.fingerprints[i];
        for(std::uint32_t k=0;k<fp.field_count;++k) {
            const Field& f=field_of(plan,fp,k);
            if(!is_target(f)) continue;
            auto now=field_value(out.view,out.located[i],f);
            if(!now) continue;
            by[f.value].insert(i);
            auto [it,fresh]=map.emplace(f.value,*now);
            if(!fresh && it->second!=*now) out.bad_targets.insert(f.value);
        }
    }
    for(const auto& [old,now]:known_tables) {
        auto [it,fresh]=map.emplace(old,now);
        if(!fresh && it->second!=now) out.bad_targets.insert(old);
    }
    std::unordered_map<std::int64_t,std::vector<std::int64_t>> inverse;
    for(const auto& [old,now]:map) inverse[now].push_back(old);
    for(const auto& [now,olds]:inverse) if(olds.size()>1) for(auto o:olds) out.bad_targets.insert(o);
    std::unordered_map<std::uint32_t,std::uint32_t> tls_new, tls_old;
    std::unordered_map<std::uint32_t,std::set<std::uint32_t>> tls_by_old, tls_by_new;
    out.normalised.assign(plan.fingerprint_count,false);
    for(std::uint32_t i:out.order) {
        const auto& fp=plan.fingerprints[i];
        for(std::uint32_t k=0;k<fp.field_count;++k) {
            const Field& f=field_of(plan,fp,k);
            if(f.kind!=static_cast<std::uint8_t>(Kind::tls) && f.kind!=static_cast<std::uint8_t>(Kind::line)) continue;
            auto now=field_value(out.view,out.located[i],f);
            if(!now) { out.unusable.insert(i); continue; }
            if(*now!=f.value) out.normalised[i]=true;
            if(f.kind!=static_cast<std::uint8_t>(Kind::tls)) continue;
            const auto value=static_cast<std::uint32_t>(*now);
            tls_by_old[f.value].insert(i); tls_by_new[value].insert(i);
            auto [a,fresh_a]=tls_new.emplace(f.value,value);
            if(!fresh_a && a->second!=value) for(auto j:tls_by_old[f.value]) out.unusable.insert(j);
            auto [b,fresh_b]=tls_old.emplace(value,f.value);
            if(!fresh_b && b->second!=f.value) for(auto j:tls_by_new[value]) out.unusable.insert(j);
        }
    }
    out.tls_map=tls_new;
    for(auto old:out.bad_targets) if(auto it=by.find(old);it!=by.end()) out.unusable.insert(it->second.begin(),it->second.end());
    for(auto i:out.unusable) out.bad_targets.insert(plan.fingerprints[i].rva);
    for(std::uint32_t i:out.order) {
        if(out.unusable.count(i)) continue;
        const auto& fp=plan.fingerprints[i];
        out.spans.push_back({fp.rva,fp.rva+fp.size,out.located[i]});
    }
    std::sort(out.spans.begin(),out.spans.end());
    out.all=true;
    for(std::uint32_t r=0;r<plan.row_count;++r) {
        const auto& row=plan.rows[r];
        RowOutcome o{};
        o.name=row.name; o.first=row.first; o.second=row.second;
        o.first_difference=0xffffffffu;
        o.result=RowResult::located;
        bool norm=false;
        for(std::uint32_t k=0;k<row.routine_count;++k) {
            const std::uint32_t i=plan.row_routines[row.routine_begin+k];
            const bool missing=!out.located.count(i) || out.unusable.count(i);
            if(!missing) { norm=norm || out.normalised[i]; continue; }
            const auto& c=out.candidates[i];
            o.routine_rva=plan.fingerprints[i].rva;
            std::snprintf(o.routine,sizeof o.routine,"%s",plan.row_routine_names[row.routine_begin+k]);
            o.candidates=c?static_cast<std::uint32_t>(c->size()):0;
            if(out.unusable.count(i)) { o.result=RowResult::references_disagree; std::snprintf(o.reason,sizeof o.reason,"its references disagree with the rest"); }
            else if(!c) { o.result=RowResult::not_reached; std::snprintf(o.reason,sizeof o.reason,"leaf code no located routine reaches"); }
            else if(c->empty()) {
                o.result=RowResult::bytes_differ;
                // Where the map says the routine now is (a located caller's call, a table slot): its first changed block.
                const std::int64_t old=plan.fingerprints[i].rva;
                auto where=out.mapping.find(old);
                if(where!=out.mapping.end() && !out.bad_targets.count(old)) {
                    o.first_difference=first_difference(out.view,plan,plan.fingerprints[i],where->second);
                    if(where->second>0 && where->second<=0xffffffffll) o.found_rva=static_cast<std::uint32_t>(where->second);
                }
                if(o.first_difference!=0xffffffffu)
                    std::snprintf(o.reason,sizeof o.reason,"its bytes differ from the reviewed build's from +%#x",o.first_difference);
                else
                    std::snprintf(o.reason,sizeof o.reason,"its bytes differ from the reviewed build's");
            }
            else { o.result=RowResult::not_unique; std::snprintf(o.reason,sizeof o.reason,"%u identical candidates, none proven",o.candidates); }
            break;
        }
        if(o.result==RowResult::located) {
            for(std::uint32_t k=0;k<row.address_count;++k) {
                const std::uint32_t v=plan.row_addresses[row.address_begin+k];
                if(!out.resolve(v)) {
                    o.result=RowResult::address_unresolved;
                    std::snprintf(o.reason,sizeof o.reason,"address %#x of the reviewed build not found",v);
                    break;
                }
            }
        }
        if(o.result==RowResult::located && norm) {
            o.result=RowResult::located_normalised;
            std::snprintf(o.reason,sizeof o.reason,"with a TLS offset or a source line changed");
        }
        if(o.result!=RowResult::located && o.result!=RowResult::located_normalised) out.all=false;
        out.rows.push_back(o);
    }
}

// One match per plan tried; they live as long as the process (the adapter they built reads them).
std::vector<std::unique_ptr<Located>>& attempts() { static std::vector<std::unique_ptr<Located>> all; return all; }
const Located* reported=nullptr;
bool host_done=false;
const BuildAdapter* host_adapter=nullptr;
}

// --- Relocator ------------------------------------------------------------------------------------------------------
Relocator::Address Relocator::rva(std::uintptr_t old) const noexcept {
    auto n=located_.resolve(static_cast<std::int64_t>(old));
    if(!n || *n<0) { located_.failed=true; return {0}; }
    return {static_cast<std::uintptr_t>(*n)};
}
const char* Relocator::hash(std::uintptr_t old, std::size_t size) const noexcept {
    auto& self=const_cast<Located&>(located_);
    auto key=std::make_pair(old,size);
    auto it=self.hashes.find(key);
    if(it!=self.hashes.end()) return it->second.data();
    auto n=located_.resolve(static_cast<std::int64_t>(old));
    const unsigned char* p=nullptr;
    char hex[65]{};
    if(!n || !located_.view.read(*n,size,&p) || !sha256_memory(p,size,hex)) { located_.failed=true; hex[0]=0; }
    auto& slot=self.hashes[key];
    std::memcpy(slot.data(),hex,65);
    return slot.data();
}
const char* Relocator::exe_sha256() const noexcept { return located_.exe_sha256; }
std::uint32_t Relocator::image_size() const noexcept { return located_.view.size; }
std::uint32_t Relocator::image_timestamp() const noexcept { return located_.view.timestamp; }
std::uint8_t Relocator::byte(std::uintptr_t old_site, std::size_t index) const noexcept {
    auto n=located_.resolve(static_cast<std::int64_t>(old_site));
    const unsigned char* p=nullptr;
    if(!n || !located_.view.read(*n+static_cast<std::int64_t>(index),1,&p)) { located_.failed=true; return 0; }
    return *p;
}
std::uint8_t Relocator::relative_byte(std::uintptr_t old_site, std::uint32_t end, std::uintptr_t old_target, unsigned index) const noexcept {
    auto site=located_.resolve(static_cast<std::int64_t>(old_site));
    auto target=located_.resolve(static_cast<std::int64_t>(old_target));
    if(!site || !target || index>3) { located_.failed=true; return 0; }
    const std::int64_t disp=*target-(*site+end);
    if(disp<INT32_MIN || disp>INT32_MAX) { located_.failed=true; return 0; }
    const auto value=static_cast<std::uint32_t>(static_cast<std::int32_t>(disp));
    return static_cast<std::uint8_t>(value>>(8*index));
}
Relocator::Address Relocator::tls(std::uintptr_t old) const noexcept {
    auto it=located_.tls_map.find(static_cast<std::uint32_t>(old));
    if(it==located_.tls_map.end()) { located_.failed=true; return {0}; }
    return {it->second};
}
namespace {
std::optional<std::uint32_t> line_in(const Located& l, std::uint32_t old) noexcept {
    const Plan& plan=*l.plan;
    std::optional<std::uint32_t> value;
    bool any=false;
    for(std::uint32_t s=0;s<plan.line_site_count;++s) {
        const LineSite& site=plan.line_sites[s];
        if(site.old!=old) continue;
        any=true;
        std::optional<std::uint32_t> start;
        for(std::uint32_t i=0;i<plan.fingerprint_count;++i)
            if(plan.fingerprints[i].rva==site.rva && l.located.count(i) && !l.unusable.count(i)) start=l.located.at(i);
        const unsigned char* p=nullptr;
        if(!start || !l.view.read(static_cast<std::int64_t>(*start)+site.offset,4,&p)) return std::nullopt;
        std::uint32_t now; std::memcpy(&now,p,4);
        if(value && *value!=now) return std::nullopt;
        value=now;
    }
    return any?value:std::nullopt;
}
}
Relocator::Address Relocator::line(std::uintptr_t old) const noexcept {
    auto now=line_in(located_,static_cast<std::uint32_t>(old));
    if(!now) { located_.failed=true; return {0}; }
    return {*now};
}
bool Relocator::failed() const noexcept { return located_.failed; }

// --- Matching -------------------------------------------------------------------------------------------------------
namespace {
bool match(const Plan& plan, const unsigned char* base, const char* exe_sha256, Located& out) {
    out=Located{};
    out.plan=&plan;
    std::strncpy(out.exe_sha256,exe_sha256,64);
    PROF("match start");
    if(!out.view.parse(base)) return false;
    PROF("parse done");
    Matcher m(plan,out);
    m.run();
    PROF("run done");
    finish(plan,out,m.known());
    PROF("finish done");
    return true;
}
}

struct Match { Located located; };
Match* match_image(const Plan& plan, const Image& image) noexcept {
    try {
        auto m=std::make_unique<Match>();
        if(!match(plan,image.base,"(a test image)",m->located)) return nullptr;
        return m.release();
    } catch(...) {
        return nullptr;
    }
}
std::uint32_t match_rows(const Match* m, const RowOutcome** rows) noexcept {
    if(rows) *rows=m->located.rows.data();
    return static_cast<std::uint32_t>(m->located.rows.size());
}
bool match_all(const Match* m) noexcept { return m->located.all; }
bool match_resolve(const Match* m, std::uint32_t old, std::int64_t* now) noexcept {
    auto n=m->located.resolve(old);
    if(n && now) *now=*n;
    return n.has_value();
}
std::uint32_t match_located(const Match* m) noexcept { return static_cast<std::uint32_t>(m->located.located.size()); }
bool match_line(const Match* m, std::uint32_t old, std::uint32_t* now) noexcept {
    auto n=line_in(m->located,old);
    if(n && now) *now=*n;
    return n.has_value();
}
bool match_tls(const Match* m, std::uint32_t old, std::uint32_t* now) noexcept {
    auto it=m->located.tls_map.find(old);
    if(it==m->located.tls_map.end()) return false;
    if(now) *now=it->second;
    return true;
}
void match_free(Match* m) noexcept { delete m; }

namespace {
void log_match(LogLine log, const Located& located, double ms) noexcept {
    if(!log) return;
    char line[256];
    std::uint32_t found=0, normalised=0;
    for(const auto& row:located.rows) {
        found+=row.result==RowResult::located || row.result==RowResult::located_normalised;
        normalised+=row.result==RowResult::located_normalised;
    }
    std::snprintf(line,sizeof line,"self-location: the stable set of %s on game executable %.16s: %u of %zu rows found "
                  "(%u through a TLS offset or a source line), %u routines located, %.0f ms",located.plan->build,
                  located.exe_sha256,found,located.rows.size(),normalised,static_cast<unsigned>(located.located.size()),ms);
    log(line);
}
void log_missing(LogLine log, const Located& located) noexcept {
    if(!log) return;
    char line[256];
    for(const auto& row:located.rows) {
        if(row.result==RowResult::located || row.result==RowResult::located_normalised) continue;
        std::snprintf(line,sizeof line,"self-location: %s not found: %s (routine %s at %#x of %s)",row.name,row.reason,
                      row.routine[0]?row.routine:"(an anchor)",row.routine_rva,located.plan->build);
        log(line);
    }
}
}

const BuildAdapter* located_host(const unsigned char* base, const char* exe_sha256, LogLine log) noexcept {
    if(host_done) return host_adapter;
    host_done=true;
    try {
        for(std::size_t p=0;p<adapters::self_locate_plan_count;++p) {
            const Plan& plan=adapters::self_locate_plans[p];
            attempts().push_back(std::make_unique<Located>());
            Located& located=*attempts().back();
            if(!reported) reported=&located;
            const auto begin=GetTickCount64();
            const bool matched=match(plan,base,exe_sha256,located);
            if(matched) log_match(log,located,static_cast<double>(GetTickCount64()-begin));
            if(!matched || !located.all) continue;
            Relocator r(located);
            const BuildAdapter* adapter=plan.adapter(r);
            if(r.failed()) {
                if(log) log("self-location: every row was found, but an address of the adapter was not; nothing starts");
                continue;
            }
            reported=&located;
            host_adapter=adapter;
            return adapter;
        }
    } catch(...) {
        if(log) log("self-location: stopped by an error; nothing starts");
        return nullptr;
    }
    // No plan located every row: what the newest one could not find is where a port starts.
    if(reported) log_missing(log,*reported);
    return nullptr;
}
const RowOutcome* located_rows(std::uint32_t* count) noexcept {
    if(count) *count=reported?static_cast<std::uint32_t>(reported->rows.size()):0;
    return reported?reported->rows.data():nullptr;
}
const char* located_source() noexcept { return reported && reported->plan?reported->plan->build:nullptr; }
}
