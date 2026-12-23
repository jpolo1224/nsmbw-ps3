// libco's four functions on the PS3: the game's threads take turns inside one of the PS3's, as they
// did on the Wii's one processor. Each has a stack of ours for our own functions; the game's code
// runs on the stack the game gave it.
#include "libco.h"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <malloc.h>

extern "C" { void ps3_fiber_swap(uint64_t* save, uint64_t load); uint64_t ps3_r2(); }

namespace {
constexpr uint32_t CTX = 0x8042FD00u, HOST_SP = CTX + 0x13C, PS1 = CTX;  // tools/lift/lift.h
constexpr unsigned FRAME = 0x1C0;                                        // glue.S: ps3_fiber_swap
struct Fiber {
    uint64_t sp = 0;
    uint32_t hostSp = 0;      // where our stack goes on when the game calls us
    uint64_t second[32] = {}; // second halves of the float registers, kept as doubles
    void* stack = nullptr;
    void (*entry)() = nullptr;
};
Fiber s_first;
Fiber* s_now = &s_first;
uint32_t& at(uint32_t a) { return *reinterpret_cast<uint32_t*>(uintptr_t(a)); }
void Start() {
    s_now->entry();
    std::printf("[fibers] a thread of the game's ran past its end\n");
    std::abort();
}
}

extern "C" {
cothread_t co_active() { return s_now; }

cothread_t co_create(unsigned, void (*entry)()) {
    constexpr size_t SIZE = 128 * 1024;
    Fiber* f = new Fiber;
    f->stack = memalign(16, SIZE);
    if (!f->stack) { std::printf("[fibers] no memory for a stack\n"); delete f; return nullptr; }
    f->entry = entry;
    // As if it had stopped in ps3_fiber_swap, to go back to the beginning of Start
    const uint64_t top = (uint64_t(uintptr_t(f->stack)) + SIZE - 0x200) & ~uint64_t(15);
    f->sp = top - FRAME;
    std::memset(reinterpret_cast<void*>(uintptr_t(f->sp)), 0, FRAME + 0x80);
    void (*start)() = Start;
    const uint64_t code = **reinterpret_cast<uint64_t**>(&start);
    *reinterpret_cast<uint64_t*>(uintptr_t(f->sp + 40)) = ps3_r2();
    *reinterpret_cast<uint64_t*>(uintptr_t(top + 16)) = code;
    f->hostSp = uint32_t(top);
    return f;
}

void co_switch(cothread_t to) {
    Fiber *a = s_now, *b = static_cast<Fiber*>(to);
    if (a == b) return;
    a->hostSp = at(HOST_SP);
    std::memcpy(a->second, reinterpret_cast<void*>(uintptr_t(PS1)), sizeof a->second);
    at(HOST_SP) = b->hostSp;
    std::memcpy(reinterpret_cast<void*>(uintptr_t(PS1)), b->second, sizeof b->second);
    s_now = b;
    ps3_fiber_swap(&a->sp, b->sp);
}

void co_delete(cothread_t c) {
    Fiber* f = static_cast<Fiber*>(c);
    if (f == &s_first || f == s_now) return;
    std::free(f->stack);
    delete f;
}
int co_serializable() { return 0; }
}
