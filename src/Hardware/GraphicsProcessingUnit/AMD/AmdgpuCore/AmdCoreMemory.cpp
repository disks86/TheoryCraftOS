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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreMemory.hpp"

namespace hardware::amd_core {
namespace {

constexpr uint32_t v(uint32_t major, uint32_t minor, uint32_t revision) { return ip_version(major, minor, revision); }

bool base_is(IpVersion gc, uint32_t version) { return gc.base() == version; }
bool base_in(IpVersion gc, uint32_t first, uint32_t last) { return gc.base() >= first && gc.base() <= last; }

constexpr uint64_t align_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }
constexpr uint64_t align_down(uint64_t value, uint64_t alignment) { return value & ~(alignment - 1); }
// align_up without wrapping: false when the result would not fit.
bool align_up_checked(uint64_t value, uint64_t alignment, uint64_t* out) {
  if (value > ~uint64_t{0} - (alignment - 1)) [[unlikely]] return false;
  *out = align_up(value, alignment);
  return true;
}

bool is_gc9_4(IpVersion gc) { return gc.major == 9 && gc.minor == 4; }
bool is_gc12_1(IpVersion gc) { return gc.major == 12 && gc.minor == 1; }

uint64_t fragment_bits(uint8_t fragment) { return (uint64_t{fragment} << pte::kFragmentShift) & pte::kFragmentMask; }

}  // namespace

GmcGeneration gmc_generation(Family family, IpVersion gc) {
  switch (family) {
    case Family::kSi: return GmcGeneration::kGmc6;
    case Family::kCik: return GmcGeneration::kGmc7;
    case Family::kVi: return GmcGeneration::kGmc8;
    default: break;
  }
  switch (gc.major) {
    case 9: return GmcGeneration::kGc9;
    case 10: return GmcGeneration::kGc10;
    case 11: return GmcGeneration::kGc11;
    case 12: return gc.minor == 0 ? GmcGeneration::kGc12_0 : GmcGeneration::kGc12_1;
    default: return GmcGeneration::kUnknown;
  }
}

bool addressing_profile(GmcGeneration generation, IpVersion gc, AddressingProfile* out) {
  AddressingProfile p;
  p.pte_address_mask = 0x0000FFFFFFFFF000ull;   // bits 47:12
  switch (generation) {
    case GmcGeneration::kGmc6:
    case GmcGeneration::kGmc7:
    case GmcGeneration::kGmc8:
      // 40-bit DMA (Linux commit 403475be6d8b for SI) and a 40-bit VM space (9.3). The MC width of these parts is not in the document
      // (status file): the 40-bit space is used for it as well.
      p.dma_mask_bits = 40;
      p.mc_bits = 40;
      p.va_bits = 40;
      break;
    case GmcGeneration::kGc9:
      p.dma_mask_bits = gc.base() >= v(9, 4, 2) ? 48 : 44;
      p.mc_bits = 48;
      p.va_bits = 48;
      break;
    case GmcGeneration::kGc10:
    case GmcGeneration::kGc11:
    case GmcGeneration::kGc12_0:
      p.dma_mask_bits = 44;
      p.mc_bits = 48;
      p.va_bits = 48;
      break;
    case GmcGeneration::kGc12_1:
      p.dma_mask_bits = 52;
      p.mc_bits = 57;
      p.va_bits = 57;
      p.pte_address_mask = 0x000FFFFFFFFFF000ull;   // bits 51:12
      break;
    default:
      return false;
  }
  *out = p;
  return true;
}

// --- A7 ------------------------------------------------------------------------------------------------------------------------------

AtomicsPlan pcie_atomics_plan(const AtomicsDevice& device) {
  AtomicsPlan plan;
  if (device.virtual_function) return plan;   // a VF does not request them
  const bool internal_path = (device.apu && device.gc.base() > v(9, 0, 0)) || (is_gc12_1(device.gc) && device.xgmi_cpu_attached);
  plan.assumed_supported = internal_path;
  plan.request = !internal_path;
  return plan;
}

AtomicsLinkFlags atomics_link_flags(const AtomicsDevice& device, bool atomics_supported, bool devcap2_completer32, bool devcap2_completer64,
                                    bool xgmi_link) {
  AtomicsLinkFlags flags;
  if (xgmi_link) return flags;
  flags.gpu_link_no_atomics = !atomics_supported || device.chip == Chip::kHawaii;
  flags.cpu_link_no_atomics = !devcap2_completer32 && !devcap2_completer64;
  return flags;
}

