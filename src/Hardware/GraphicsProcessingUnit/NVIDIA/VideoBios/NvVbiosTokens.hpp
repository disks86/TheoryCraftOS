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

// The small BIT tokens and the init table (docs/Hardware/Nvidia/VideoBios.md section 6, "Tokens" and "Init tables") and the embedded
// EDID of BMP laptop images (section 6, "BMP structure"). Each field is present only when the token is long enough for it (or, for the
// tokens of a fixed length, only when the length is exactly that); an absent field is never read as 0.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDirectory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosRom.hpp"

namespace hardware {
namespace nv_vbios {

template <typename T>
struct NvVbiosField {
  bool present = false;
  T value = 0;
};

struct NvVbiosMxmInfo {
  uint8_t version = 0;             // BCD; 0 = no MXM
  uint8_t form_factor = 0;         // module flags bits 3:0: 0 not MXM, 1 - 4 type I - IV, 0xf undefined
  bool required = false, validation_failed = false;
  uint8_t dcb_modification = 0;    // configuration bits 3:2
  uint8_t package = 0;             // configuration bits 7:4
  NvVbiosField<uint8_t> dp_drive_scale;
  NvVbiosField<uint16_t> sor_map, ddc_map;
  uint8_t version_major() const { return version >> 4; }
  uint8_t version_minor() const { return version & 0x0f; }
};

struct NvVbiosUFlags {
  bool white_overscan = false, no_display = false, fpga = false, avoid_memory_pool = false, offset_pixel_clock = false,
       dp_hotplug_disabled = false, dp_detect_by_dpcd = false;
};

// What the small tokens give.
struct NvVbiosTokenInfo {
  // 'i'
  NvVbiosField<uint8_t> feature;   // +5 (length >= 6)
  bool mobile = false;             // feature bit 4
  NvVbiosField<uint16_t> dac_load_table_i;   // +13 (length >= 15)
  // 'A' (length exactly 3, VBIOS major 0x60 or later)
  NvVbiosField<uint16_t> dac_load_table_a;
  bool dac_sleep = false;          // 'A' +2 bit 0
  // 'C': PLL limits (v1 +8 u16, v2 +0 u32)
  NvVbiosField<uint32_t> pll_limits_table;
  // 'D' (length exactly 4): +2 flat-panel mode table; 'L' (exactly 2): LVDS table; 'T' (exactly 2): TMDS table
  NvVbiosField<uint16_t> fp_mode_table, lvds_table, tmds_table;
  // 'U' v1: +0 display (IED) table, +2 flags, +3 SLI table
  NvVbiosField<uint16_t> display_table, sli_table;
  NvVbiosField<uint8_t> display_flags_raw;
  NvVbiosUFlags display_flags;
  // 'd' v1: DisplayPort table (length >= 2)
  NvVbiosField<uint16_t> dp_table;
  // 'p' v2 (length >= 4): falcon application table
  NvVbiosField<uint32_t> falcon_table;
  // 'x' v1 (length >= 3)
  bool has_mxm_token = false;
  NvVbiosMxmInfo mxm;
};
// `version` is the VBIOS version (it gates 'A'); pass the one read_version gave, or a zero version when none.
void read_token_info(const NvVbiosBit& bit, const NvVbiosVersion& version, NvVbiosTokenInfo* out);

// --- Init table --------------------------------------------------------------------------------------------------------------------------

struct NvVbiosInitTable {
  enum class Source : uint8_t { None, BitI, Bmp };
  Source source = Source::None;
  uint32_t length = 0;
  NvVbiosField<uint16_t> script_table, macro_index_table, macro_table, condition_table, io_condition_table, io_flag_condition_table,
      function_table, private_boot_script, xlat_table, pcie_script, devinit_image, devinit_image_size, boot_scripts, boot_scripts_size,
      nvlink_config, non_gc6_boot_scripts, non_gc6_boot_scripts_size;
  // GM20x and later: BIT 'I' version 1 of at least 0x1c bytes carries the PMU devinit images (section 7 requires it).
  bool has_pmu_images = false;
};
// From BIT 'I' (version 1) if the image has one, else from the BMP's 14 bytes at +75 (5.10 and later). `bit` or `bmp` may be nullptr.
// False when neither gives an init table.
[[nodiscard]] bool read_init_table(const NvVbiosRom& rom, const NvVbiosBit* bit, const NvVbiosBmp* bmp, NvVbiosInitTable* out);

// --- Embedded EDID -----------------------------------------------------------------------------------------------------------------------

inline constexpr uint32_t kEdidBlockBytes = 128;
// The first 128-byte block that starts with the EDID header 00 FF FF FF FF FF FF 00 and sums to 0 (raw image offsets). False if none.
[[nodiscard]] bool find_embedded_edid(const NvVbiosRom& rom, uint32_t* offset);

}  // namespace nv_vbios
}  // namespace hardware
