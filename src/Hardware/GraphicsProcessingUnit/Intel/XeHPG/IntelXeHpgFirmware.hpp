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

// The family's side of the firmware (docs/Hardware/Intel/XeHPG.md 8.2 to 8.4), on top of the GuC / HuC unit (hardware::intel_uc):
//
//  - uc_platform(): the UcPlatform that unit derives everything from, filled from this unit's identity and the GT's fuses;
//  - 8.2: the WOPCM layout of the family (4 MiB, the 36 KiB hardware-context area, the GuC's 16 KiB and 8 KiB stack) planned and
//    programmed through IntelUcWopcm, and the GGTT range objects shared with the GuC must lie in;
//  - 8.3: the GUC_CTL_WA bits and the ADS workaround KLVs this family needs, worked out here from the table of 8.3 and compared with what
//    the GuC unit builds for the same GT (check_guc_parameters), so that a change on either side is caught;
//  - 8.4: the hwconfig table decoded into the attributes a driver uses, cross-checked with the fuses of 7.5 (E1), the DSS-per-group rule
//    of 6.3 (D3) and the 3D limits of 1.4 / 11.7 taken from it.
//
// The table itself comes from the GuC (untrusted firmware data): decode_hwconfig() validates the whole blob before reading any key.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFirmwareImage.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcWopcm.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgTopology.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::driver {
class IRegisterSpace;
}

