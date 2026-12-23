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

// The Adreno A7xx chips this unit drives (docs/Hardware/Qualcomm/AdrenoA7xx.md sections 1, 3.3, 9.4 and 18.1): which chip a GPU node is,
// the GPU-side facts of each chip (GMEM, CCUs, tiling limits, quirks, preemption record size, the UCHE GMEM aperture, UBWC, speed bins, the
// user-space static-register column) and the link to the GMU-side facts of the AdrenoGmu catalog (firmware names, GMU chip id, clock-gating
// and power-up lists, BCMs). Constant data and pure functions only.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuFuses.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace hardware::adreno_a7xx {

// The supported chips: exactly those with a full row in section 18.1.
enum class Chip : uint8_t { A702, A730, A722, A740, X185, X145, A750 };
const char* chip_name(Chip chip);

// The Linux families of section 1.1 (A702 is an A6xx design: 6XX_GEN1).
enum class Family : uint8_t { A6xxGen1, A7xxGen1, A7xxGen2, A7xxGen3 };

// The quirk column of section 18.1.
enum Quirk : uint32_t {
  kQuirkHwApriv = 1u << 0,
  kQuirkCachedCoherent = 1u << 1,
  kQuirkPreemption = 1u << 2,
  kQuirkIfpc = 1u << 3,
};

// The UBWC parameters of the chip's SoC (section 9.4). `version` is the encoder version as Linux numbers it (0x40000000 = 4.0); 0: no UBWC.
struct UbwcSoc {
  uint32_t version;
  uint8_t highest_bank_bit;
  bool level2_disabled;   // the SoC disables bank-swizzle level 2 (no A7xx SoC does)
};
inline constexpr uint32_t kUbwcNone = 0, kUbwc10 = 0x10000000, kUbwc30 = 0x30000000, kUbwc31 = 0x30010000, kUbwc40 = 0x40000000,
                          kUbwc50 = 0x50000000;

struct ChipConfig {
  uint32_t chip_id;
  Chip chip;
  Family family;
  const char* soc;                   // the SoC of section 1.1 (device-tree file name)
  uint32_t quirks;                   // Quirk
  // Section 3.3.
  uint32_t gmem_bytes;
  uint8_t ccus;                      // = SP cores
  uint8_t vsc_pipes;
  uint16_t tile_align_w, tile_align_h, tile_max_w, tile_max_h;
  uint8_t highest_bank_bit_default;  // the table's default, 0 where it says "from SoC" (then the SoC's UBWC entry gives it)
  uint32_t cs_shared_memory_bytes;
  uint8_t wave_granularity;
  uint16_t fibers_per_sp;
  // Section 7.3 step 11 and 9.1: the GPU address at which GMEM appears to shaders, 0 where UCHE_GMEM_RANGE_* is not written (A730, A702).
  uint64_t uche_gmem_base;
  // Section 18.1.
  uint32_t preempt_record_kib;       // 0: no preemption (A702)
  UbwcSoc ubwc;
  ArrayView<const adreno_gmu::SpeedBinEntry> speed_bins;   // empty: one bin
  bool has_static_column;            // section 7.5 lists the chip (A702 has its own short list in the text)
  tables::StaticColumn static_column;
};

bool has_quirk(const ChipConfig& chip, uint32_t quirk);
// A7xx with the two graphics pipes (every supported chip but the A702, an A6xx design: section 1.1).
bool has_bv_pipe(const ChipConfig& chip);
// The A740 family of the reference driver (7XX_GEN2 and 7XX_GEN3: A740, X1-85, X1-45, A750).
bool is_a740_family(const ChipConfig& chip);
bool is_a750(const ChipConfig& chip);
// A7xx with a GMU core (all but the A702, which has a GMU wrapper).
bool has_gmu(const ChipConfig& chip);
// The 1-based Mesa generation (gen1 A722/A730, gen2 A740/X1-85/X1-45, gen3 A750); 0 for the A702.
uint8_t mesa_generation(const ChipConfig& chip);

ArrayView<const ChipConfig> chip_table();

// Chips the document knows but this unit refuses (section 1.1: no full catalog row), with the reason for the status text.
struct RefusedChip {
  uint32_t chip_id;
  const char* name;
  const char* reason;
};
ArrayView<const RefusedChip> refused_chips();

