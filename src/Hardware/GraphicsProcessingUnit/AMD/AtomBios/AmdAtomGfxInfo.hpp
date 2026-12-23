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

// The shader-array configuration the BIOS reports (docs/Hardware/AMD/AtomBios.md section 11): GFX_Info 2.1 and 2.3 (legacy images, master
// data 14; only the shader-array bytes) and gfx_info 2.2, 2.3, 2.4, 2.7 and 3.0 (atomfirmware images). The chip unit uses it before the GC
// registers are readable, or to cross-check them.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomError.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"

namespace hardware::amd_atom {

struct AtomGfxConfig {
  uint8_t frev = 0, crev = 0;
  uint8_t gfxip_major = 0, gfxip_minor = 0;
  // Every revision (2.4 and 2.7 have a reserved byte where the others keep max_tile_pipes: 0 there).
  uint8_t max_shader_engines = 0, max_tile_pipes = 0, max_cu_per_sh = 0, max_sh_per_se = 0, max_backends_per_se = 0;
  uint8_t max_texture_channel_caches = 0;
  bool tile_pipes_present = false;
  // 2.4 and 2.7: the GC parameters of section 11.
  bool gc_parameters = false;
  uint16_t num_gprs = 0, gs_prim_buffer_depth = 0, parameter_cache_depth = 0, wave_size = 0, max_waves_per_simd = 0, lds_size = 0;
  uint8_t max_gs_threads = 0, gs_table_depth = 0, double_offchip_lds_buffer = 0, max_scratch_slots_per_cu = 0;
  // 2.3, 2.4, 2.7: active CUs per SH and RBs per SE; 3.0: active WGPs per SE, RBs per SE and SEs.
  uint8_t active_cu_per_sh = 0, active_rb_per_se = 0, active_wgp_per_se = 0, active_se = 0;
  // 15.1: the GPU timer reference (atomfirmware revisions; 0 on legacy images).
  uint32_t timer_refclk = 0;
};

// GFX_Info / gfx_info. TableMissing / TableMalformed from the master entry or a table too short for the revision's fields, BadRevision for a
// revision not listed above.
[[nodiscard]] AtomError read_gfx_config(const AmdAtomImage& image, AtomGfxConfig* config);

// Section 13: atom_multimedia_info_v2_1 (master data 1 of atomfirmware images), a capability description of the video engines. No Linux
// driver reads it; engine presence comes from IP discovery or the harvest fuses and codec limits from per-chip tables, so a consumer treats
// it at most as a cross-check.
struct AtomMultimediaInfo {
  uint8_t uvd_ip_min = 0, uvd_ip_max = 0, vce_ip_min = 0, vce_ip_max = 0;   // supported IP version ranges
  uint16_t uvd_enc_max_width = 0, uvd_enc_max_height = 0;                    // largest encoder input, pixels
  uint16_t vce_enc_max_width = 0, vce_enc_max_height = 0;
  uint32_t uvd_enc_max_bandwidth = 0, vce_enc_max_bandwidth = 0;             // 16 x 16 macroblocks per second
};
// NotOpen; TableMissing / TableMalformed from the master entry or a table whose declared size does not hold the 24 bytes; BadRevision for a
// legacy image (MultimediaCapabilityInfo has another layout and no reader) or a revision other than 2.1.
[[nodiscard]] AtomError read_multimedia_info(const AmdAtomImage& image, AtomMultimediaInfo* info);

}  // namespace hardware::amd_atom
