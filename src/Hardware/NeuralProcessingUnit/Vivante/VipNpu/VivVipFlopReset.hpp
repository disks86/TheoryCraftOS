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

// The vendor's NN and TP "flop reset" (VipNpu.md 16.3; VipNpu.VendorReference.md): one NN convolution (3 x 2 input, 2 x 2 kernel, 2 x 1
// output) and one TP fully-connected layer over three TP cores that galcore runs after every hardware initialisation of the i.MX 8M Plus
// NPU (model 0x8000 revision 0x8002, customers 0x9F and 0xA0: VivVipChip::vendor_nn_tp_flop_reset) to bring the engines' flip-flops into
// a known state. Linux and Mesa do not run it, and both chips they support work without it, so the device runs it only when asked.
//
// The descriptors are built here from the job parameters of the reference (VivVipFlopResetTest packs them with the vendor's placeholder
// addresses and compares every word with the stored ones); the coefficient and TP kernel buffers are the stored bytes
// (VivVipVendorReference.hpp, generated from the reference), since neither the NN v8 run-length mode nor the TP kernel header is
// described (19). The streams are the vendor's (VendorReference 1 and 4): the job form with GL_SRAM_REMAP_ADDRESS, GL_NN_CONFIG = 0x40,
// and the epilogue.
//
// Everything lives in one device buffer laid out by kFlopResetLayout, every part 64-byte aligned.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcCommands.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipChips.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipDescriptor.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::viv_vip {

// The GL_NN_CONFIG value of the stored NN job (VendorReference 1, entry 5).
inline constexpr uint32_t kFlopResetNnConfig = 0x40;

struct VivVipFlopResetLayout {
  uint32_t nn_descriptor, nn_coefficients, nn_input, nn_output;
  uint32_t tp_descriptors, tp_kernel, tp_input, tp_output;
  uint32_t total;
};
// Byte offsets in the flop-reset buffer. The NN descriptor slot holds the 192-byte form; the TP descriptors are 128 bytes apart.
extern const VivVipFlopResetLayout kFlopResetLayout;

// The job parameters of the reference, at the given GPU addresses.
VivVipNnDescriptor flop_reset_nn_descriptor(uint32_t coefficients, uint32_t input, uint32_t output);
VivVipTpDescriptor flop_reset_tp_descriptor(uint32_t core, uint32_t input, uint32_t kernel, uint32_t output);

// Writes the descriptors (the chip's NN descriptor size: 128 or 192 bytes), the stored coefficient and kernel buffers and the inputs into
// `buffer`, the CPU view of the device buffer at GPU address `base`. The outputs are cleared. False: a view shorter than
// kFlopResetLayout.total, a base that is not 64-byte aligned or too high, or a descriptor field out of range.
[[nodiscard]] bool fill_flop_reset_buffer(ByteView buffer, uint32_t base, uint32_t nn_descriptor_bytes);
// Clears the two outputs again (before each run, so that the comparison sees this run's results).
void clear_flop_reset_outputs(ByteView buffer);
// Whether both outputs hold the reference's expected bytes (galcore checks them only in its debug build).
bool flop_reset_outputs_match(ConstByteView buffer);

// The two streams (VendorReference 1 and 4): writer errors mark the writer failed.
void append_flop_reset_nn(viv_gc::VivGcCommandWriter& writer, uint32_t base);
void append_flop_reset_tp(viv_gc::VivGcCommandWriter& writer, uint32_t base);
inline constexpr uint32_t kFlopResetStreamWords = 64;   // either stream fits (22 and 50 words)

// 16.3 item 2: after each job galcore waits for HI_IDLE_STATE = 0x7FFFFFFF, bit 14 ignored on customer 0x15 and on model 0x7000 revision
// 0x6205 product 0x70007 customer 0x12 (and on cores with a VIP scaler, which the database does not record). The bits compared.
uint32_t flop_reset_idle_mask(const VivVipChip& chip);

}  // namespace hardware::viv_vip