enum class IdentifyStatus : uint8_t {
  Supported,
  Refused,       // a known A7xx-family chip without power and firmware parameters (refused_chips())
  Unknown,       // no A7xx chip id
  NoChipId,      // the node has neither a chip-id compatible nor `qcom,chipid`
  BadChipId,     // `qcom,chipid` is not one 32-bit cell
  NoGmuEntry,    // the AdrenoGmu catalog has no entry for the chip (a catalog inconsistency)
};
const char* identify_status_name(IdentifyStatus status);

struct Identity {
  IdentifyStatus status = IdentifyStatus::NoChipId;
  uint32_t chip_id = 0;
  const ChipConfig* chip = nullptr;            // Supported
  const adreno_gmu::ChipInfo* gmu = nullptr;   // Supported
  const RefusedChip* refused = nullptr;        // Refused
};

// The catalog lookup for one chip id. `machine`: the top-level compatibles (the AdrenoGmu catalog keys a few A6xx entries by SoC; none of the
// A7xx ones, so an empty view is fine).
Identity identify_chip_id(uint32_t chip_id, ArrayView<const StringView> machine = {});

// Section 1.2: the chip id of a GPU node from its compatibles (`qcom,adreno-XXXXXXXX` or `qcom,adreno-XYZ.W`, the first that parses), else from
// the `qcom,chipid` property (`chipid_property`, null when the node has none). Then identify_chip_id().
Identity identify_node(const driver::PlatformDevice& gpu, const ConstByteView* chipid_property, ArrayView<const StringView> machine = {});

// The speed bin of section 18.1 from the raw `speed_bin` fuse value: the chip's list, an unknown fuse value is bin 0 (with `known` false).
struct SpeedBinResult {
  bool known = false;
  uint32_t bin = 0;
  uint32_t supported_hw = 1;   // the OPP `opp-supported-hw` mask: 1 << bin
};
[[nodiscard]] SpeedBinResult speed_bin_of(const ChipConfig& chip, uint32_t fuse);

// --- Generation-wide properties (section 3.3), for user space and the 3D device ---
struct GenerationProperties {
  uint32_t sysmem_ccu_depth_bytes_per_ccu = 256 * 1024;
  uint32_t sysmem_ccu_color_bytes_per_ccu = 64 * 1024;
  uint32_t gmem_ccu_divisor = 8;            // GMEM-mode CCU caches are an eighth of the sysmem ones
  uint32_t vec4_registers_per_fiber = 96;
  uint32_t instruction_cache_entries = 127;
  uint32_t descriptor_sets = 8;
  uint32_t transform_feedback_streams = 4;
  uint32_t line_width_min_x2 = 2, line_width_max_x2 = 255;   // 1.0 to 127.5, doubled to stay integral
  uint32_t texel_buffer_elements = 1u << 27;
  uint32_t storage_buffer_bytes = 1u << 27;
  uint32_t compute_shared_memory_bytes = 32 * 1024;   // section 11.5
  uint32_t compute_local_buffer_bytes = 40 * 1024;
  // Gen1+: UAV UBWC, TP UBWC flag hint (gen1 only), 64-bit atomics etc. (gen2+), ray intersection (gen2+), VAB in GMEM (gen3).
  bool lpac = true, lrz_fast_clear = true, scalar_alu = true, early_preamble = true, astc_hdr = true;
  bool uav_ubwc = false, tp_ubwc_flag_hint = false;
  bool atomic64 = false, primitive_shading_rate = false, ray_intersection = false, hw_bin_scaling = false, image_processing = false,
       subpass_fence = false;
  bool vertex_attribute_buffer = false, software_fuses = false, persistent_counters = false, absolute_bin_mask = false;
  uint32_t draw_states = 32;
  uint32_t vab_sysmem_bytes_per_ccu = 0, vab_gmem_bytes_per_ccu = 0;
};
// Every A7xx chip (gen1 to gen3); the A702 is an A6xx design and gets no A7xx properties (`valid` false).
[[nodiscard]] bool generation_properties(const ChipConfig& chip, GenerationProperties* out);

// Section 17: GPU_ID is 0 for chips named only by chip id (core byte 0x43), else the model number (A702 702, A730 730).
uint32_t gpu_id_parameter(const ChipConfig& chip);

}  // namespace hardware::adreno_a7xx
