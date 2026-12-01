#include "dynres_hook.h"

#include <windows.h>
#include <intrin.h>
#include <cstring>
#include <mutex>

namespace dynres::hook {
namespace {

constexpr std::size_t kCodeArenaSize = 0x1000; // Single 4KB page, sealed PAGE_EXECUTE_READ
constexpr std::size_t kMaxHooks      = 8;

struct HookEntry {
    bool           prepared          = false;
    bool           active            = false;
    bool           wasChained        = false;
    bool           externallyChained = false;
    std::uintptr_t site              = 0;
    std::size_t    patchLen          = 0;
    std::uintptr_t relay             = 0;
    std::uint8_t   orig[8]{};
    std::uint8_t   patch[8]{};
};

std::uintptr_t g_codeArena = 0;
std::size_t    g_codeUsed  = 0;
bool           g_sealed    = false;
HookEntry      g_hooks[kMaxHooks]{};
std::size_t    g_hookCount = 0;
std::mutex     g_mx;

bool InRel32(std::uintptr_t from, std::uintptr_t to) noexcept {
    const std::int64_t d = static_cast<std::int64_t>(to) - static_cast<std::int64_t>(from);
    return d >= INT32_MIN && d <= INT32_MAX;
}

std::uintptr_t TryAllocRw(std::uintptr_t addr, std::size_t size) noexcept {
    void* p = ::VirtualAlloc(reinterpret_cast<void*>(addr), size,
                             MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    return reinterpret_cast<std::uintptr_t>(p);
}

bool AtomicSwapBytesAligned(std::uintptr_t site, const std::uint8_t* bytes, std::size_t len) noexcept {
    if ((site & 0x7ULL) != 0ULL || len < 5U || len > 8U) return false;
    DWORD oldProt = 0;
    if (!::VirtualProtect(reinterpret_cast<void*>(site), 8, PAGE_EXECUTE_READWRITE, &oldProt)) {
        return false;
    }
    auto* qwordPtr = reinterpret_cast<volatile LONG64*>(site);
    LONG64 cur = *qwordPtr;
    for (;;) {
        LONG64 desired = cur;
        std::memcpy(&desired, bytes, len);
        const LONG64 prev = _InterlockedCompareExchange64(qwordPtr, desired, cur);
        if (prev == cur) break;
        cur = prev;
    }
    DWORD tmp = 0;
    ::VirtualProtect(reinterpret_cast<void*>(site), 8, oldProt, &tmp);
    ::FlushInstructionCache(::GetCurrentProcess(), reinterpret_cast<void*>(site), 8);
    return true;
}

bool ResolveExistingDetourTarget(const std::uint8_t* curSite,
                                 std::uintptr_t      site,
                                 std::uintptr_t&     outPrevTarget) noexcept {
    outPrevTarget = 0;
    if (curSite[0] == 0xE9) {
        std::int32_t rel = 0;
        std::memcpy(&rel, curSite + 1, 4);
        outPrevTarget = static_cast<std::uintptr_t>(
            static_cast<std::int64_t>(site + 5U) + rel);
        return true;
    }
    if (curSite[0] == 0xFF && curSite[1] == 0x25) {
        std::int32_t disp = 0;
        std::memcpy(&disp, curSite + 2, 4);
        const auto slotAddr = static_cast<std::uintptr_t>(
            static_cast<std::int64_t>(site + 6U) + disp);
        __try {
            outPrevTarget = *reinterpret_cast<const std::uintptr_t*>(slotAddr);
            return outPrevTarget >= 0x10000ULL;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }
    return false;
}

bool EmitRelayAndChainIfPresent(std::uintptr_t  site,
                                void*           detourFn,
                                std::uintptr_t& outRelay,
                                void**          outOrigTrampoline,
                                bool&           outWasChained,
                                std::size_t&    outTrampOffset) {
    const std::size_t alignedOff = (g_codeUsed + 63U) & ~std::size_t(63U);
    if (alignedOff + 96U > kCodeArenaSize) return false;

    const std::uintptr_t base = g_codeArena + alignedOff;
    if (!InRel32(site + 5U, base)) return false;

    auto* out = reinterpret_cast<std::uint8_t*>(base);
    // [0..13] Relay stub: ff 25 00 00 00 00 + u64 detourFn
    out[0] = 0xFF; out[1] = 0x25;
    out[2] = 0x00; out[3] = 0x00; out[4] = 0x00; out[5] = 0x00;
    const auto fnAddr = reinterpret_cast<std::uint64_t>(detourFn);
    std::memcpy(out + 6, &fnAddr, 8);

    const std::uintptr_t trampAddr = base + 16U;
    auto* tramp = out + 16U;
    outRelay = base;
    outTrampOffset = alignedOff + 16U;

    const auto* curSite = reinterpret_cast<const std::uint8_t*>(site);
    std::uintptr_t prevTarget = 0;
    if (ResolveExistingDetourTarget(curSite, site, prevTarget)) {
        outWasChained = true;
        if (InRel32(trampAddr + 5U, prevTarget)) {
            tramp[0] = 0xE9;
            const auto rel = static_cast<std::int32_t>(
                static_cast<std::int64_t>(prevTarget) - static_cast<std::int64_t>(trampAddr + 5U));
            std::memcpy(tramp + 1, &rel, 4);
            g_codeUsed = alignedOff + 24U;
        } else {
            tramp[0] = 0xFF; tramp[1] = 0x25;
            tramp[2] = 0x00; tramp[3] = 0x00; tramp[4] = 0x00; tramp[5] = 0x00;
            const auto t64 = static_cast<std::uint64_t>(prevTarget);
            std::memcpy(tramp + 6, &t64, 8);
            g_codeUsed = alignedOff + 32U;
        }
        *outOrigTrampoline = reinterpret_cast<void*>(trampAddr);
        return true;
    }

    outWasChained = false;
    return true;
}

} // namespace

bool InitArena(std::uintptr_t lo, std::uintptr_t hi) noexcept {
    std::lock_guard<std::mutex> lk(g_mx);
    if (g_codeArena) return true;

    SYSTEM_INFO si{};
    ::GetSystemInfo(&si);
    const std::uintptr_t gran = si.dwAllocationGranularity;
    const std::uintptr_t span = 0x7E000000ULL;

    for (std::uintptr_t a = (lo - gran) & ~(gran - 1); a > gran && lo - a < span; a -= gran) {
        if (!InRel32(a, hi) || !InRel32(a + kCodeArenaSize, lo)) continue;
        if (std::uintptr_t p = TryAllocRw(a, kCodeArenaSize)) {
            g_codeArena = p;
            break;
        }
    }
    if (!g_codeArena) {
        for (std::uintptr_t a = (hi + gran) & ~(gran - 1); a - hi < span; a += gran) {
            if (!InRel32(lo, a + kCodeArenaSize)) break;
            if (std::uintptr_t p = TryAllocRw(a, kCodeArenaSize)) {
                g_codeArena = p;
                break;
            }
        }
    }
    if (!g_codeArena) return false;

    g_codeUsed  = 0;
    g_sealed    = false;
    g_hookCount = 0;
    std::memset(reinterpret_cast<void*>(g_codeArena), 0xCC, kCodeArenaSize);
    return true;
}

bool PrepareDetour(std::uintptr_t      site,
                   std::size_t         patchLen,
                   void*               detourFn,
                   void**              outOrigTrampoline,
                   const std::uint8_t* expectedBytes) noexcept {
    std::lock_guard<std::mutex> lk(g_mx);
    if (!g_codeArena || g_sealed || g_hookCount >= kMaxHooks ||
        !site || !detourFn || !outOrigTrampoline || !expectedBytes ||
        patchLen < 5U || patchLen > 8U || (site & 0x7ULL) != 0ULL) {
        return false;
    }
    const auto* cur = reinterpret_cast<const std::uint8_t*>(site);
    std::uintptr_t prevTgt = 0;
    const bool matchesVanilla = (std::memcmp(cur, expectedBytes, patchLen) == 0);
    if (!matchesVanilla && !ResolveExistingDetourTarget(cur, site, prevTgt)) {
        return false;
    }

    std::uintptr_t relay = 0;
    bool wasChained = false;
    std::size_t trampOff = 0;
    if (!EmitRelayAndChainIfPresent(site, detourFn, relay, outOrigTrampoline, wasChained, trampOff)) {
        return false;
    }

    const std::size_t effectiveLen = wasChained ? 5U : patchLen;
    if (!wasChained) {
        const std::uintptr_t trampAddr = g_codeArena + trampOff;
        auto* tramp = reinterpret_cast<std::uint8_t*>(trampAddr);
        const std::uintptr_t backNext = trampAddr + patchLen + 5U;
        if (!InRel32(backNext, site + patchLen)) return false;
        std::memcpy(tramp, expectedBytes, patchLen);
        tramp[patchLen] = 0xE9;
        const auto backRel = static_cast<std::int32_t>(
            static_cast<std::int64_t>(site + patchLen) - static_cast<std::int64_t>(backNext));
        std::memcpy(tramp + patchLen + 1, &backRel, 4);
        g_codeUsed = trampOff + patchLen + 5U;
        *outOrigTrampoline = reinterpret_cast<void*>(trampAddr);
    }

    HookEntry& h = g_hooks[g_hookCount++];
    h.prepared   = true;
    h.active     = false;
    h.wasChained = wasChained;
    h.site       = site;
    h.patchLen   = effectiveLen;
    h.relay      = relay;
    std::memcpy(h.orig, cur, effectiveLen);
    h.patch[0] = 0xE9;
    const auto jmpRel = static_cast<std::int32_t>(
        static_cast<std::int64_t>(relay) - static_cast<std::int64_t>(site + 5U));
    std::memcpy(h.patch + 1, &jmpRel, 4U);
    for (std::size_t i = 5U; i < effectiveLen; ++i) {
        h.patch[i] = 0x90U;
    }
    return true;
}

bool FinalizeAndInstallAll() noexcept {
    std::lock_guard<std::mutex> lk(g_mx);
    if (!g_codeArena || g_sealed || g_hookCount == 0U) return false;

    DWORD oldProt = 0;
    if (!::VirtualProtect(reinterpret_cast<void*>(g_codeArena), kCodeArenaSize,
                          PAGE_EXECUTE_READ, &oldProt)) {
        return false;
    }
    ::FlushInstructionCache(::GetCurrentProcess(), reinterpret_cast<void*>(g_codeArena), kCodeArenaSize);
    g_sealed = true;

    for (std::size_t i = 0; i < g_hookCount; ++i) {
        HookEntry& h = g_hooks[i];
        if (!h.prepared || !h.site) continue;
        if (!AtomicSwapBytesAligned(h.site, h.patch, h.patchLen)) {
            for (std::size_t r = i; r > 0; --r) {
                HookEntry& prev = g_hooks[r - 1];
                if (prev.active && prev.site) {
                    AtomicSwapBytesAligned(prev.site, prev.orig, prev.patchLen);
                    prev.active = false;
                }
            }
            return false;
        }
        h.active = true;
    }
    return true;
}

void RemoveAllHooks() noexcept {
    std::lock_guard<std::mutex> lk(g_mx);
    for (std::size_t i = g_hookCount; i > 0; --i) {
        HookEntry& h = g_hooks[i - 1];
        if (!h.active || !h.site) continue;
        const auto* cur = reinterpret_cast<const std::uint8_t*>(h.site);
        if (std::memcmp(cur, h.patch, h.patchLen) == 0) {
            AtomicSwapBytesAligned(h.site, h.orig, h.patchLen);
        } else {
            h.externallyChained = true;
        }
        h.active = false;
    }
}

} // namespace dynres::hook
