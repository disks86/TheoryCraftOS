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

#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaApertures.hpp"

namespace hardware::amd_isa {

namespace {

constexpr uint64_t kSharedHigh = 0x2000'0000'0000'0000ull;
constexpr uint64_t kPrivateHigh = 0x1000'0000'0000'0000ull;
constexpr uint64_t kGfx7PrivateBase = 0x2000'0001'0000'0000ull;
constexpr uint64_t kKfdShared = 1ull << 48;
constexpr uint64_t kKfdPrivate = 2ull << 48;
constexpr uint64_t kGfx125PrivateSize = 1ull << 57;

// The levels with the GFX9-to-GFX12.0 apertures (the CDNA cores have level Gfx9).
constexpr bool gfx9_to_gfx12(const IsaTarget& t) { return at_least(t, GfxLevel::Gfx9) && below(t, GfxLevel::Gfx12_5); }

// SH_MEM_CONFIG fields (section 9 for GFX9 and GFX12.1; the GFX10-12.0 positions are those of the family register lists).
constexpr uint32_t kGfx9AlignUnaligned = 3u << 3, kGfx9RetryDisable = 1u << 12;
constexpr uint32_t kAlignUnaligned = 3u << 2, kInitialInstPrefetch3 = 3u << 14;
constexpr uint32_t kGfx125AlignUnaligned = 1u << 2, kGfx125F8Mode = 1u << 8, kGfx125RetryDisable = 1u << 19;

}  // namespace

Optional<uint32_t> gpu_va_bits(const IsaTarget& t) {
  if (below(t, GfxLevel::Gfx9)) return 40u;
  if (below(t, GfxLevel::Gfx12_5)) return 48u;
  if (t.level == GfxLevel::Gfx12_5) return 57u;
  return {};
}

Optional<FlatApertures> flat_apertures(const IsaTarget& t, ApertureOwner owner) {
  if (t.level == GfxLevel::Gfx7 || t.level == GfxLevel::Gfx8) {
    return FlatApertures{kSharedHigh, kApertureSize, kGfx7PrivateBase, kApertureSize};
  }
  if (gfx9_to_gfx12(t)) {
    if (owner == ApertureOwner::Amdkfd) return FlatApertures{kKfdShared, kApertureSize, kKfdPrivate, kApertureSize};
    return FlatApertures{kSharedHigh, kApertureSize, kPrivateHigh, kApertureSize};
  }
  if (t.level == GfxLevel::Gfx12_5) return FlatApertures{kSharedHigh, kApertureSize, kPrivateHigh, kGfx125PrivateSize};
  return {};
}

FlatSegment classify_flat_address(const FlatApertures& a, uint64_t address) {
  // Unsigned differences: an address below the base wraps to a large value and fails the size test.
  if (address - a.shared_base < a.shared_size) return FlatSegment::Shared;
  if (address - a.private_base < a.private_size) return FlatSegment::Private;
  return FlatSegment::Global;
}

Optional<uint32_t> sh_mem_bases(const IsaTarget& t, const FlatApertures& a) {
  constexpr uint64_t kLow48 = (1ull << 48) - 1;
  if ((a.shared_base & kLow48) != 0) [[unlikely]] return {};
  const uint32_t shared = static_cast<uint32_t>(a.shared_base >> 48);
  if (t.level == GfxLevel::Gfx7 || t.level == GfxLevel::Gfx8) {
    // The only layout the document gives puts the private aperture 4 GiB above the shared one, inside the same 2^48 window: both
    // fields then hold the same top 16 bits.
    if (a.private_base != a.shared_base + kApertureSize) [[unlikely]] return {};
    return shared | shared << 16;
  }
  if (gfx9_to_gfx12(t)) {
    if ((a.private_base & kLow48) != 0) [[unlikely]] return {};
    return static_cast<uint32_t>(a.private_base >> 48) | shared << 16;
  }
  if (t.level == GfxLevel::Gfx12_5) {
    if ((a.private_base & ((1ull << 58) - 1)) != 0) [[unlikely]] return {};
    return static_cast<uint32_t>(a.private_base >> 58) << 10 | shared << 16;
  }
  return {};
}

Optional<uint32_t> sh_mem_bases_kfd_init(const IsaTarget& t) {
  if (below(t, GfxLevel::Gfx8) || at_least(t, GfxLevel::Gfx11)) return {};
  return 0x6000u | 0x6000u << 16;
}

Optional<uint32_t> sh_mem_config(const IsaTarget& t, ApertureOwner owner, bool noretry) {
  if (t.level == GfxLevel::Gfx9) return kGfx9AlignUnaligned | (noretry ? kGfx9RetryDisable : 0u);
  switch (t.level) {
    case GfxLevel::Gfx10:
    case GfxLevel::Gfx10_3:
    case GfxLevel::Gfx11:
    case GfxLevel::Gfx11_5:
    case GfxLevel::Gfx12: return kAlignUnaligned | kInitialInstPrefetch3;
    case GfxLevel::Gfx12_5:
      return kGfx125AlignUnaligned | kInitialInstPrefetch3 | kGfx125RetryDisable | (owner == ApertureOwner::Amdkfd ? kGfx125F8Mode : 0u);
    default: return {};
  }
}

Optional<GcRegister> sh_mem_bases_register(const IsaTarget& t) {
  switch (t.level) {
    case GfxLevel::Gfx7:
    case GfxLevel::Gfx8: return GcRegister{0x230A, 0};
    case GfxLevel::Gfx9: return GcRegister{0x030A, 0};
    case GfxLevel::Gfx10:
    case GfxLevel::Gfx10_3: return GcRegister{0x10AA, 0};
    case GfxLevel::Gfx11:
    case GfxLevel::Gfx11_5:
    case GfxLevel::Gfx12:
    case GfxLevel::Gfx12_5: return GcRegister{0x09E3, 1};
    default: return {};
  }
}

Optional<GcRegister> sh_mem_config_register(const IsaTarget& t) {
  const Optional<GcRegister> bases = sh_mem_bases_register(t);
  if (!bases) [[unlikely]] return {};
  // SH_MEM_CONFIG is three dwords after SH_MEM_BASES up to GFX10.3 and the next dword from GFX11.
  const uint32_t step = below(t, GfxLevel::Gfx11) ? 3u : 1u;
  return GcRegister{bases->offset + step, bases->base_index};
}

Optional<uint64_t> private_to_generic(const IsaTarget& t, uint64_t base, uint32_t lane, bool wave32, uint32_t offset) {
  if (t.level != GfxLevel::Gfx12_5 && t.level != GfxLevel::Gfx13) [[unlikely]] return {};
  if (!wave32 && t.level == GfxLevel::Gfx12_5) [[unlikely]] return {};
  const uint32_t lanes = wave32 ? 32u : 64u;
  if (lane >= lanes) [[unlikely]] return {};
  const uint32_t shift = wave32 ? 52u : 51u;   // 57 - log2(wave size)
  constexpr uint64_t kLimit = 1ull << 57;
  if (base >= kLimit) [[unlikely]] return {};
  const uint64_t lane_part = static_cast<uint64_t>(lane) << shift;   // below 2^57
  const uint64_t sum = base + offset;                                // base < 2^57, offset < 2^32: no wrap
  if (sum >= kLimit - lane_part) [[unlikely]] return {};
  return sum + lane_part;
}

Optional<uint32_t> generic_to_private(const IsaTarget& t, uint64_t base, uint64_t generic) {
  if (t.level != GfxLevel::Gfx12_5 && t.level != GfxLevel::Gfx13) [[unlikely]] return {};
  return static_cast<uint32_t>(generic) - static_cast<uint32_t>(base);
}

}  // namespace hardware::amd_isa
