// PS3 version. The game's code is real code here, so there is no table of translated functions:
// ps3_call_game() enters it with the registers in a CpuContext, and the functions registered
// below are what the rewritten code reaches in place of the game's own (see tools/lift).
#pragma once
#include "memory.h"
#include "memory_access.h"
#include "nsmbw_va.h"
#include "ppc_runtime.h"
#include "system_bridge.h"
#include "runtime_log.h"
#include "isa/ppc_isa_cr.h"
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <sstream>
#include <tuple>
#include <type_traits>

CpuContext& GetPersistentCpuContext();
void InitializePersistentCpuContext();
extern "C" void ps3_call_game(uint32_t target, CpuContext* ctx);
struct NativeFunction { uint32_t address; const char* name; void (*invoke)(CpuContext*); NativeFunction* next; };
extern NativeFunction* g_nativeFunctions;

extern "C" const uint8_t ps3_game_code[];
extern "C" [[noreturn]] void ps3_not_a_place(uint32_t target, CpuContext* ctx);
inline void InvokeIndirectCpu(uint32_t target, CpuContext* ctx) {
    // every place the game can be entered at holds the address of its rewritten code
    if ((target & 3) || !MemoryInline::Mapped(target, 4) || *reinterpret_cast<const uint32_t*>(uintptr_t(target)) - uint32_t(uintptr_t(ps3_game_code)) >= 0x1000000u) ps3_not_a_place(target, ctx);
    CpuContext* cpu = ctx ? ctx : &GetPersistentCpuContext();
    if (TryGetCpuContext() == cpu) { ps3_call_game(target, cpu); return; }
    CpuContextScope scope(cpu);
    ps3_call_game(target, cpu);
}
inline void InvokeIndirectJump(uint32_t target, CpuContext* ctx) { InvokeIndirectCpu(target, ctx); }
template <uint32_t Target> inline void InvokeDirectCpu(CpuContext* ctx) { InvokeIndirectCpu(Target, ctx); }

template <typename Signature> struct AbiTrampoline;
template <typename Ret, typename... Args> struct AbiTrampoline<Ret(Args...)> {
    template <typename T> static T Load(CpuContext* cpu, size_t& g, size_t& f) {
        if constexpr (std::is_floating_point_v<T>) return static_cast<T>(cpu->fpr[1 + f++].d);
        else if (g >= 8) return static_cast<T>(Memory::Read32(cpu->gpr[1] + 8 + uint32_t(g++ - 8) * 4));
        else return static_cast<T>(cpu->gpr[3 + g++]);
    }
    static void Invoke(Ret (*target)(Args...), CpuContext* cpu) {
        size_t g = 0, f = 0; (void)g; (void)f;
        std::tuple<std::decay_t<Args>...> args{Load<std::decay_t<Args>>(cpu, g, f)...};
        if constexpr (std::is_void_v<Ret>) std::apply(target, args);
        else if constexpr (std::is_floating_point_v<Ret>) cpu->fpr[1].d = double(std::apply(target, args));
        else cpu->gpr[3] = static_cast<uint32_t>(std::apply(target, args));
    }
};
template <auto Target> struct AbiRawCpuThunk {
    static void Invoke(CpuContext* cpu) {
        if constexpr (std::is_invocable_v<decltype(Target), CpuContext*>) (void)Target(cpu);
        else AbiTrampoline<std::remove_pointer_t<decltype(Target)>>::Invoke(Target, cpu);
    }
};
struct NativeRegistrar : NativeFunction {
    NativeRegistrar(uint32_t a, const char* n, void (*i)(CpuContext*)) : NativeFunction{a, n, i, g_nativeFunctions} { g_nativeFunctions = this; }
};
#define MKW_DETAIL_CAT(a, b) a##b
#define MKW_DETAIL_MAKE_UNIQUE(a, b) MKW_DETAIL_CAT(a, b)
// .hle_list: the addresses, for tools/lift, which has to know where the game's code goes to ours
#if defined(__PPU__)
#define PS3_HLE_ADDRESS(address, n) __attribute__((used, section(".hle_list"))) static const uint32_t MKW_DETAIL_MAKE_UNIQUE(s_hle_address_, n) = (address);
#else
#define PS3_HLE_ADDRESS(address, n)
#endif
#define REGISTER_NATIVE_FUNCTION_AS(address, fn, pretty) \
    PS3_HLE_ADDRESS(NSMBW_VA_HOOK(address), __COUNTER__) \
    static NativeRegistrar MKW_DETAIL_MAKE_UNIQUE(s_native_, __COUNTER__)(NSMBW_VA_HOOK(address), pretty, &AbiRawCpuThunk<&fn>::Invoke);
#define REGISTER_NATIVE_FUNCTION(address, fn) REGISTER_NATIVE_FUNCTION_AS(address, fn, #fn)

#define REGISTER_TRANSLATED_FUNCTION(address, fn) REGISTER_NATIVE_FUNCTION(address, fn)

// What a few of the port's functions ask before they call into the game.
enum class FunctionKind : uint8_t { BaseTranslated = 0, ModTranslated = 1, Native = 2 };
struct TranslatedFunctionInfo { uint32_t address = 0; const char* name = ""; FunctionKind kind = FunctionKind::BaseTranslated; void (*rawCpuInvoker)(CpuContext*) = nullptr; };
class TranslatedFunctionRegistry {
public:
    static const TranslatedFunctionInfo* FindByAddressPtr(uint32_t address);
    static void Finalize() {}
};
inline bool TryDispatchResolvedCpuTarget(const TranslatedFunctionInfo* info, CpuContext* cpu) {
    if (!info) return false;
    InvokeIndirectCpu(info->address, cpu);
    return true;
}
// The port keeps the last calls for its hang reports.
namespace DiagRecentCalls {
inline constexpr size_t kCapacity = 1;
inline uint32_t g_addrs[1], g_lrs[1];
inline std::atomic<uint32_t> g_next{0};
inline void Push(uint32_t, uint32_t, uint32_t = 0, uint32_t = 0) {}
}
