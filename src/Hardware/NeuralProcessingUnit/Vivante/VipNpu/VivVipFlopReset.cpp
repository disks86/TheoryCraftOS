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

#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipFlopReset.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipStream.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipVendorReference.hpp"

namespace hardware::viv_vip {

namespace {

constexpr uint32_t kPart = kDescriptorAlignment;
constexpr uint32_t round_part(uint32_t bytes) { return (bytes + kPart - 1) & ~(kPart - 1); }

constexpr VivVipFlopResetLayout make_layout() {
  VivVipFlopResetLayout l{};
  uint32_t at = 0;
  l.nn_descriptor = at;
  at += round_part(kNnDescriptorMaxWords * 4);
  l.nn_coefficients = at;
  at += round_part(vendor::kNnCoefficientBytes);
  l.nn_input = at;
  at += round_part(vendor::kNnInputBytes);
  l.nn_output = at;
  at += round_part(vendor::kNnOutputBytes);
  l.tp_descriptors = at;
  at += vendor::kTpCores * kTpDescriptorWords * 4;
  l.tp_kernel = at;
  at += round_part(vendor::kTpKernelBytes);
  l.tp_input = at;
  at += round_part(vendor::kTpInputBytes);
  l.tp_output = at;
  at += round_part(vendor::kTpOutputBytes);
  l.total = at;
  return l;
}

// VendorReference 5: 64 output units split 22 / 21 / 21, each core's kernel block 0x140 bytes after the last.
constexpr uint32_t kTpUnits[vendor::kTpCores] = {22, 21, 21};
constexpr uint32_t kTpKernelBlock = 0x140;
static_assert(kTpUnits[0] + kTpUnits[1] + kTpUnits[2] == vendor::kTpOutputBytes);
static_assert(vendor::kTpCores * kTpKernelBlock == vendor::kTpKernelBytes);

void store(ArrayView<const uint32_t> words, ByteView out) {
  uint64_t at = 0;
  for (const uint32_t word : words) {
    out[at] = static_cast<uint8_t>(word);
    out[at + 1] = static_cast<uint8_t>(word >> 8);
    out[at + 2] = static_cast<uint8_t>(word >> 16);
    out[at + 3] = static_cast<uint8_t>(word >> 24);
    at += 4;
  }
}

}  // namespace

const VivVipFlopResetLayout kFlopResetLayout = make_layout();

VivVipNnDescriptor flop_reset_nn_descriptor(uint32_t coefficients, uint32_t input, uint32_t output) {
  // VendorReference 2. The multiplier's bits 0, 7 and 15 are set (post_multiplier fields 0x1 in words 2, 17 and 22), the shift is 10.
  VivVipNnDescriptor d;
  d.no_z_offset = true;
  d.kernel_xy_size = 2;
  d.kernel_y_size = 2;
  d.kernel_z_size = 1;
  d.kernels_per_core = 1;
  d.pooling_xy_size = 1;
  d.layer_flush = true;
  d.in_x_size = 3;
  d.in_y_size = 2;
  d.in_x_stride = 3;
  d.in_y_stride = 2;
  d.offset_bits = 5;
  d.post_multiplier = 0x8081;
  d.post_shift = 0xA;
  d.out_x_size = 2;
  d.out_y_size = 1;
  d.out_z_size = 1;
  d.out_x_stride = 2;
  d.out_y_stride = 1;
  d.rounding_mode = 1;
  d.tile_x = 2;
  d.tile_y = 1;
  d.kernel_address = coefficients;
  d.in_address = input;
  d.out_address = output;
  d.kernel_caching = CacheMode::Full;
  d.kernel_cache_start = kSramReserved;
  d.kernel_cache_end = 0x880;
  d.image_cache_end = kSramReserved;
  d.vendor_word18_bit28 = true;
  d.mesa_words_28_30 = false;
  return d;
}

VivVipTpDescriptor flop_reset_tp_descriptor(uint32_t core, uint32_t input, uint32_t kernel, uint32_t output) {
  const uint32_t c = core < vendor::kTpCores ? core : vendor::kTpCores - 1;
  uint32_t first_unit = 0;
  for (uint32_t i = 0; i < c; ++i) first_unit += kTpUnits[i];
  VivVipTpDescriptor d;
  d.in_x_size = 1;
  d.in_y_size = 1;
  d.in_z_size = 2;
  d.in_stride = 1;
  d.in_slice = 1;
  d.in_tile_sequence = 3;
  d.in_image_global_mem = true;
  d.alu_i2f = true;
  d.alu_horz_proc_count = kTpUnits[c] - 1;
  d.alu_f2i = true;
  d.alu_load_pwl_lut_global_mem = true;
  d.in_tile_x_size = d.in_tile_y_size = d.in_tile_x_inc = d.in_tile_y_inc = 1;
  d.in_address = input;
  d.alu_load_pwl_lut_address = kernel + c * kTpKernelBlock;
  d.out_image_global_mem = true;
  d.no_flush = c + 1 < vendor::kTpCores;   // the last core flushes (10.5)
  d.last = true;
  d.out_address = output + first_unit;
  d.out_loop_inc[4] = 1;
  d.out_loop_count[4] = kTpUnits[c];
  d.flat_rounding_mode = 1;
  d.integer_rounding_mode = 1;
  d.alu_output_postshift = 9;
  d.alu_output_post_multiplier = 0x81;
  return d;
}

bool fill_flop_reset_buffer(ByteView buffer, uint32_t base, uint32_t nn_descriptor_bytes) {
  const VivVipFlopResetLayout& l = kFlopResetLayout;
  if (buffer.size() < l.total || (base & (kPart - 1)) != 0 || base > 0xFFFFFFFFu - l.total) [[unlikely]] return false;
  if (nn_descriptor_bytes != kNnDescriptorMinWords * 4 && nn_descriptor_bytes != kNnDescriptorMaxWords * 4) [[unlikely]] return false;
  buffer.first(l.total).fill(0);
  uint32_t words[kNnDescriptorMaxWords];
  const ArrayView<uint32_t> nn = ArrayView<uint32_t>(words).first(nn_descriptor_bytes / 4);
  if (!pack_nn_descriptor(flop_reset_nn_descriptor(base + l.nn_coefficients, base + l.nn_input, base + l.nn_output), nn).ok) [[unlikely]]
    return false;
  store(nn, buffer.subview(l.nn_descriptor, nn_descriptor_bytes));
  store(ArrayView<const uint32_t>(vendor::kNnCoefficients), buffer.subview(l.nn_coefficients, vendor::kNnCoefficientBytes));
  buffer.subview(l.nn_input, vendor::kNnInputBytes).fill(vendor::kNnInputValue);
  for (uint32_t core = 0; core < vendor::kTpCores; ++core) {
    const ArrayView<uint32_t> tp = ArrayView<uint32_t>(words).first(kTpDescriptorWords);
    const VivVipTpDescriptor d = flop_reset_tp_descriptor(core, base + l.tp_input, base + l.tp_kernel, base + l.tp_output);
    if (!pack_tp_descriptor(d, tp).ok) [[unlikely]] return false;
    store(tp, buffer.subview(l.tp_descriptors + core * kTpDescriptorWords * 4, kTpDescriptorWords * 4));
  }
  store(ArrayView<const uint32_t>(vendor::kTpKernel), buffer.subview(l.tp_kernel, vendor::kTpKernelBytes));
  buffer.subview(l.tp_input, vendor::kTpInputBytes).fill(vendor::kTpInputValue);
  return true;
}

void clear_flop_reset_outputs(ByteView buffer) {
  const VivVipFlopResetLayout& l = kFlopResetLayout;
  if (buffer.size() < l.total) [[unlikely]] return;
  buffer.subview(l.nn_output, vendor::kNnOutputBytes).fill(0);
  buffer.subview(l.tp_output, vendor::kTpOutputBytes).fill(0);
}

bool flop_reset_outputs_match(ConstByteView buffer) {
  const VivVipFlopResetLayout& l = kFlopResetLayout;
  if (buffer.size() < l.total) [[unlikely]] return false;
  bool match = true;
  for (const uint8_t value : buffer.subview(l.nn_output, vendor::kNnOutputBytes)) match &= value == vendor::kNnOutputValue;
  for (const uint8_t value : buffer.subview(l.tp_output, vendor::kTpOutputBytes)) match &= value == vendor::kTpOutputValue;
  return match;
}

void append_flop_reset_nn(viv_gc::VivGcCommandWriter& writer, uint32_t base) {
  JobOptions options;
  options.form = JobForm::Vendor;
  options.nn_config = kFlopResetNnConfig;
  append_nn_job(writer, base + kFlopResetLayout.nn_descriptor, options);
  append_epilogue(writer);
}

void append_flop_reset_tp(viv_gc::VivGcCommandWriter& writer, uint32_t base) {
  JobOptions options;
  options.form = JobForm::Vendor;
  for (uint32_t core = 0; core < vendor::kTpCores; ++core)
    append_tp_job(writer, base + kFlopResetLayout.tp_descriptors + core * kTpDescriptorWords * 4, core, vendor::kTpCores, true, options);
  append_epilogue(writer);
}

uint32_t flop_reset_idle_mask(const VivVipChip& chip) {
  constexpr uint32_t kAll = 0x7FFFFFFF, kBit14 = 1u << 14;
  if (!chip.entry) return kAll;
  const VivVipChipEntry& e = *chip.entry;
  const bool ignore14 = e.customer_id == 0x15 || (e.model == 0x7000 && e.revision == 0x6205 && e.product_id == 0x70007 && e.customer_id == 0x12);
  return ignore14 ? kAll & ~kBit14 : kAll;
}

}  // namespace hardware::viv_vip