namespace hardware::intel_xehpg {

// --- The bridge to the GuC unit.

// This unit's stepping ((letter << 2) | digit) as the GuC unit writes it ((letter << 4) | digit); a future stepping sorts after every real one.
constexpr uint8_t uc_stepping(Stepping s) {
  return s.future() ? intel_uc::kSteppingUnknown : static_cast<uint8_t>((s.major() << 4) | s.minor());
}

// The GuC unit's description of one GT: DG2 and ATS-M are its Dg2 platform (PLATFORM(DG2) includes ATS-M, 1.1), Meteor Lake and Arrow Lake
// their own. The IP versions, steppings, PCI identity and the engines come from `identity` and the GT's `topology`. BadArgument for an
// identity that was never filled, a media GT on DG2 / ATS-M, or a topology of the other GT.
[[nodiscard]] XeHpgStatus uc_platform(const XeHpgIdentity& identity, const XeHpgTopology& topology, intel_uc::UcPlatform* out);

// --- 8.2 WOPCM.

struct XeHpgWopcmPlan {
  intel_uc::UcWopcmLayout layout;
  uint64_t ggtt_floor = 0;   // the lowest GGTT address the GuC can use (the WOPCM size)
  uint64_t ggtt_top = 0;     // the first one it cannot (0xfee00000)
};

// 8.2 for upload sizes `guc_upload` and `huc_upload` (0: no HuC image in the WOPCM), without touching a register. Invalid when the GuC unit's
// WOPCM size or reserved areas for this platform are not the ones 8.2 gives; NoSpace when the images do not fit.
[[nodiscard]] XeHpgStatus plan_wopcm(const XeHpgIdentity& identity, const XeHpgTopology& topology, uint32_t guc_upload, uint32_t huc_upload,
                                     XeHpgWopcmPlan* out);
// The same, programmed on the GT's registers (GUC_WOPCM_SIZE 0xc050 and DMA_GUC_WOPCM_OFFSET 0xc340, write-once) through the GuC unit, or a
// layout the registers already hold taken and checked. `gt` is the GT's register window (the media GT's with its offset), forcewake held.
// NoSpace when the images do not fit the layout (computed or locked), Invalid when a register did not keep the value written.
[[nodiscard]] XeHpgStatus program_wopcm(driver::IRegisterSpace& gt, const XeHpgIdentity& identity, const XeHpgTopology& topology,
                                        uint32_t guc_upload, uint32_t huc_upload, XeHpgWopcmPlan* out);

// 8.2: whether [address, address + bytes) lies inside what the GuC can address, [wopcm_bytes, 0xfee00000). An empty range is refused.
constexpr bool guc_addressable(uint64_t address, uint64_t bytes, uint64_t wopcm_bytes) {
  return bytes != 0 && address >= wopcm_bytes && address < kGucGgttTop && bytes <= kGucGgttTop - address;
}

// --- 8.3 GuC parameters.

// GUC_CTL_WA bits (parameter 1) of 8.3.
inline constexpr uint32_t kGucWaDualQueue = 1u << 11;
inline constexpr uint32_t kGucWaPreParser = 1u << 14;
inline constexpr uint32_t kGucWaContextIsolation = 1u << 15;
inline constexpr uint32_t kGucWaHoldCcsSwitchout = 1u << 17;
inline constexpr uint32_t kGucWaEnableTscCheckOnRc6 = 1u << 22;
// ADS workaround KLV keys of 8.3 (both without data).
inline constexpr uint16_t kGucKlvBlockInterruptsWhenMgsrBlocked = 0x9002;   // Wa_16021333562
inline constexpr uint16_t kGucKlvResetBbStackPtrOnVfSwitch = 0x900b;        // Wa_16026508708, GuC 70.44 or later

// The GUC_CTL_WA word 8.3 gives this GT. DUAL_QUEUE also on a GT of graphics 12.70 or later that has compute engines (GuCHuC.md 7.3; the
// table of 8.3 names only DG2's Wa_22011391025).
uint32_t expected_guc_wa_flags(const XeHpgIdentity& identity, const XeHpgTopology& topology);

struct XeHpgGucKlvKeys {
  static constexpr uint32_t kMax = 4;
  uint16_t key[kMax] = {};
  uint32_t count = 0;
};
// The workaround KLV keys 8.3 gives this GT with a GuC of `guc_release`, in key order.
XeHpgGucKlvKeys expected_guc_klvs(const XeHpgIdentity& identity, const XeHpgTopology& topology, const intel_uc::UcVersion& guc_release);

struct XeHpgGucParameterCheck {
  uint32_t expected_wa = 0, built_wa = 0;
  XeHpgGucKlvKeys expected_klvs, built_klvs;
  bool klv_list_overflow = false;   // the GuC unit's list held more keys than XeHpgGucKlvKeys::kMax
  bool matches() const;
};
// Builds the GUC_CTL_WA word and the workaround KLV list with the GuC unit for this GT and compares both with 8.3. Ok when they agree,
// Invalid when they differ (the check holds both sides), when the GuC unit's KLV list does not walk, or when a KLV of 8.3 carries data.
[[nodiscard]] XeHpgStatus check_guc_parameters(const XeHpgIdentity& identity, const XeHpgTopology& topology,
                                               const intel_uc::UcVersion& guc_release, XeHpgGucParameterCheck* out);

// --- 8.4 the hwconfig table.

namespace hwconfig_key {
inline constexpr uint32_t kMaxSlices = 1, kMaxDualSubslices = 2, kMaxEusPerDss = 3, kPixelPipes = 4, kL3WaySizeBytes = 8,
                          kL3WaysPerSector = 9, kLocalMemoryPageSizes = 13, kThreadsPerEu = 15, kVsThreads = 16, kGsThreads = 17,
                          kHsThreads = 18, kDsThreads = 19, kPsThreads = 21, kRenderEngines = 23, kComputeEngines = 24,
                          kVideoDecodeEngines = 25, kVideoEnhanceEngines = 26, kCopyEngines = 27, kMinVsUrbEntries = 29,
                          kMaxVsUrbEntries = 30, kMinHsUrbEntries = 33, kMaxHsUrbEntries = 34, kMinGsUrbEntries = 35, kMaxGsUrbEntries = 36,
                          kMinDsUrbEntries = 37, kMaxDsUrbEntries = 38, kRtStacksPerDss = 46, kBindlessSurfaceOffsetBits = 60,
                          kContextImageMib = 62, kGeometryPipesPerSlice = 63, kL3BankKib = 64, kSlmPerDss = 65, kUrbKibPerSlice = 68,
                          kUrbKibPerL3Bank = 69, kMaxSubslices = 70, kMaxEusPerSubslice = 71;
}  // namespace hwconfig_key

// The keys of 8.4. A key the table does not have (or gives with no value) stays 0.
struct XeHpgHwconfig {
  bool present = false;   // a non-empty table was decoded
  uint32_t max_slices = 0, max_dual_subslices = 0, max_eus_per_dss = 0, pixel_pipes = 0;
  uint32_t l3_way_size_bytes = 0, l3_ways_per_sector = 0, local_memory_page_sizes = 0;
  uint32_t threads_per_eu = 0, vs_threads = 0, gs_threads = 0, hs_threads = 0, ds_threads = 0, ps_threads = 0;
  uint32_t render_engines = 0, compute_engines = 0, video_decode_engines = 0, video_enhance_engines = 0, copy_engines = 0;
  uint32_t min_vs_urb = 0, max_vs_urb = 0, min_hs_urb = 0, max_hs_urb = 0, min_gs_urb = 0, max_gs_urb = 0, min_ds_urb = 0, max_ds_urb = 0;
  uint32_t rt_stacks_per_dss = 0, bindless_surface_offset_bits = 0, context_image_mib = 0, geometry_pipes_per_slice = 0;
  uint32_t l3_bank_kib = 0, slm_per_dss = 0, urb_kib_per_slice = 0, urb_kib_per_l3_bank = 0, max_subslices = 0, max_eus_per_subslice = 0;
  bool gs_threads_ignored = false;   // Wa_18040209780: the table's GS thread count was not used (Meteor Lake / Arrow Lake)
};

// Decodes a table (the GuC unit's UcHwconfig::table(), or the blob user space gets) for this identity's primary GT. An empty table is Ok
// with `present` false (a GT without one: the media GT, or no GuC). Invalid when the table does not walk (an entry runs past the end, or
// the size is not a whole number of dwords). Duplicate keys: the first entry counts (as the GuC unit's lookups do).
[[nodiscard]] XeHpgStatus decode_hwconfig(const XeHpgIdentity& identity, ConstByteView table, XeHpgHwconfig* out);

// E2: the table against the fuses of the primary GT (7.5). Each fused-on count must fit the table's maximum: live DSS within max
// subslices (key 70, else key 2), EUs per DSS within key 71 (else key 3), the highest live DSS inside max slices x DSS per slice, the
// engines of each class within the table's count, an L3 bank fused on when the table gives an L3 bank size. Keys the table does not give
// are not checked. Ok when everything fits, Invalid otherwise (`mismatch_key` is the first key that failed); BadArgument for a media GT's
// topology or a table that was not present.
struct XeHpgHwconfigCheck {
  uint32_t checked = 0;        // comparisons made
  uint32_t mismatch_key = 0;   // first failing key, 0 when none
  uint32_t table_value = 0, fused_value = 0;
};
[[nodiscard]] XeHpgStatus check_hwconfig(const XeHpgHwconfig& hwconfig, const XeHpgTopology& topology, XeHpgHwconfigCheck* out);

// D3 with the table: DSS per steering group from key 70 / key 1 (set_dss_per_group, which ignores values that do not divide).
void apply_hwconfig(const XeHpgHwconfig& hwconfig, XeHpgTopology* topology);

// The 3D limits a user-mode driver uses: the table's values where it gives them, else the Mesa limits of 1.4 (XeHpgLimits). On Meteor
// Lake / Arrow Lake the GS thread maximum is 312 whatever the table says (Wa_18040209780).
struct XeHpgLimits3d {
  uint32_t vs_threads, hs_threads, ds_threads, gs_threads;
  uint32_t threads_per_eu, eus_per_dss;
  uint32_t urb_kib_per_slice;
  uint32_t min_vs_urb, max_vs_urb, min_hs_urb, max_hs_urb, min_ds_urb, max_ds_urb, min_gs_urb, max_gs_urb;
};
inline constexpr uint32_t kMtlMaxGsThreads = 312;
XeHpgLimits3d limits_3d(const XeHpgIdentity& identity, const XeHpgHwconfig& hwconfig);

}  // namespace hardware::intel_xehpg
