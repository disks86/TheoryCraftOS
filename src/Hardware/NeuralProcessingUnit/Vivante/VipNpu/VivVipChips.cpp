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

#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipChips.hpp"

namespace hardware::viv_vip {

const char* chip_status_name(ChipStatus status) {
  switch (status) {
    case ChipStatus::Npu: return "VIP NPU";
    case ChipStatus::NoCore: return "no core (model 0)";
    case ChipStatus::NotInDatabase: return "not in the VIP feature database";
    case ChipStatus::NotAnNpu: return "no NN cores (a GPU)";
    case ChipStatus::NnV6: return "NN v6 not supported";
  }
  return "?";
}

const VivVipChipEntry* find_chip_entry(uint32_t model, uint32_t revision, uint32_t product_id, uint32_t eco_id, uint32_t customer_id) {
  for (const VivVipChipEntry& entry : kChipTable) {
    if (entry.formal_release && entry.model == model && entry.revision == revision && entry.product_id == product_id &&
        entry.eco_id == eco_id && entry.customer_id == customer_id)
      return &entry;
  }
  // Rule 2. Every entry with an equal revision also agrees after masking; prefer it, so that two informal entries one revision step apart
  // (none in this table, but the rule allows them) resolve to the exact one.
  const VivVipChipEntry* masked = nullptr;
  for (const VivVipChipEntry& entry : kChipTable) {
    if (entry.formal_release || entry.model != model || entry.product_id != product_id || entry.eco_id != eco_id ||
        entry.customer_id != customer_id)
      continue;
    if (entry.revision == revision) return &entry;
    if (!masked && (entry.revision & 0xFFF0u) == (revision & 0xFFF0u)) masked = &entry;
  }
  return masked;
}

uint32_t vendor_nn_config(const VivVipChipEntry& entry) {
  uint32_t value = 0;
  if (!entry.has(ChipFeature::NnZdp3) && !entry.has(ChipFeature::NnZdp6)) value |= kNnConfigDisableZdpn;
  if (!entry.has(ChipFeature::NnStrideSupport)) value |= kNnConfigDisableSwtiling;
  const bool batch_fixed = entry.has(ChipFeature::NnSmallbatchPhase1) && entry.has(ChipFeature::NnCommandKernelRequestConfictFix);
  const bool excepted = entry.model == 0x8000 && entry.revision == 0x7120 && (entry.customer_id == 0x80 || entry.customer_id == 0x92);
  if (!batch_fixed && !excepted) value |= kNnConfigSmallBatch;
  // DDR_BURST_SIZE: 2 for 256-byte kernel bursts, 0 for 64-byte ones (every entry has one of the two; VivVipChipsTest checks it).
  if (entry.value(ChipValue::DdrKernelBurstSize) == 256) value |= 2u << kNnConfigDdrBurstShift;
  return value;
}

bool on_flop_reset_customer_list(uint32_t customer_id) {
  static constexpr uint32_t kCustomers[] = {0x09, 0x15, 0x23, 0x7D, 0x7F, 0x80, 0x82, 0x83, 0x84, 0x85, 0x86, 0x88, 0x92,
                                            0x96, 0x97, 0x98, 0x99, 0x9F, 0xA0, 0xA1, 0xA3, 0xA5, 0xA9, 0xB3, 0xB5};
  for (uint32_t customer : kCustomers)
    if (customer == customer_id) return true;
  return false;
}

ChipStatus describe_entry(const VivVipChipEntry& entry, VivVipChip* out) {
  if (entry.nn_cores == 0) [[unlikely]] return ChipStatus::NotAnNpu;
  if (entry.nn_version < 7) [[unlikely]] return ChipStatus::NnV6;
  VivVipChip chip;
  chip.entry = &entry;
  chip.nn_version = entry.nn_version;
  chip.coefficients = entry.nn_version >= 8 ? CoefficientFormat::VariableLength : CoefficientFormat::ZeroRunLength;
  chip.nn_cores = entry.nn_cores;
  chip.tp_cores = entry.tp_cores;
  chip.vip_sram_bytes = entry.vip_sram_bytes;
  chip.axi_sram_bytes = entry.axi_sram_bytes;
  chip.zrl_bits = entry.zrl_bits;
  chip.accum_buffer_depth = entry.accum_buffer_depth;
  chip.input_buffer_depth = entry.input_buffer_depth;
  chip.float_post_mult = entry.float_post_mult;
  chip.tp_bfloat16 = entry.tp_bfloat16;
  chip.also_gpu = !entry.compute_only;
  chip.extended_descriptor = entry.has(ChipFeature::NnTensorAddFieldMoveToExtCmd);
  chip.nn_descriptor_bytes = chip.extended_descriptor ? 192 : 128;
  chip.offset_bits = entry.value(ChipValue::NnInimageOffsetBits);
  chip.kernel_max = entry.value(ChipValue::NnKernelXSize);
  chip.nn_config = vendor_nn_config(entry);
  chip.coefficient_header_fits = chip.coefficients != CoefficientFormat::VariableLength || entry.nn_cores <= kV8HeaderMaxCores;
  chip.shifted_instruction_address = entry.customer_id == 0x85;
  // 16.3: every model 0x7000 and 0x8000 entry lacks one of the three flop-reset fixes; customer 0x15 always gets the resets.
  chip.vendor_flop_reset = entry.model == 0x7000 || entry.model == 0x8000 || entry.customer_id == 0x15;
  chip.vendor_nn_tp_flop_reset = chip.vendor_flop_reset && on_flop_reset_customer_list(entry.customer_id) && entry.model == 0x8000 &&
                                 entry.revision == 0x8002 && entry.product_id == 0x5080009 && entry.eco_id == 0x6000000 &&
                                 (entry.customer_id == 0x9F || entry.customer_id == 0xA0);
  // 7.3: every NPU entry has HI_DEFAULT_ENABLE_REORDER_FIX = 1 (VipNpu.md 7.3); the bit is set unless the platform declares AXI SRAM and
  // the entry has HI_REORDER_FIX.
  chip.reorder_fix_bit_without_axi_sram = true;
  chip.reorder_fix_bit_with_axi_sram = !entry.has(ChipFeature::HiReorderFix);
  if (out) *out = chip;
  return ChipStatus::Npu;
}

ChipStatus describe_chip(uint32_t model, uint32_t revision, uint32_t product_id, uint32_t eco_id, uint32_t customer_id, VivVipChip* out) {
  if (model == 0) [[unlikely]] return ChipStatus::NoCore;
  const VivVipChipEntry* entry = find_chip_entry(model, revision, product_id, eco_id, customer_id);
  if (!entry) return ChipStatus::NotInDatabase;
  return describe_entry(*entry, out);
}

}  // namespace hardware::viv_vip