bool compute_needs_atomics(const AtomicsDevice& device) {
  if (device.virtual_function) return false;
  if (device.family == Family::kCik || device.family == Family::kVi) return device.chip != Chip::kHawaii;
  if (family_is_legacy(device.family)) return false;   // SI: no compute device
  return device.gc.base() >= v(10, 1, 1);
}

Optional<uint32_t> mec_atomics_free_version(IpVersion gc, bool rs64_firmware) {
  if (gc.major == 10) {
    if (base_is(gc, v(10, 3, 7))) return Optional<uint32_t>(3u);
    if (base_is(gc, v(10, 3, 6))) return Optional<uint32_t>(14u);
    if (gc.base() >= v(10, 3, 0)) return Optional<uint32_t>(92u);
    if (gc.base() >= v(10, 1, 1)) return Optional<uint32_t>(145u);
    return {};
  }
  if (gc.major == 11) return rs64_firmware ? Optional<uint32_t>(509u) : Optional<uint32_t>();
  if (gc.major == 12) return Optional<uint32_t>(2090u);
  return {};
}

bool compute_offered(const AtomicsDevice& device, bool atomics_supported, uint32_t mec_firmware_version, bool rs64_firmware) {
  if (!compute_needs_atomics(device) || atomics_supported) return true;
  if (family_is_legacy(device.family)) return false;
  const Optional<uint32_t> threshold = mec_atomics_free_version(device.gc, rs64_firmware);
  return threshold.has_value() && mec_firmware_version >= threshold.value();
}

// --- E1 ------------------------------------------------------------------------------------------------------------------------------

GartPlacement gart_placement(GmcGeneration generation) {
  switch (generation) {
    case GmcGeneration::kGc11: return GartPlacement::kHigh;
    case GmcGeneration::kGmc6:
    case GmcGeneration::kGc12_0:
    case GmcGeneration::kGc12_1: return GartPlacement::kLow;
    default: return GartPlacement::kBestFit;
  }
}

Optional<uint64_t> default_gart_bytes(GmcGeneration generation, IpVersion gc) {
  if (gmc_is_legacy(generation) || generation == GmcGeneration::kUnknown) return {};
  static constexpr uint32_t kScanoutFromGart[] = {v(9, 1, 0), v(9, 2, 2), v(9, 3, 0), v(10, 3, 1), v(10, 3, 3), v(10, 3, 6), v(10, 3, 7)};
  for (const uint32_t version : kScanoutFromGart) {
    if (gc.base() == version) return Optional<uint64_t>(kGiB);
  }
  return Optional<uint64_t>(512 * kMiB);
}

