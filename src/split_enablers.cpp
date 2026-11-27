#include "split_enablers.hpp"
#include "country_safety_net.hpp"
#include "country_split.hpp"
#include <atomic>
#include <cstring>
#include <mutex>

namespace smt {
MessageBuild original_message_build=nullptr;
MessagePost original_message_post=nullptr;
MessagePost original_message_post_or_destroy=nullptr;
RandomEntry original_random_generator=nullptr;
RandomBatch original_random_batch=nullptr;
ScopedSeed original_scoped_seed=nullptr;

namespace {
constexpr std::size_t primary_capacity=16, secondary_capacity=8;
using DefaultConstructor=void*(*)(void* message);
using OperatorNew=void*(*)(std::size_t size);
using DeletingDestructor=void*(*)(void* object,std::uint32_t flags);

// Written once by configure_split_enablers before the hooks are enabled, then only read.
const unsigned char* image=nullptr;
SplitEnablersLayout layout{};
DefaultConstructor default_constructor=nullptr;
OperatorNew engine_new=nullptr;
// The null message's vtables with the ordinary message's destructor slots (slot 0 of the primary, slot 1 of the
// secondary, which adjusts `this` by 8 and calls it).
void* primary[primary_capacity]{};
void* secondary[secondary_capacity]{};

std::atomic<std::uint64_t> own_null{0}, deferred{0}, refused{0}, scoped{0};
std::recursive_mutex scoped_lock;

void* shared_null() noexcept { return *reinterpret_cast<void* const volatile*>(image+layout.scratch_global_rva); }

void destroy(void* message) noexcept {
    (*reinterpret_cast<DeletingDestructor const*>(*reinterpret_cast<void* const*>(message)))(message,1);
}

void* make_own_null() {
    auto* message=static_cast<unsigned char*>(engine_new(layout.message_size));
    std::memset(message,0,layout.message_size);
    default_constructor(message);
    reinterpret_cast<void**>(message)[0]=primary;
    reinterpret_cast<void**>(message)[1]=secondary;
    own_null.fetch_add(1,std::memory_order_relaxed);
    return message;
}

void replay_post(void*,std::uint64_t message,std::uint64_t check) {
    auto* m=reinterpret_cast<void*>(message);
    if(original_message_post(m,static_cast<std::uint8_t>(check))) return;
    refused.fetch_add(1,std::memory_order_relaxed);
    destroy(m);
}
void replay_post_or_destroy(void*,std::uint64_t message,std::uint64_t check) {
    if(!original_message_post_or_destroy(reinterpret_cast<void*>(message),static_cast<std::uint8_t>(check)))
        refused.fetch_add(1,std::memory_order_relaxed);
}

// Restores the thread's stream when a scoped-seed call ends, also when it throws.
struct Rebind {
    RandomStream* previous;
    ~Rebind() { bind_random_stream(previous); }
};
}

bool configure_split_enablers(const unsigned char* base,const SplitEnablersLayout& l) noexcept {
    if(!base || l.primary_slots<1 || l.primary_slots>primary_capacity || l.secondary_slots<2 ||
       l.secondary_slots>secondary_capacity || !l.message_size) return false;
    layout=l;
    image=base;
    default_constructor=reinterpret_cast<DefaultConstructor>(const_cast<unsigned char*>(base+l.default_constructor.rva));
    engine_new=reinterpret_cast<OperatorNew>(const_cast<unsigned char*>(base+l.operator_new.rva));
    const auto* null_primary=reinterpret_cast<void* const*>(base+l.null_vtable_rva);
    const auto* null_secondary=reinterpret_cast<void* const*>(base+l.null_secondary_vtable_rva);
    for(std::size_t i=0;i<l.primary_slots;++i) primary[i]=null_primary[i];
    for(std::size_t i=0;i<l.secondary_slots;++i) secondary[i]=null_secondary[i];
    primary[0]=reinterpret_cast<void* const*>(base+l.base_vtable_rva)[0];
    secondary[1]=reinterpret_cast<void* const*>(base+l.base_secondary_vtable_rva)[1];
    return true;
}

bool own_null_message(const void* message) noexcept {
    return message && *reinterpret_cast<void* const*>(message)==static_cast<const void*>(primary);
}

void* message_build_entry(void* system,void* country,void* key,void* title,std::uint64_t days) {
    void* message=original_message_build(system,country,key,title,days);
    if(inside_country_split() && message && message==shared_null()) return make_own_null();
    return message;
}

bool message_post_entry(void* message,std::uint8_t check) {
    if(!inside_country_split()) return original_message_post(message,check);
    if(message==shared_null() || own_null_message(message)) return false;
    deferred.fetch_add(1,std::memory_order_relaxed);
    defer(replay_post,nullptr,reinterpret_cast<std::uint64_t>(message),check);
    return true;
}

bool message_post_or_destroy_entry(void* message,std::uint8_t check) {
    if(!inside_country_split()) return original_message_post_or_destroy(message,check);
    if(message==shared_null()) return false;
    if(own_null_message(message)) { destroy(message); return false; }
    deferred.fetch_add(1,std::memory_order_relaxed);
    defer(replay_post_or_destroy,nullptr,reinterpret_cast<std::uint64_t>(message),check);
    return true;
}

std::uint32_t random_generator_entry(const void* position,std::uint32_t line) {
    return random_entry(original_random_generator,position,line);
}

void random_batch_entry(const void* position,std::uint32_t line,std::uint32_t* out,std::uint32_t count) {
    RandomStream* stream=bound_random_stream();
    if(!stream) { original_random_batch(position,line,out,count); return; }
    for(std::uint32_t i=0;i<count;++i) out[i]=draw(*stream);
}

std::uintptr_t scoped_seed_entry(void* out,void* b,void* c,void* d) {
    RandomStream* previous=bound_random_stream();
    if(!previous) return original_scoped_seed(out,b,c,d);
    scoped.fetch_add(1,std::memory_order_relaxed);
    // The engine's words read zero for the length of the call: a stream at seed 0, counter 0 draws what they draw.
    RandomStream zeroed{};
    if(inside_guarded_run()) {
        Rebind rebind{previous};
        bind_random_stream(&zeroed);
        return original_scoped_seed(out,b,c,d);
    }
    std::lock_guard<std::recursive_mutex> lock(scoped_lock);
    Rebind rebind{previous};
    bind_random_stream(&zeroed);
    return original_scoped_seed(out,b,c,d);
}

SplitEnablerCounts split_enabler_counts() noexcept {
    return {own_null.load(std::memory_order_relaxed),deferred.load(std::memory_order_relaxed),
            refused.load(std::memory_order_relaxed),scoped.load(std::memory_order_relaxed)};
}
}
