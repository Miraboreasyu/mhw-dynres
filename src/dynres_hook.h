#pragma once
// ============================================================================
//  Standalone Quiescence-Safe W^X Hook Engine for `mhw_dynres`
//  - Supports 5..8-byte aligned atomic CAS detours (`E9 rel32` + NOP padding)
//  - Chains cleanly over existing canonical E9 / FF 25 detours
//  - Seals code arena as PAGE_EXECUTE_READ (zero permanent RWX memory)
// ============================================================================
#include <cstddef>
#include <cstdint>

namespace dynres::hook {

bool InitArena(std::uintptr_t lo, std::uintptr_t hi) noexcept;

// Prepare a 5..8-byte aligned atomic detour (site must be 8-byte aligned; supports E9/FF25 chaining).
bool PrepareDetour(std::uintptr_t      site,
                   std::size_t         patchLen,
                   void*               detourFn,
                   void**              outOrigTrampoline,
                   const std::uint8_t* expectedBytes) noexcept;

// Seal trampoline arena PAGE_EXECUTE_READ and atomically activate all prepared hooks.
bool FinalizeAndInstallAll() noexcept;

// Restore unchained hooks cleanly (leaves externally chained relays valid if another mod wrapped us).
void RemoveAllHooks() noexcept;

} // namespace dynres::hook