McLayoutError place_mc_windows(const McLayoutInput& input, McLayout* out) {
  AddressingProfile profile;
  if (!addressing_profile(input.generation, input.gc, &profile)) [[unlikely]] return McLayoutError::kUnknownGeneration;
  if (input.vram_bytes == 0) [[unlikely]] return McLayoutError::kNoVram;
  if (input.gart_bytes == 0) [[unlikely]] return McLayoutError::kNoGart;
  McLayout layout;
  // max_mc = min(MC mask, start of the VA hole - 1); the GMC 6 to 8 VM space has no hole.
  layout.max_mc = profile.mc_mask();
  if (!gmc_is_legacy(input.generation)) {
    const uint64_t hole = va_hole_start(profile.va_bits) - 1;
    layout.max_mc = hole < layout.max_mc ? hole : layout.max_mc;
  }
  // 1. VRAM.
  uint64_t node_offset = 0;
  if (input.xgmi_node_segment_bytes != 0) {
    if (__builtin_mul_overflow(uint64_t{input.xgmi_physical_node}, input.xgmi_node_segment_bytes, &node_offset)) [[unlikely]] {
      return McLayoutError::kVramOutsideMc;
    }
  }
  layout.vram_start = input.pdb0 ? node_offset : input.fb_location_base + node_offset;
  if (layout.vram_start < node_offset || layout.vram_start > layout.max_mc ||
      input.vram_bytes - 1 > layout.max_mc - layout.vram_start) [[unlikely]] {
    return McLayoutError::kVramOutsideMc;
  }
  layout.vram_end = layout.vram_start + input.vram_bytes - 1;
  // 2. GART.
  uint64_t size = input.gart_bytes;
  if (input.pdb0) {
    uint64_t hive_end = layout.vram_end + 1;
    if (input.xgmi_node_count != 0 && input.xgmi_node_segment_bytes != 0) {
      if (__builtin_mul_overflow(uint64_t{input.xgmi_node_count}, input.xgmi_node_segment_bytes, &hive_end)) [[unlikely]] {
        return McLayoutError::kNoRoomForGart;
      }
    }
    if (!align_up_checked(hive_end, 8 * kGiB, &layout.gart_start) || layout.gart_start > layout.max_mc ||
        size - 1 > layout.max_mc - layout.gart_start) [[unlikely]] {
      return McLayoutError::kNoRoomForGart;
    }
  } else {
    const uint64_t size_bf = layout.vram_start;
    uint64_t above = 0;
    uint64_t size_af = 0;
    if (align_up_checked(layout.vram_end + 1, 4 * kGiB, &above) && above <= layout.max_mc) size_af = layout.max_mc + 1 - above;
    const uint64_t room = size_bf > size_af ? size_bf : size_af;
    size = size < room ? size : room;
    if (size == 0) [[unlikely]] return McLayoutError::kNoRoomForGart;
    const uint64_t high = layout.max_mc - size + 1;
    uint64_t start = 0;
    switch (gart_placement(input.generation)) {
      case GartPlacement::kHigh:
        start = high;
        break;
      case GartPlacement::kLow:
        start = size <= size_bf ? 0 : align_up(layout.vram_end, 4 * kGiB);
        break;
      case GartPlacement::kBestFit:
        start = ((size_bf >= size && size_bf < size_af) || size_af < size) ? 0 : high;
        break;
    }
    layout.gart_start = align_down(start, 4 * kGiB);
    if (layout.gart_start > layout.max_mc || size - 1 > layout.max_mc - layout.gart_start) [[unlikely]] return McLayoutError::kNoRoomForGart;
  }
  layout.gart_bytes = size;
  layout.gart_end = layout.gart_start + size - 1;
  // The two windows must not overlap.
  if (layout.gart_start <= layout.vram_end && layout.vram_start <= layout.gart_end) [[unlikely]] return McLayoutError::kNoRoomForGart;
  // 3. AGP: only on request, never on a VF, on GC 11 only below 11.5; the larger of the two gaps beside VRAM, aligned to 16 GiB.
  const bool agp_allowed = input.agp_requested && !input.virtual_function &&
                           !(input.generation == GmcGeneration::kGc11 && input.gc.base() >= v(11, 5, 0));
  if (agp_allowed) {
    uint64_t bf_low = 0, bf_end = layout.vram_start, af_low = layout.vram_end + 1, af_end = layout.max_mc + 1;
    if (layout.vram_start > layout.gart_start) {
      bf_low = layout.gart_end + 1;
    } else {
      af_end = layout.gart_start;
    }
    uint64_t bf_start = 0, af_start = 0, bf_size = 0, af_size = 0;
    if (align_up_checked(bf_low, 16 * kGiB, &bf_start) && bf_start < bf_end) bf_size = bf_end - bf_start;
    if (align_up_checked(af_low, 16 * kGiB, &af_start) && af_start < af_end) af_size = af_end - af_start;
    const bool after = af_size > bf_size;
    const uint64_t agp_size = after ? af_size : bf_size;
    if (agp_size != 0) {
      layout.agp_start = after ? af_start : bf_start;
      layout.agp_bytes = agp_size;
      layout.agp_end = layout.agp_start + agp_size - 1;
    }
  }
  *out = layout;
  return McLayoutError::kNone;
}

StolenVram stolen_vram(const StolenVramInput& input) {
  StolenVram result;
  if (input.virtual_function || !input.has_display) return result;
  uint64_t size = input.scanout_bytes;
  if (input.keep_9mib && size < 9 * kMiB) size = 9 * kMiB;
  if (size == 0) return result;
  if (input.vram_bytes < size || input.vram_bytes - size < 8 * kMiB) return result;   // less than 8 MiB would be left
  result.first_bytes = size < 9 * kMiB ? size : 9 * kMiB;
  result.rest_bytes = size - result.first_bytes;
  return result;
}

bool stolen_vram_keeps_9mib(Chip chip, IpVersion gc, bool apple_vram_at_mc0) {
  if (apple_vram_at_mc0 || chip == Chip::kVega10 || chip == Chip::kRaven || chip == Chip::kRenoir) return true;
  return base_is(gc, v(9, 0, 1)) || base_is(gc, v(9, 1, 0)) || base_is(gc, v(9, 2, 2)) || base_is(gc, v(9, 3, 0));
}

