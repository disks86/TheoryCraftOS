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

// The video-memory layout GSP-RM expects (docs/Hardware/Nvidia/GspRm.md sections 7.1 step 2, 8.5 and 8.7.3): the RM heap size, the WPR2
// layout the host computes on booter chips (Turing to Ada), the sizes-only form the FMC places itself (Hopper, Blackwell), and the
// GspFwWprMeta structure of both firmware versions. The computation is pure (NvGspFbInputs in, NvGspWprLayout out) so it is tested without a
// device; nv_gsp_read_fb_inputs() takes the inputs from the registers.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspChip.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_gsp {

inline constexpr uint64_t kMiB = 1ull << 20;
inline constexpr uint64_t kKiB = 1ull << 10;
inline constexpr uint64_t kWprMetaBytes = 256;
inline constexpr uint64_t kWprMetaMagic = 0xdc3aae21371a60b3ull;
inline constexpr uint64_t kPreScrubbedBytes = 256 * kMiB;   // 8.5.4

// What the layout depends on, read from the GPU (or made up by a test).
struct NvGspFbInputs {
  uint64_t fb_size = 0;              // VRAM bytes (7.1 step 2)
  bool display_present = false;      // the chip has display and the fuse does not disable it (4.3)
  uint32_t vga_workspace = 0;        // NV_PDISP_VGA_WORKSPACE_BASE, read only when display is present
  bool mmu_lock = false;             // GA100: bit 0 of 0x1fa7c8
  uint64_t mmu_lock_lo = 0, mmu_lock_hi = 0;   // GA100: the locked range, (value >> 4) << 12
};

// The VRAM size of a booter or FMC chip (7.1 step 2): NV_PFB_PRI_MMU_LOCAL_MEMORY_RANGE on Turing and GA100 ((magnitude << scale) MiB, times
// 15/16 with ECC), NV_USABLE_FB_SIZE_IN_MB x 1 MiB on GA102 and later.
[[nodiscard]] uint64_t nv_gsp_vram_size(driver::IRegisterSpace& bar0, const NvGspChip& chip);
// Display present: the family has a display engine and its fuse bit 0 is clear (4.3).
[[nodiscard]] bool nv_gsp_display_present(driver::IRegisterSpace& bar0, const NvGspChip& chip);
// Everything NvGspFbInputs holds, from the registers.
[[nodiscard]] NvGspFbInputs nv_gsp_read_fb_inputs(driver::IRegisterSpace& bar0, const NvGspChip& chip);

// --- 8.5.1 heap size

struct NvGspHeapBounds {
  uint64_t minimum = 0;           // bare metal
  uint64_t override_maximum = 0;  // applied only to a size forced by the registry override
};
[[nodiscard]] NvGspHeapBounds nv_gsp_heap_bounds(const NvGspChip& chip, NvGspVersion version);
// The formula: os_carveout + base_rm + ALIGN(96 KiB x ceil(VRAM / 1 GiB), 1 MiB) + ALIGN(96 MiB, 1 MiB).
[[nodiscard]] uint64_t nv_gsp_heap_formula(const NvGspChip& chip, NvGspVersion version, uint64_t fb_size);
// MAX(formula, minimum), or a forced size (override_mib non-zero, RmGspFirmwareHeapSizeMB) clamped to [minimum, override maximum]. The
// pre-scrubbed cap of 8.5.4 is applied by the layout, which knows the RM image start.
[[nodiscard]] uint64_t nv_gsp_heap_size(const NvGspChip& chip, NvGspVersion version, uint64_t fb_size, uint32_t override_mib = 0);

// --- 8.5.2 / 8.5.3 the layout

struct NvGspWprLayout {
  bool host_placed = false;   // true: booter chips, every offset below is the host's; false: FMC chips, sizes only
  uint64_t fb_size = 0;
  uint64_t vga_workspace_offset = 0, vga_workspace_size = 0;
  uint64_t vbios_address = 0;
  uint64_t frts_offset = 0, frts_size = 0;
  uint64_t boot_bin_offset = 0, boot_bin_size = 0;
  uint64_t rm_image_offset = 0, rm_image_size = 0;
  uint64_t heap_offset = 0, heap_size = 0;
  uint64_t wpr2_start = 0, wpr2_end = 0;
  uint64_t non_wpr_heap_offset = 0, non_wpr_heap_size = 0;
  uint64_t gsp_fw_wpr_end = 0;   // ALIGN_DOWN(VBIOS address, 128 KiB)
  uint64_t pmu_reserved_size = 0;
  bool heap_capped = false;      // the pre-scrubbed cap lowered the heap (8.5.4 step 1)
  bool needs_scrubber = false;   // AD10x with 570.144: the GSP reservation exceeds the top 256 MiB, run the scrubber (8.5.4 step 2)

  uint64_t gsp_fw_rsvd_start() const { return non_wpr_heap_offset; }
};

enum class NvGspLayoutError : uint8_t { None, VramTooSmall, ReservationTooLarge };

// The booter-chip layout, top of VRAM downwards (8.5.2), with the pre-scrubbed cap or the scrubber decision (8.5.4).
[[nodiscard]] NvGspLayoutError nv_gsp_compute_booter_layout(const NvGspChip& chip, NvGspVersion version, const NvGspFbInputs& inputs, uint64_t bootloader_size,
                                                            uint64_t rm_image_size, uint32_t heap_override_mib, NvGspWprLayout* out);
// The FMC-chip sizes (8.5.3).
[[nodiscard]] NvGspLayoutError nv_gsp_compute_fmc_layout(const NvGspChip& chip, const NvGspFbInputs& inputs, uint64_t bootloader_size, uint64_t rm_image_size,
                                                         uint32_t heap_override_mib, NvGspWprLayout* out);

// The FRTS position the COT message names, measured from the end of VRAM (8.8.3; 0 on resume).
[[nodiscard]] uint64_t nv_gsp_fmc_frts_vidmem_offset(const NvGspChip& chip, const NvGspWprLayout& layout);

// --- GspFwWprMeta

struct NvGspWprMetaSources {
  uint64_t radix3_address = 0, radix3_bytes = 0;          // level-0 page, RM image size
  uint64_t bootloader_address = 0, bootloader_bytes = 0;
  uint32_t bootloader_code_offset = 0, bootloader_data_offset = 0, bootloader_manifest_offset = 0;   // from RM_RISCV_UCODE_DESC
  uint64_t signature_address = 0, signature_bytes = 0;
  uint64_t crash_report_queue_address = 0;                // optional CrashCat queue (570); 0 = none
  uint32_t crash_report_queue_bytes = 0;
};

// Fills the 256 bytes of `out` with the metadata of `layout` for the version (everything not named is 0).
void nv_gsp_fill_wpr_meta(NvGspVersion version, const NvGspWprLayout& layout, const NvGspWprMetaSources& sources, ByteView out);

}  // namespace hardware::nv_gsp
