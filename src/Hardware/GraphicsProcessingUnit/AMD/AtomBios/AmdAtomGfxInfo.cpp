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

#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomGfxInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutLegacy.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomTableReader.hpp"

namespace hardware::amd_atom {

namespace {

// The first eight bytes after the header are the same in every revision (only byte 7 changes meaning in 2.4 and 2.7).
namespace l21 = legacy::ATOM_GFX_INFO_V2_1;
namespace f22 = fw::atom_gfx_info_v2_2;
namespace f23 = fw::atom_gfx_info_v2_3;
namespace f24 = fw::atom_gfx_info_v2_4;
namespace f27 = fw::atom_gfx_info_v2_7;
namespace f30 = fw::atom_gfx_info_v3_0;
static_assert(l21::max_shader_engines.offset == f22::max_shader_engines.offset && f22::max_shader_engines.offset == f24::max_shader_engines.offset &&
              f24::max_shader_engines.offset == f30::max_shader_engines.offset);
static_assert(l21::max_texture_channel_caches.offset == f30::max_texture_channel_caches.offset &&
              f24::max_texture_channel_caches.offset == f27::max_texture_channel_caches.offset);
static_assert(f22::max_tile_pipes.offset == f30::max_tile_pipes.offset && f24::reserved.offset == f22::max_tile_pipes.offset);
static_assert(f24::gc_num_gprs.offset == f27::gc_num_gprs.offset && f24::gc_max_scratch_slots_per_cu.offset == f27::gc_max_scratch_slots_per_cu.offset);
static_assert(f22::rlc_gpu_timer_refclk.offset == f30::golden_tsc_count_lower_refclk.offset);
static_assert(f23::active_cu_per_sh.offset == f24::active_cu_per_sh.offset && f24::active_rb_per_se.offset == f27::active_rb_per_se.offset);

}  // namespace

AtomError read_gfx_config(const AmdAtomImage& image, AtomGfxConfig* config) {
  *config = AtomGfxConfig();
  if (!image.is_open()) [[unlikely]] return AtomError::NotOpen;
  const AtomTable table = image.data_table(data::kGFX_Info);
  if (!table.present()) [[unlikely]] return table.error;
  // Legacy images carry ATOM_GFX_INFO_V2_1 or _V2_3, whose bytes after 0xB differ from the atomfirmware revisions of the same number, so the
  // image format decides which layout a 2.3 table has.
  const bool legacy_image = !image.atomfirmware_header();
  const bool legacy = legacy_image && table.frev == 2 && (table.crev == 1 || table.crev == 3);
  const bool v2 = !legacy_image && table.frev == 2 && ((table.crev >= 2 && table.crev <= 4) || table.crev == 7);
  const bool v3 = !legacy_image && table.frev == 3 && table.crev == 0;
  if (!legacy && !v2 && !v3) [[unlikely]] return AtomError::BadRevision;
  const AtomTableReader t(image, table);
  AtomGfxConfig c;
  c.frev = table.frev;
  c.crev = table.crev;
  // Byte 5 is the major version in every layout (GfxIpMajVer / gfxip_max_ver), byte 4 the minor.
  bool ok = t.u8(l21::GfxIpMinVer, &c.gfxip_minor) && t.u8(l21::GfxIpMajVer, &c.gfxip_major) && t.u8(l21::max_shader_engines, &c.max_shader_engines) &&
            t.u8(l21::max_cu_per_sh, &c.max_cu_per_sh) && t.u8(l21::max_sh_per_se, &c.max_sh_per_se) &&
            t.u8(l21::max_backends_per_se, &c.max_backends_per_se) && t.u8(l21::max_texture_channel_caches, &c.max_texture_channel_caches);
  c.tile_pipes_present = legacy || v3 || table.crev <= 3;
  if (ok && c.tile_pipes_present) ok = t.u8(l21::max_tile_pipes, &c.max_tile_pipes);
  if (ok && (v2 || v3)) ok = t.u32(f22::rlc_gpu_timer_refclk, &c.timer_refclk);
  if (ok && v2 && table.crev >= 3) ok = t.u8(f23::active_cu_per_sh, &c.active_cu_per_sh) && t.u8(f23::active_rb_per_se, &c.active_rb_per_se);
  if (ok && v2 && table.crev >= 4) {
    c.gc_parameters = true;
    ok = t.u16(f24::gc_num_gprs, &c.num_gprs) && t.u16(f24::gc_gsprim_buff_depth, &c.gs_prim_buffer_depth) &&
         t.u16(f24::gc_parameter_cache_depth, &c.parameter_cache_depth) && t.u16(f24::gc_wave_size, &c.wave_size) &&
         t.u16(f24::gc_max_waves_per_simd, &c.max_waves_per_simd) && t.u16(f24::gc_lds_size, &c.lds_size) &&
         t.u8(f24::gc_num_max_gs_thds, &c.max_gs_threads) && t.u8(f24::gc_gs_table_depth, &c.gs_table_depth) &&
         t.u8(f24::gc_double_offchip_lds_buffer, &c.double_offchip_lds_buffer) &&
         t.u8(f24::gc_max_scratch_slots_per_cu, &c.max_scratch_slots_per_cu);
  }
  if (ok && v3) {
    ok = t.u8(f30::active_wgp_per_se, &c.active_wgp_per_se) && t.u8(f30::active_rb_per_se, &c.active_rb_per_se) && t.u8(f30::active_se, &c.active_se);
  }
  if (!ok) [[unlikely]] return AtomError::TableMalformed;
  *config = c;
  return AtomError::None;
}

AtomError read_multimedia_info(const AmdAtomImage& image, AtomMultimediaInfo* info) {
  *info = AtomMultimediaInfo();
  if (!image.is_open()) [[unlikely]] return AtomError::NotOpen;
  const AtomTable table = image.data_table(data::kmultimedia_info);
  if (!table.present()) [[unlikely]] return table.error;
  if (!image.atomfirmware_header() || table.frev != 2 || table.crev != 1) [[unlikely]] return AtomError::BadRevision;
  namespace m = fw::atom_multimedia_info_v2_1;
  const AtomTableReader t(image, table);
  AtomMultimediaInfo r;
  const bool ok = t.u8(m::uvdip_min_ver, &r.uvd_ip_min) && t.u8(m::uvdip_max_ver, &r.uvd_ip_max) && t.u8(m::vceip_min_ver, &r.vce_ip_min) &&
                  t.u8(m::vceip_max_ver, &r.vce_ip_max) && t.u16(m::uvd_enc_max_input_width_pixels, &r.uvd_enc_max_width) &&
                  t.u16(m::uvd_enc_max_input_height_pixels, &r.uvd_enc_max_height) &&
                  t.u16(m::vce_enc_max_input_width_pixels, &r.vce_enc_max_width) &&
                  t.u16(m::vce_enc_max_input_height_pixels, &r.vce_enc_max_height) && t.u32(m::uvd_enc_max_bandwidth, &r.uvd_enc_max_bandwidth) &&
                  t.u32(m::vce_enc_max_bandwidth, &r.vce_enc_max_bandwidth);
  if (!ok) [[unlikely]] return AtomError::TableMalformed;
  *info = r;
  return AtomError::None;
}

}  // namespace hardware::amd_atom