// --- E2 ------------------------------------------------------------------------------------------------------------------------------

bool vram_mc_to_bus(const McLayout& layout, uint64_t fb_offset_register, uint64_t mc, uint64_t* bus) {
  if (mc < layout.vram_start || mc > layout.vram_end) [[unlikely]] return false;
  const uint64_t base = (fb_offset_register & 0xFFFFFF) << 24;
  const uint64_t offset = mc - layout.vram_start;
  if (offset > ~uint64_t{0} - base) [[unlikely]] return false;
  *bus = base + offset;
  return true;
}

Optional<uint64_t> va_fold(uint64_t address, uint8_t va_bits) {
  if (va_bits < 32 || va_bits > 63) [[unlikely]] return {};
  if (address < va_hole_start(va_bits)) return Optional<uint64_t>(address);
  if (address >= va_hole_end(va_bits)) return Optional<uint64_t>(address & ((uint64_t{1} << va_bits) - 1));
  return {};
}

// --- E3 ------------------------------------------------------------------------------------------------------------------------------

bool uses_translate_further(IpVersion gc, uint8_t pci_revision) {
  if (base_is(gc, v(9, 1, 0)) || base_is(gc, v(9, 2, 2))) return pci_revision >= 2;
  if (base_in(gc, v(9, 4, 1), v(9, 4, 4)) || base_is(gc, v(9, 5, 0))) return true;
  return is_gc12_1(gc);
}

bool page_table_geometry(GmcGeneration generation, IpVersion gc, uint8_t pci_revision, PageTableGeometry* out, uint8_t legacy_block_size,
                         uint64_t legacy_vm_bytes) {
  PageTableGeometry g;
  if (gmc_is_legacy(generation)) {
    // Two levels: one directory, one table of 1 << block_size entries; the block size comes from the VM size (per-generation documents).
    if (legacy_block_size < 9 || legacy_vm_bytes == 0 || (legacy_vm_bytes & (legacy_vm_bytes - 1)) != 0) [[unlikely]] return false;
    const uint32_t vm_bits = 63u - static_cast<uint32_t>(__builtin_clzll(legacy_vm_bytes));
    if (vm_bits > 40 || vm_bits <= 12u + legacy_block_size) [[unlikely]] return false;
    g.levels = 2;
    g.block_size = legacy_block_size;
    g.va_bits = static_cast<uint8_t>(vm_bits);
    g.root_index_bits = static_cast<uint8_t>(vm_bits - 12 - legacy_block_size);
    g.vm_bytes = legacy_vm_bytes;
    g.page_table_depth = 1;
    g.page_table_block_size = static_cast<uint8_t>(legacy_block_size - 9);
  } else {
    g.block_size = 9;
    g.translate_further = uses_translate_further(gc, pci_revision);
    switch (generation) {
      case GmcGeneration::kGc9:
      case GmcGeneration::kGc10:
      case GmcGeneration::kGc11:
      case GmcGeneration::kGc12_0:
        g.va_bits = 48;
        // Raven/Picasso with translate-further: three levels for 128 TiB + 512 GiB, rounded up to a power of two (capped at 48 bits).
        g.levels = (generation == GmcGeneration::kGc9 && g.translate_further && (base_is(gc, v(9, 1, 0)) || base_is(gc, v(9, 2, 2)))) ? 3 : 4;
        break;
      case GmcGeneration::kGc12_1:
        g.va_bits = 57;
        g.levels = 5;
        break;
      default:
        return false;
    }
    g.vm_bytes = uint64_t{1} << g.va_bits;
    g.root_index_bits = static_cast<uint8_t>(g.va_bits - g.entry_shift(static_cast<PtLevel>(g.levels - 1)));
    g.page_table_depth = static_cast<uint8_t>(g.translate_further ? g.levels - 2 : g.levels - 1);
    g.page_table_block_size = g.translate_further ? 9 : static_cast<uint8_t>(g.block_size - 9);
    g.bank_select = g.translate_further ? 12 : 9;
    g.bigk_fragment_size = g.translate_further ? 9 : 6;
  }
  g.max_pfn = g.vm_bytes >> 12;
  *out = g;
  return true;
}

// --- E4 ------------------------------------------------------------------------------------------------------------------------------

