/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

// The cache policy of memory instructions (docs/Hardware/AMD/GcnShaderIsa.md 5.7 and 5.9.2): the individual glc/slc/dlc bits of GFX6 to
// GFX11 and the scope / temporal-hint field (cpol) of GFX12 and later, with the nv bit and cache fill size of GFX12.5 and GFX13.
//
// cache_policy() turns what a caller wants (the scope at which the access must be coherent, a temporal hint, whether an atomic returns the
// old value) into the bits of the target, applying the per-generation meanings of 5.7: a coherent load is glc on GFX6 to GFX9, glc + dlc
// on GFX10/10.3 and glc on GFX11; a non-temporal access adds slc (and dlc on GFX11); an atomic that returns its pre-op value sets glc
// before GFX12 and th bit 0 from GFX12 on.
#pragma once

#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaGeneration.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_isa {

// The cache-policy bits of one memory instruction. The assembler refuses bits the target does not have.
struct CachePolicy {
  bool glc = false, slc = false, dlc = false;   // GFX6 to GFX11 (dlc from GFX10)
  uint8_t scope = 0;                            // GFX12+: 0 CU, 1 shader engine, 2 device, 3 system
  uint8_t th = 0;                               // GFX12+: temporal hint, 0-7 (5.7 table)
  bool nv = false;                              // GFX12.5, GFX13: non-volatile (VBUFFER, VFLAT)
  uint8_t fill_size = 0;                        // GFX13: cache fill size on a miss, 0 256 bytes, 1 128, 2 64, 3 32 (taken as 64)
};

// GFX12 cpol scope values (5.7).
inline constexpr uint8_t kScopeCu = 0, kScopeShaderEngine = 1, kScopeDevice = 2, kScopeSystem = 3;
// GFX12 th values (5.7). Loads: RT, NT, HT, LU, NT_RT, RT_NT, NT_HT. Stores: RT, NT, HT, WB, NT_RT, RT_NT, NT_HT, NT_WB.
inline constexpr uint8_t kThRegular = 0, kThNonTemporal = 1, kThHighTemporal = 2, kThLastUse = 3, kThWriteBack = 3;
inline constexpr uint8_t kThNtRt = 4, kThRtNt = 5, kThNtHt = 6, kThNtWb = 7;
// GFX12 atomics: th is a bit field (5.7).
inline constexpr uint8_t kThAtomicReturn = 1u << 0, kThAtomicNonTemporal = 1u << 1, kThAtomicCascade = 1u << 2;
// GFX12.5 prefetch th values (5.9.2).
enum class PrefetchHint : uint8_t {
  RtSpeculative = 0, RtNonSpeculative = 1, HtSpeculative = 2, HtNonSpeculative = 3, NtRtSpeculative = 4, RtNtSpeculative = 5,
  NtHtSpeculative = 6,
};

// What kind of access an instruction makes.
enum class MemAccess : uint8_t { Load, Store, Atomic, AtomicReturn, ScalarLoad };
// The scope at which the access must be coherent (the GFX12 scope values).
enum class MemScope : uint8_t { Cu = 0, ShaderEngine = 1, Device = 2, System = 3 };
// The temporal hint. Before GFX12 only NonTemporal has bits (slc, plus dlc on GFX11); the others read as regular there.
enum class MemTemporal : uint8_t { Regular, NonTemporal, HighTemporal, LastUse };

// The bits of the access on `target`; empty when the target cannot express it: a coherent scalar load on GFX6/7 (SMEM has no glc before
// GFX8), a last-use hint on a store or a high-temporal/last-use hint on an atomic on GFX12+ (5.7 defines none), or MemAccess::ScalarLoad
// with a hint other than Regular before GFX12 (SMEM has no slc).
[[nodiscard]] Optional<CachePolicy> cache_policy(const IsaTarget& target, MemAccess access, MemScope scope, MemTemporal temporal = MemTemporal::Regular);

// GFX12.5 prefetches (s_prefetch_*, global_prefetch / flat_prefetch): th = the hint, scope as given. Empty before GFX12.5.
[[nodiscard]] Optional<CachePolicy> prefetch_policy(const IsaTarget& target, PrefetchHint hint, MemScope scope);

// GFX6: 8- and 16-bit stores need glc set (5.7, a hardware quirk). Returns `policy` with glc set when the target needs it.
CachePolicy narrow_store_policy(const IsaTarget& target, CachePolicy policy);

// Whether th = 3 with scope = 3 (system): the GFX12 "bypass" combination (LLVM TH_BYPASS).
constexpr bool is_bypass(const CachePolicy& p) { return p.th == 3 && p.scope == 3; }

}  // namespace hardware::amd_isa
