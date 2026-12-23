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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspWpr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspBytes.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspLayouts.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspRegisters.hpp"

namespace hardware::nv_gsp {
namespace {

using F = NvGspFamily;
using L = NvGspLayoutError;

constexpr uint64_t kGiB = 1ull << 30;

// a - b, false when b is larger (the layout would run below address 0).
bool sub(uint64_t a, uint64_t b, uint64_t* out) {
  if (b > a) [[unlikely]] return false;
  *out = a - b;
  return true;
}

}  // namespace

uint64_t nv_gsp_vram_size(driver::IRegisterSpace& bar0, const NvGspChip& chip) {
  if (chip.turing() || chip.family == F::Ga100) {
    const uint32_t range = bar0.read32(reg::kLocalMemoryRange);
    const uint64_t magnitude = reg::kLocalMemoryRangeMagnitude.take(range);
    const uint64_t scale = reg::kLocalMemoryRangeScale.take(range);
    uint64_t bytes = (magnitude << scale) * kMiB;
    if (range & reg::kLocalMemoryRangeEcc) bytes = bytes / 16 * 15;
    return bytes;
  }
  return uint64_t{bar0.read32(reg::kUsableFbSizeInMb)} * kMiB;
}

bool nv_gsp_display_present(driver::IRegisterSpace& bar0, const NvGspChip& chip) {
  if (!chip.has_display) return false;
  return (bar0.read32(chip.display_fuse_register()) & reg::kFuseDisplayDisabled) == 0;
}

NvGspFbInputs nv_gsp_read_fb_inputs(driver::IRegisterSpace& bar0, const NvGspChip& chip) {
  NvGspFbInputs inputs;
  inputs.fb_size = nv_gsp_vram_size(bar0, chip);
  inputs.display_present = nv_gsp_display_present(bar0, chip);
  if (inputs.display_present) inputs.vga_workspace = bar0.read32(reg::kVgaWorkspaceBase);
  if (chip.family == F::Ga100) {
    inputs.mmu_lock = (bar0.read32(reg::kMmuLockGa100) & 1u) != 0;
    if (inputs.mmu_lock) {
      inputs.mmu_lock_lo = uint64_t{bar0.read32(reg::kMmuLockAddrLoGa100) >> 4} << 12;
      inputs.mmu_lock_hi = uint64_t{bar0.read32(reg::kMmuLockAddrHiGa100) >> 4} << 12;
    }
  }
  return inputs;
}

NvGspHeapBounds nv_gsp_heap_bounds(const NvGspChip& chip, NvGspVersion version) {
  if (chip.libos == 2) return {64 * kMiB, 256 * kMiB};
  if (version == NvGspVersion::R535) return {84 * kMiB, 276 * kMiB};
  return {88 * kMiB, 280 * kMiB};
}

uint64_t nv_gsp_heap_formula(const NvGspChip& chip, NvGspVersion version, uint64_t fb_size) {
  uint64_t carveout = 0, base_rm = 8 * kMiB;
  if (!chip.booter()) {
    carveout = 22 * kMiB;
    base_rm = 14 * kMiB;
  } else if (chip.libos == 3) {
    carveout = version == NvGspVersion::R535 ? 20 * kMiB : 22 * kMiB;
  }
  const uint64_t gigabytes = fb_size / kGiB + (fb_size % kGiB != 0);
  return carveout + base_rm + align_up(96 * kKiB * gigabytes, kMiB) + align_up(96 * kMiB, kMiB);
}

uint64_t nv_gsp_heap_size(const NvGspChip& chip, NvGspVersion version, uint64_t fb_size, uint32_t override_mib) {
  const NvGspHeapBounds bounds = nv_gsp_heap_bounds(chip, version);
  if (override_mib != 0) {
    const uint64_t forced = uint64_t{override_mib} * kMiB;
    return forced < bounds.minimum ? bounds.minimum : (forced > bounds.override_maximum ? bounds.override_maximum : forced);
  }
  const uint64_t formula = nv_gsp_heap_formula(chip, version, fb_size);
  return formula > bounds.minimum ? formula : bounds.minimum;
}

NvGspLayoutError nv_gsp_compute_booter_layout(const NvGspChip& chip, NvGspVersion version, const NvGspFbInputs& inputs, uint64_t bootloader_size, uint64_t rm_image_size,
                                              uint32_t heap_override_mib, NvGspWprLayout* out) {
  *out = NvGspWprLayout{};
  NvGspWprLayout& l = *out;
  l.host_placed = true;
  l.fb_size = inputs.fb_size;
  l.boot_bin_size = bootloader_size;
  l.rm_image_size = rm_image_size;
  if (inputs.fb_size < kMiB) [[unlikely]] return L::VramTooSmall;

  // 2. VGA workspace.
  const uint64_t vga_default = inputs.fb_size - kMiB;
  uint64_t vga = vga_default;
  if (inputs.display_present && (inputs.vga_workspace & reg::kVgaWorkspaceValid)) {
    vga = uint64_t{inputs.vga_workspace & 0xffffff00u} << 8;
    if (vga < vga_default) vga = inputs.fb_size - 128 * kKiB;
  }
  if (vga > inputs.fb_size) [[unlikely]] vga = vga_default;   // a base above VRAM cannot be right: keep the default
  l.vga_workspace_offset = vga;
  l.vga_workspace_size = inputs.fb_size - vga;

  // 3. VBIOS address, lowered to the GA100 MMU lock.
  l.vbios_address = vga;
  if (chip.family == F::Ga100 && inputs.mmu_lock && inputs.mmu_lock_hi >= inputs.mmu_lock_lo && inputs.mmu_lock_lo < l.vbios_address) {
    l.vbios_address = inputs.mmu_lock_lo;
  }
  l.gsp_fw_wpr_end = align_down(l.vbios_address, 128 * kKiB);

  // 4. to 6.
  l.frts_size = chip.has_frts() ? kMiB : 0;
  if (!sub(l.gsp_fw_wpr_end, l.frts_size, &l.frts_offset)) [[unlikely]] return L::VramTooSmall;
  uint64_t at = 0;
  if (!sub(l.frts_offset, bootloader_size, &at)) [[unlikely]] return L::VramTooSmall;
  l.boot_bin_offset = align_down(at, 4 * kKiB);
  if (!sub(l.boot_bin_offset, rm_image_size, &at)) [[unlikely]] return L::VramTooSmall;
  l.rm_image_offset = align_down(at, 64 * kKiB);

  // 7. Heap, with the pre-scrubbed cap where the chip has no scrubber for this version (8.5.4 step 1).
  l.non_wpr_heap_size = kMiB;
  uint64_t heap = nv_gsp_heap_size(chip, version, inputs.fb_size, heap_override_mib);
  const bool capped_chip = chip.pre_scrub_limited() && !(chip.family == F::Ad10x && version == NvGspVersion::R570);
  if (capped_chip) {
    uint64_t cap = 0;
    bool fits = false;
    if (version == NvGspVersion::R570) {
      const uint64_t pre = align_up(kWprMetaBytes, kMiB) + align_up(l.non_wpr_heap_size, kMiB);
      const uint64_t post = align_up(inputs.fb_size - l.rm_image_offset, kMiB);
      fits = sub(kPreScrubbedBytes, pre + post, &cap);
    } else {
      fits = sub(kPreScrubbedBytes, inputs.fb_size - l.rm_image_offset, &cap);
    }
    if (!fits || cap == 0) [[unlikely]] return L::ReservationTooLarge;
    if (heap > cap) {
      heap = cap;
      l.heap_capped = true;
    }
  }
  l.heap_size = heap;
  if (!sub(l.rm_image_offset, heap, &at)) [[unlikely]] return L::VramTooSmall;
  l.heap_offset = align_down(at, kMiB);

  // 8. and 9.
  if (!sub(l.heap_offset, kWprMetaBytes, &at)) [[unlikely]] return L::VramTooSmall;
  l.wpr2_start = align_down(at, kMiB);
  l.wpr2_end = l.frts_offset + l.frts_size;
  if (!sub(l.wpr2_start, l.non_wpr_heap_size, &l.non_wpr_heap_offset)) [[unlikely]] return L::VramTooSmall;

  // 8.5.4 step 2: AD10x with the scrubber image.
  if (chip.family == F::Ad10x && version == NvGspVersion::R570) l.needs_scrubber = inputs.fb_size - l.gsp_fw_rsvd_start() > kPreScrubbedBytes;
  return L::None;
}

NvGspLayoutError nv_gsp_compute_fmc_layout(const NvGspChip& chip, const NvGspFbInputs& inputs, uint64_t bootloader_size, uint64_t rm_image_size, uint32_t heap_override_mib,
                                           NvGspWprLayout* out) {
  *out = NvGspWprLayout{};
  NvGspWprLayout& l = *out;
  l.host_placed = false;
  l.fb_size = inputs.fb_size;
  if (inputs.fb_size == 0) [[unlikely]] return L::VramTooSmall;
  l.boot_bin_size = bootloader_size;
  l.rm_image_size = rm_image_size;
  l.non_wpr_heap_size = chip.family == F::Gb20x ? 2 * kMiB + 128 * kKiB : 2 * kMiB;
  l.heap_size = nv_gsp_heap_size(chip, NvGspVersion::R570, inputs.fb_size, heap_override_mib);
  l.frts_size = kMiB;
  l.vga_workspace_size = 128 * kKiB;
  l.pmu_reserved_size = chip.family == F::Gh100 ? 0 : align_up(8 * kMiB + 16 * kMiB + 4 * kKiB, 128 * kKiB);
  return L::None;
}

uint64_t nv_gsp_fmc_frts_vidmem_offset(const NvGspChip& chip, const NvGspWprLayout& layout) {
  // The end-of-VRAM reservation: 2 MiB on GH100, the non-WPR heap size on GB10x and GB20x (nouveau; nova's 2 MiB + 128 KiB gives the same
  // result after the alignment below), then the PMU reservation rounded to 2 MiB.
  const uint64_t reservation = chip.family == F::Gh100 ? 2 * kMiB : layout.non_wpr_heap_size;
  if (layout.pmu_reserved_size == 0) return reservation;
  return align_up(reservation + layout.pmu_reserved_size, 2 * kMiB);
}

void nv_gsp_fill_wpr_meta(NvGspVersion version, const NvGspWprLayout& layout, const NvGspWprMetaSources& sources, ByteView out) {
  namespace M = r535::GspFwWprMeta;   // the offsets every version shares
  static_assert(M::kBytes == kWprMetaBytes && r570::GspFwWprMeta::kBytes == kWprMetaBytes);
  const ByteView meta = out.first(kWprMetaBytes);
  meta.fill(0);
  put64(meta, M::kMagic, kWprMetaMagic);
  put64(meta, M::kRevision, 1);
  put64(meta, M::kSysmemAddrOfRadix3Elf, sources.radix3_address);
  put64(meta, M::kSizeOfRadix3Elf, sources.radix3_bytes);
  put64(meta, M::kSysmemAddrOfBootloader, sources.bootloader_address);
  put64(meta, M::kSizeOfBootloader, sources.bootloader_bytes);
  put64(meta, M::kBootloaderCodeOffset, sources.bootloader_code_offset);
  put64(meta, M::kBootloaderDataOffset, sources.bootloader_data_offset);
  put64(meta, M::kBootloaderManifestOffset, sources.bootloader_manifest_offset);
  put64(meta, M::kSysmemAddrOfSignature, sources.signature_address);
  put64(meta, M::kSizeOfSignature, sources.signature_bytes);
  put64(meta, M::kNonWprHeapSize, layout.non_wpr_heap_size);
  put64(meta, M::kGspFwHeapSize, layout.heap_size);
  put64(meta, M::kFrtsSize, layout.frts_size);
  put64(meta, M::kVgaWorkspaceSize, layout.vga_workspace_size);
  if (layout.host_placed) {
    put64(meta, M::kGspFwRsvdStart, layout.gsp_fw_rsvd_start());
    put64(meta, M::kNonWprHeapOffset, layout.non_wpr_heap_offset);
    put64(meta, M::kGspFwWprStart, layout.wpr2_start);
    put64(meta, M::kGspFwHeapOffset, layout.heap_offset);
    put64(meta, M::kGspFwOffset, layout.rm_image_offset);
    put64(meta, M::kBootBinOffset, layout.boot_bin_offset);
    put64(meta, M::kFrtsOffset, layout.frts_offset);
    put64(meta, M::kGspFwWprEnd, layout.gsp_fw_wpr_end);
    put64(meta, M::kFbSize, layout.fb_size);
    put64(meta, M::kVgaWorkspaceOffset, layout.vga_workspace_offset);
  }
  put64(meta, M::kSysmemAddrOfCrashReportQueue, sources.crash_report_queue_address);
  put32(meta, M::kSizeOfCrashReportQueue, sources.crash_report_queue_bytes);
  // bootCount, gspFwHeapVfPartitionCount, verified: 0. 570.144: flags 0 (the Linux drivers' value), pmuReservedSize.
  if (version == NvGspVersion::R570) put32(meta, r570::GspFwWprMeta::kPmuReservedSize, static_cast<uint32_t>(layout.pmu_reserved_size));
}

}  // namespace hardware::nv_gsp