Optional<uint64_t> mtype_bits(GmcGeneration generation, Mtype mtype) {
  // Values: NC 0, WC 1, CC 2, UC 3 (GC 9 to 11); RW 1 on GC 9 (9.4.x local memory); GC 12.0 NC 0, UC 3; GC 12.1 NC 0, RW 2, UC 3.
  int value = -1;
  uint32_t shift = 0;
  switch (generation) {
    case GmcGeneration::kGc9:
      shift = pte::kMtypeShiftGc9;
      value = mtype == Mtype::kNc ? 0 : mtype == Mtype::kWc || mtype == Mtype::kRw ? 1 : mtype == Mtype::kCc ? 2 : 3;
      break;
    case GmcGeneration::kGc10:
    case GmcGeneration::kGc11:
      shift = pte::kMtypeShiftGc10;
      value = mtype == Mtype::kNc ? 0 : mtype == Mtype::kWc ? 1 : mtype == Mtype::kCc ? 2 : mtype == Mtype::kUc ? 3 : -1;
      break;
    case GmcGeneration::kGc12_0:
      shift = pte::kMtypeShiftGc12;
      value = mtype == Mtype::kNc ? 0 : mtype == Mtype::kUc ? 3 : -1;
      break;
    case GmcGeneration::kGc12_1:
      shift = pte::kMtypeShiftGc12;
      value = mtype == Mtype::kNc ? 0 : mtype == Mtype::kRw ? 2 : mtype == Mtype::kUc ? 3 : -1;
      break;
    default:
      return {};
  }
  if (value < 0) return {};
  return Optional<uint64_t>(uint64_t(value) << shift);
}

Optional<Mtype> mtype_of(GmcGeneration generation, uint64_t entry) {
  switch (generation) {
    case GmcGeneration::kGc9: {
      static constexpr Mtype kGc9[] = {Mtype::kNc, Mtype::kWc, Mtype::kCc, Mtype::kUc};
      return Optional<Mtype>(kGc9[(entry >> pte::kMtypeShiftGc9) & 3]);
    }
    case GmcGeneration::kGc10:
    case GmcGeneration::kGc11: {
      static constexpr Mtype kGc10[] = {Mtype::kNc, Mtype::kWc, Mtype::kCc, Mtype::kUc};
      const uint64_t value = (entry >> pte::kMtypeShiftGc10) & 7;
      if (value > 3) return {};
      return Optional<Mtype>(kGc10[value]);
    }
    case GmcGeneration::kGc12_0:
    case GmcGeneration::kGc12_1: {
      const uint64_t value = (entry >> pte::kMtypeShiftGc12) & 3;
      if (value == 0) return Optional<Mtype>(Mtype::kNc);
      if (value == 3) return Optional<Mtype>(Mtype::kUc);
      if (value == 2 && generation == GmcGeneration::kGc12_1) return Optional<Mtype>(Mtype::kRw);
      return {};
    }
    default:
      return {};
  }
}

