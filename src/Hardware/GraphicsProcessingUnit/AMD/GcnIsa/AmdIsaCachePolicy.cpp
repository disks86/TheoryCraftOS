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

#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaCachePolicy.hpp"

namespace hardware::amd_isa {

namespace {

// GFX6 to GFX11 (5.7, the glc/slc/dlc table and Mesa's choices below it).
Optional<CachePolicy> legacy_policy(const IsaTarget& t, MemAccess access, MemScope scope, MemTemporal temporal) {
  CachePolicy p;
  const bool gfx10 = t.level == GfxLevel::Gfx10 || t.level == GfxLevel::Gfx10_3;
  const bool gfx11 = at_least(t, GfxLevel::Gfx11);
  const bool beyond_cu = scope != MemScope::Cu;
  const bool device = scope == MemScope::Device || scope == MemScope::System;
  const bool non_temporal = temporal == MemTemporal::NonTemporal;
  switch (access) {
    case MemAccess::ScalarLoad:
      // SMEM has no slc on any of these levels, and glc only from GFX8 on.
      if (temporal != MemTemporal::Regular) [[unlikely]] return {};
      if (beyond_cu && below(t, GfxLevel::Gfx8)) [[unlikely]] return {};
      p.glc = beyond_cu;
      p.dlc = gfx10 && device;
      return p;
    case MemAccess::Load:
      // Coherent loads: glc (GFX6-9, GFX11); on GFX10 glc alone is shader-array scope and glc + dlc device scope.
      p.glc = beyond_cu;
      p.dlc = gfx10 && device;
      break;
    case MemAccess::Store:
      // GFX6 stores need glc for device scope; GFX7-9 and GFX11 stores are device scope anyway; GFX10 glc on a store is device scope.
      p.glc = beyond_cu && (t.level == GfxLevel::Gfx6 || gfx10);
      break;
    case MemAccess::Atomic:
      break;
    case MemAccess::AtomicReturn:
      p.glc = true;   // return the pre-op value
      break;
  }
  if (non_temporal) {
    p.slc = true;
    p.dlc = p.dlc || gfx11;   // GFX11: dlc is non-temporal in the MALL
  }
  return p;
}

}  // namespace

Optional<CachePolicy> cache_policy(const IsaTarget& t, MemAccess access, MemScope scope, MemTemporal temporal) {
  if (below(t, GfxLevel::Gfx12)) return legacy_policy(t, access, scope, temporal);
  CachePolicy p;
  p.scope = static_cast<uint8_t>(scope);
  switch (access) {
    case MemAccess::Load:
    case MemAccess::ScalarLoad:
      // RT 0, NT 1, HT 2, LU 3 (SMEM carries only the two low th bits, which hold all four).
      p.th = temporal == MemTemporal::Regular ? kThRegular
           : temporal == MemTemporal::NonTemporal ? kThNonTemporal
           : temporal == MemTemporal::HighTemporal ? kThHighTemporal
           : kThLastUse;
      return p;
    case MemAccess::Store:
      if (temporal == MemTemporal::LastUse) [[unlikely]] return {};   // stores have no last-use hint (th 3 is write-back)
      p.th = temporal == MemTemporal::Regular ? kThRegular : temporal == MemTemporal::NonTemporal ? kThNonTemporal : kThHighTemporal;
      return p;
    case MemAccess::Atomic:
    case MemAccess::AtomicReturn:
      if (temporal == MemTemporal::HighTemporal || temporal == MemTemporal::LastUse) [[unlikely]] return {};
      p.th = static_cast<uint8_t>((access == MemAccess::AtomicReturn ? kThAtomicReturn : 0u) |
                                  (temporal == MemTemporal::NonTemporal ? kThAtomicNonTemporal : 0u));
      return p;
  }
  return {};
}

Optional<CachePolicy> prefetch_policy(const IsaTarget& t, PrefetchHint hint, MemScope scope) {
  if (below(t, GfxLevel::Gfx12_5)) [[unlikely]] return {};
  CachePolicy p;
  p.th = static_cast<uint8_t>(hint);
  p.scope = static_cast<uint8_t>(scope);
  return p;
}

CachePolicy narrow_store_policy(const IsaTarget& t, CachePolicy policy) {
  if (t.level == GfxLevel::Gfx6) policy.glc = true;
  return policy;
}

}  // namespace hardware::amd_isa
