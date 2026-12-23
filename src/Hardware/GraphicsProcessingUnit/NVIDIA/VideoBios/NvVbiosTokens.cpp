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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosTokens.hpp"

namespace hardware {
namespace nv_vbios {

namespace {

template <typename T>
void field(const NvVbiosBit& bit, const NvVbiosBitToken& token, uint32_t at, NvVbiosField<T>* out) {
  T value = 0;
  bool ok = false;
  if constexpr (sizeof(T) == 1) ok = bit.read8(token, at, &value);
  else if constexpr (sizeof(T) == 2) ok = bit.read16(token, at, &value);
  else ok = bit.read32(token, at, &value);
  out->present = ok;
  out->value = ok ? value : 0;
}

}  // namespace

void read_token_info(const NvVbiosBit& bit, const NvVbiosVersion& version, NvVbiosTokenInfo* out) {
  NvVbiosTokenInfo info;
  NvVbiosBitToken t;
  if (bit.find('i', &t)) {
    field(bit, t, 5, &info.feature);
    info.mobile = info.feature.present && (info.feature.value & 0x10) != 0;
    field(bit, t, 13, &info.dac_load_table_i);
  }
  if (version.major >= 0x60 && bit.find('A', &t) && t.length == 3) {
    field(bit, t, 0, &info.dac_load_table_a);
    uint8_t flags = 0;
    info.dac_sleep = bit.read8(t, 2, &flags) && (flags & 1) != 0;
  }
  if (bit.find('C', 1, &t)) {
    NvVbiosField<uint16_t> pointer;
    field(bit, t, 8, &pointer);
    info.pll_limits_table = {pointer.present, pointer.value};
  } else if (bit.find('C', 2, &t)) {
    field(bit, t, 0, &info.pll_limits_table);
  }
  if (bit.find('D', &t) && t.length == 4) field(bit, t, 2, &info.fp_mode_table);
  if (bit.find('L', &t) && t.length == 2) field(bit, t, 0, &info.lvds_table);
  if (bit.find('T', &t) && t.length == 2) field(bit, t, 0, &info.tmds_table);
  if (bit.find('U', 1, &t)) {
    field(bit, t, 0, &info.display_table);
    field(bit, t, 2, &info.display_flags_raw);
    field(bit, t, 3, &info.sli_table);
    const uint8_t f = info.display_flags_raw.value;
    info.display_flags = {(f & 0x01) != 0, (f & 0x02) != 0, (f & 0x04) != 0, (f & 0x08) != 0, (f & 0x10) != 0, (f & 0x20) != 0, (f & 0x40) != 0};
  }
  if (bit.find('d', 1, &t)) field(bit, t, 0, &info.dp_table);
  if (bit.find('p', 2, &t) && t.length >= 4) field(bit, t, 0, &info.falcon_table);
  if (bit.find('x', 1, &t) && t.length >= 3) {
    uint8_t module = 0, config = 0;
    info.has_mxm_token = bit.read8(t, 0, &info.mxm.version) && bit.read8(t, 1, &module) && bit.read8(t, 2, &config);
    info.mxm.form_factor = module & 0x0f;
    info.mxm.required = (config & 1) != 0;
    info.mxm.validation_failed = (config & 2) != 0;
    info.mxm.dcb_modification = (config >> 2) & 3;
    info.mxm.package = config >> 4;
    field(bit, t, 3, &info.mxm.dp_drive_scale);
    field(bit, t, 4, &info.mxm.sor_map);
    field(bit, t, 6, &info.mxm.ddc_map);
  }
  *out = info;
}

// --- Init table --------------------------------------------------------------------------------------------------------------------------

namespace {

// The init table's fields in offset order.
NvVbiosField<uint16_t> NvVbiosInitTable::*const kInitFields[] = {
    &NvVbiosInitTable::script_table,        &NvVbiosInitTable::macro_index_table,   &NvVbiosInitTable::macro_table,
    &NvVbiosInitTable::condition_table,     &NvVbiosInitTable::io_condition_table,  &NvVbiosInitTable::io_flag_condition_table,
    &NvVbiosInitTable::function_table,      &NvVbiosInitTable::private_boot_script, &NvVbiosInitTable::xlat_table,
    &NvVbiosInitTable::pcie_script,         &NvVbiosInitTable::devinit_image,       &NvVbiosInitTable::devinit_image_size,
    &NvVbiosInitTable::boot_scripts,        &NvVbiosInitTable::boot_scripts_size,   &NvVbiosInitTable::nvlink_config,
    &NvVbiosInitTable::non_gc6_boot_scripts, &NvVbiosInitTable::non_gc6_boot_scripts_size};

constexpr uint32_t kBmpInitTableBytes = 14;

}  // namespace

bool read_init_table(const NvVbiosRom& rom, const NvVbiosBit* bit, const NvVbiosBmp* bmp, NvVbiosInitTable* out) {
  NvVbiosInitTable table;
  NvVbiosBitToken t;
  if (bit && bit->find('I', 1, &t)) {
    table.source = NvVbiosInitTable::Source::BitI;
    table.length = t.length;
    for (uint32_t i = 0; i < sizeof(kInitFields) / sizeof(kInitFields[0]); ++i) field(*bit, t, 2 * i, &(table.*kInitFields[i]));
    table.has_pmu_images = t.length >= 0x1c;
    *out = table;
    return true;
  }
  if (bmp && bmp->offset() != 0 && bmp->info().init_table.present) {
    const uint32_t base = bmp->info().init_table.value;
    table.source = NvVbiosInitTable::Source::Bmp;
    table.length = kBmpInitTableBytes;
    for (uint32_t i = 0; 2 * i + 2 <= kBmpInitTableBytes; ++i) {
      NvVbiosField<uint16_t>& f = table.*kInitFields[i];
      f.present = rom.raw16(uint64_t{base} + 2 * i, &f.value);
    }
    *out = table;
    return true;
  }
  return false;
}

// --- Embedded EDID -----------------------------------------------------------------------------------------------------------------------

bool find_embedded_edid(const NvVbiosRom& rom, uint32_t* offset) {
  static constexpr uint8_t kHeader[8] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00};
  const ConstByteView header(kHeader, sizeof(kHeader));
  const ConstByteView data = rom.data();
  uint64_t from = 0;
  uint32_t at = 0;
  while (rom.find(header, from, &at)) {
    ConstByteView block;
    if (!data.try_subview(at, kEdidBlockBytes, &block)) return false;   // a header too close to the end: no later block fits either
    if (NvVbiosRom::sum_is_zero(block)) {
      *offset = at;
      return true;
    }
    from = uint64_t{at} + 1;
  }
  return false;
}

}  // namespace nv_vbios
}  // namespace hardware