PteError user_pte_flags(GmcGeneration generation, IpVersion gc, const MappingFlags& request, const BufferKind& buffer,
                        const Gc12_1Policy& policy, uint64_t* flags, bool resolved_mtype) {
  if (request.fragment > 31) [[unlikely]] return PteError::kBadFragment;
  uint64_t f = pte::kValid | (request.readable ? pte::kReadable : 0) | (request.writeable ? pte::kWriteable : 0) |
               (request.executable ? pte::kExecutable : 0) | (request.system ? pte::kSystem : 0) | (request.snooped ? pte::kSnooped : 0) |
               (request.tmz ? pte::kTmz : 0) | fragment_bits(request.fragment);
  Mtype mtype = request.mtype;
  switch (generation) {
    case GmcGeneration::kGmc6:
    case GmcGeneration::kGmc7:
    case GmcGeneration::kGmc8:
      // The low bits are common; the MTYPE field of these parts is in the per-generation documents, so only the default is accepted.
      if (request.noalloc) [[unlikely]] return PteError::kNoallocRefused;
      if (mtype != Mtype::kNc) [[unlikely]] return PteError::kBadMtype;
      *flags = f;
      return PteError::kNone;
    case GmcGeneration::kGc9:
      if (is_gc9_4(gc) && !resolved_mtype) return PteError::kGc9_4Locality;
      if (request.noalloc) [[unlikely]] return PteError::kNoallocRefused;
      if (mtype == Mtype::kRw && !is_gc9_4(gc)) [[unlikely]] return PteError::kBadMtype;
      break;
    case GmcGeneration::kGc10:
    case GmcGeneration::kGc11:
      if (mtype == Mtype::kRw) [[unlikely]] return PteError::kBadMtype;
      if (buffer.coherent || buffer.ext_coherent || buffer.uncached) mtype = Mtype::kUc;
      if (request.noalloc) {
        if (gc.base() < v(10, 3, 0)) [[unlikely]] return PteError::kNoallocRefused;
        f |= pte::kNoAlloc;
      }
      break;
    case GmcGeneration::kGc12_0:
      // Bit 58 is DCC here, not NOALLOC (9.4): the request is refused rather than marking the page compressed.
      if (request.noalloc) [[unlikely]] return PteError::kNoallocRefused;
      mtype = buffer.uncached || mtype == Mtype::kUc ? Mtype::kUc : Mtype::kNc;
      f |= (buffer.gfx12_dcc ? pte::kDccGc12 : 0) | pte::kIsPteGc12;
      break;
    case GmcGeneration::kGc12_1: {
      if (request.noalloc) [[unlikely]] return PteError::kNoallocRefused;
      if (mtype == Mtype::kWc || mtype == Mtype::kCc) [[unlikely]] return PteError::kBadMtype;
      const Mtype local = policy.local_override.has_value() ? policy.local_override.value() : (policy.aid_a1 ? Mtype::kRw : Mtype::kNc);
      const Mtype remote = policy.remote_override.has_value() ? policy.remote_override.value() : Mtype::kUc;
      if (buffer.npa) {
        mtype = remote;
        f = (f & ~(pte::kValid | pte::kSystem | pte::kExecutable)) | pte::kSnooped | pte::kPrtGc12 | pte::kBusAtomicsGc12_1;
      } else if (buffer.uncached) {
        mtype = Mtype::kUc;
      } else if (buffer.local_vram) {
        mtype = buffer.ext_coherent && !(policy.aid_a1 || policy.spx) ? Mtype::kUc : local;
      } else {
        mtype = remote;
      }
      f |= pte::kSnooped | pte::kIsPteGc12;
      if (buffer.local_vram || policy.root_port_atomics) f |= pte::kBusAtomicsGc12_1;
      break;
    }
    default:
      return PteError::kUnknownGeneration;
  }
  const Optional<uint64_t> bits = mtype_bits(generation, mtype);
  if (!bits.has_value()) [[unlikely]] return PteError::kBadMtype;
  *flags = f | bits.value();
  return PteError::kNone;
}

bool kernel_pte_flags(GmcGeneration generation, bool system, bool snooped, bool executable, uint64_t* flags) {
  const Optional<uint64_t> uc = mtype_bits(generation, Mtype::kUc);
  if (!uc.has_value()) [[unlikely]] return false;
  *flags = pte::kValid | pte::kReadable | pte::kWriteable | (executable ? pte::kExecutable : 0) | (system ? pte::kSystem : 0) |
           (snooped ? pte::kSnooped : 0) | uc.value() | (gmc_is_gc12(generation) ? pte::kIsPteGc12 : 0);
  return true;
}

bool make_pte(const AddressingProfile& profile, uint64_t page_address, uint64_t flags, uint64_t* entry) {
  if ((page_address & ~profile.pte_address_mask) != 0 || (flags & profile.pte_address_mask) != 0) [[unlikely]] return false;
  *entry = page_address | flags;
  return true;
}

uint64_t pde_pte_bit(GmcGeneration generation) {
  if (gmc_is_gc12(generation)) return pte::kIsPteGc12;
  return gmc_is_legacy(generation) || generation == GmcGeneration::kUnknown ? 0 : pte::kPdePte;
}

uint32_t bfs_shift(GmcGeneration generation) { return gmc_is_gc12(generation) ? pte::kBfsShiftGc12 : pte::kBfsShift; }

