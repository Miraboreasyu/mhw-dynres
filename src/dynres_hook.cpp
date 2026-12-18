#include "dynres_hook.h"

#include "mhw_hook/detour.h"

namespace dynres::hook {
namespace {

mhw_hook::DetourEngine g_engine;

} // namespace

bool InitArena(std::uintptr_t lo, std::uintptr_t hi) noexcept {
    return g_engine.Init(lo, hi, /*poolPages=*/1U);
}

bool PrepareDetour(std::uintptr_t      site,
                   std::size_t         patchLen,
                   void*               detourFn,
                   void**              outOrigTrampoline,
                   const std::uint8_t* expectedBytes) noexcept {
    return g_engine.PrepareBatch(
        site, patchLen, detourFn, outOrigTrampoline, expectedBytes, /*require8ByteAligned=*/true);
}

bool FinalizeAndInstallAll() noexcept {
    return g_engine.SealAndActivateBatch();
}

void RemoveAllHooks() noexcept {
    g_engine.RemoveAll();
}

} // namespace dynres::hook