bool make_pde(GmcGeneration generation, const AddressingProfile& profile, const PageTableGeometry& geometry, const PdeRequest& request,
              uint64_t* entry) {
  if (generation == GmcGeneration::kUnknown) [[unlikely]] return false;
  const uint64_t mask = generation == GmcGeneration::kGc12_1 ? (profile.pte_address_mask | 0xFC0) : pte::kPdeAddressMask;
  if ((request.table_address & ~mask) != 0 || request.bfs > 31) [[unlikely]] return false;
  uint8_t bfs = request.bfs;
  uint64_t e = request.table_address | pte::kValid | (request.system ? pte::kSystem : 0) | (request.snooped ? pte::kSnooped : 0);
  if (generation == GmcGeneration::kGc12_1) e |= pte::kSnooped;
  if (geometry.translate_further) {
    if (request.level == PtLevel::kPdb1) bfs = 9;
    if (request.level == PtLevel::kPdb0 && generation == GmcGeneration::kGc9) e |= pte::kTranslateFurther;
  }
  if (gmc_is_legacy(generation)) {
    if (bfs != 0) [[unlikely]] return false;   // no BFS field before GC 9
  } else {
    e |= uint64_t{bfs} << bfs_shift(generation);
  }
  *entry = e;
  return true;
}

bool make_pdb0_large_pte(GmcGeneration generation, const AddressingProfile& profile, const PageTableGeometry& geometry,
                         uint64_t page_address, uint64_t flags, uint64_t* entry) {
  const uint64_t marker = pde_pte_bit(generation);
  if (marker == 0) [[unlikely]] return false;
  if ((page_address & ((uint64_t{1} << geometry.entry_shift(PtLevel::kPdb0)) - 1)) != 0) [[unlikely]] return false;
  uint64_t e = 0;
  if (!make_pte(profile, page_address, flags & ~marker, &e)) [[unlikely]] return false;
  if (geometry.translate_further && generation == GmcGeneration::kGc9) {
    if ((e & pte::kValid) == 0) e |= uint64_t{1} << 12;   // PDE_PTE stays clear
  } else {
    e |= marker;
  }
  *entry = e;
  return true;
}

// --- E5 ------------------------------------------------------------------------------------------------------------------------------

Optional<uint64_t> prt_entry(GmcGeneration generation) {
  switch (generation) {
    case GmcGeneration::kGc9:
    case GmcGeneration::kGc10:
    case GmcGeneration::kGc11:
      return Optional<uint64_t>(pte::kPrt | pte::kSnooped | pte::kLog | pte::kSystem);
    case GmcGeneration::kGc12_0:
    case GmcGeneration::kGc12_1:
      return Optional<uint64_t>(pte::kPrtGc12 | pte::kSnooped | pte::kSystem | pte::kIsPteGc12);
    default:
      return {};
  }
}

Optional<uint64_t> no_retry_entry(GmcGeneration generation) {
  switch (generation) {
    case GmcGeneration::kGc9:
    case GmcGeneration::kGc11:
      return Optional<uint64_t>(pte::kValid | pte::kSystem | pte::kPrt);
    case GmcGeneration::kGc10:
      return Optional<uint64_t>(uint64_t{0});
    case GmcGeneration::kGc12_0:
    case GmcGeneration::kGc12_1:
      return Optional<uint64_t>(pte::kSystem | pte::kSnooped);
    default:
      return {};
  }
}

bool retry_resolution_entry(GmcGeneration generation, const AddressingProfile& profile, bool compute_process, bool never_stop_on_faults,
                            uint64_t dummy_page_bus, uint64_t* entry) {
  if (compute_process) {
    const Optional<uint64_t> no_retry = no_retry_entry(generation);
    if (!no_retry.has_value()) [[unlikely]] return false;
    *entry = no_retry.value();
    return true;
  }
  if (generation == GmcGeneration::kUnknown) [[unlikely]] return false;
  const uint64_t is_pte = gmc_is_gc12(generation) ? pte::kIsPteGc12 : 0;
  if (never_stop_on_faults) {
    return make_pte(profile, dummy_page_bus,
                    pte::kValid | pte::kSnooped | pte::kSystem | pte::kExecutable | pte::kReadable | pte::kWriteable | is_pte, entry);
  }
  *entry = pte::kValid | pte::kSnooped | pte::kSystem | is_pte;
  return true;
}

// --- E13 -----------------------------------------------------------------------------------------------------------------------------

bool fill_xgmi_pdb0(GmcGeneration generation, const AddressingProfile& profile, uint8_t block, uint64_t vram_mc_start, uint64_t hive_vram_bytes,
                    uint64_t gart_ptb_address, ArrayView<uint64_t> pdb0, uint32_t* used) {
  if (generation != GmcGeneration::kGc9 && generation != GmcGeneration::kGc12_1) [[unlikely]] return false;
  if (block > 22 || hive_vram_bytes == 0) [[unlikely]] return false;   // FRAGMENT(block + 9) must fit its 5 bits
  const uint64_t span = (uint64_t{1} << block) << 21;
  const uint64_t count = hive_vram_bytes / span + (hive_vram_bytes % span != 0);
  if (count >= pdb0.size()) [[unlikely]] return false;
  const Optional<uint64_t> uc = mtype_bits(generation, Mtype::kUc);
  const uint64_t flags = uc.value() | pte::kValid | pte::kReadable | pte::kWriteable | pte::kSnooped | fragment_bits(static_cast<uint8_t>(block + 9)) |
                         pde_pte_bit(generation);
  for (uint64_t i = 0; i < count; ++i) {
    uint64_t address = 0;
    if (__builtin_mul_overflow(i, span, &address) || __builtin_add_overflow(address, vram_mc_start, &address)) [[unlikely]] return false;
    if (!make_pte(profile, address, flags, &pdb0[i])) [[unlikely]] return false;
  }
  const uint64_t mask = generation == GmcGeneration::kGc12_1 ? (profile.pte_address_mask | 0xFC0) : pte::kPdeAddressMask;
  if ((gart_ptb_address & ~mask) != 0) [[unlikely]] return false;
  pdb0[count] = gart_ptb_address | pte::kValid | pte::kSnooped;
  if (used) *used = static_cast<uint32_t>(count + 1);
  return true;
}

// --- E12 -----------------------------------------------------------------------------------------------------------------------------

bool retry_faults_default_off(IpVersion gc) {
  return !(base_is(gc, v(9, 1, 0)) || base_is(gc, v(9, 2, 1)) || base_is(gc, v(9, 2, 2)) || base_is(gc, v(9, 3, 0)));
}

bool retry_faults_enabled(IpVersion gc, RetryRequest request, bool vf_xnack_forbidden) {
  if (is_gc12_1(gc) || vf_xnack_forbidden || gc.major < 9) return false;
  if (request == RetryRequest::kEnable) return true;
  if (request == RetryRequest::kDisable) return false;
  return !retry_faults_default_off(gc);
}

TmzSupport tmz_support(IpVersion gc) {
  static constexpr uint32_t kOn[] = {v(9, 1, 0), v(9, 2, 2), v(9, 3, 0), v(10, 3, 7), v(11, 0, 1)};
  static constexpr uint32_t kExperimental[] = {v(10, 1, 10), v(10, 1, 1), v(10, 1, 2), v(10, 1, 3), v(11, 0, 4), v(11, 5, 6), v(11, 7, 0),
                                               v(11, 7, 1)};
  for (const uint32_t version : kOn) {
    if (gc.base() == version) return TmzSupport::kDefaultOn;
  }
  for (const uint32_t version : kExperimental) {
    if (gc.base() == version) return TmzSupport::kExperimental;
  }
  if (base_in(gc, v(10, 3, 0), v(10, 3, 6)) || base_in(gc, v(11, 5, 0), v(11, 5, 4))) return TmzSupport::kExperimental;
  return TmzSupport::kNone;
}

ReservedVa reserved_va(uint8_t va_bits) {
  ReservedVa r;
  const uint64_t top = va_hole_start(va_bits);
  r.csa_start = top - r.csa_bytes;
  r.seq64_start = r.csa_start - r.seq64_bytes;
  r.trap_start = r.seq64_start - r.trap_bytes;
  return r;
}

// --- E10 -----------------------------------------------------------------------------------------------------------------------------

uint32_t first_kfd_vmid(IpVersion gc, const VmidPolicy& policy) {
  if (policy.kernel_queues_disabled) return 1;
  if (base_in(gc, v(9, 4, 1), v(9, 4, 4)) || base_is(gc, v(9, 5, 0)) || is_gc12_1(gc)) return 3;
  return 8;
}

VmidPartition vmid_partition(IpVersion gc, const VmidPolicy& policy) {
  VmidPartition p;
  const uint32_t first = first_kfd_vmid(gc, policy);
  p.graphics_mask = static_cast<uint16_t>(((1u << first) - 1) & ~1u);
  p.compute_mask = static_cast<uint16_t>(0xFFFFu & ~((1u << first) - 1));
  p.mmhub_user_mask = 0xFF00;
  if (is_gc12_1(gc)) {
    p.npa_vmid = 15;
    p.mmhub_user_mask = static_cast<uint16_t>(p.mmhub_user_mask & ~(1u << 15));
  }
  return p;
}

}  // namespace hardware::amd_core
