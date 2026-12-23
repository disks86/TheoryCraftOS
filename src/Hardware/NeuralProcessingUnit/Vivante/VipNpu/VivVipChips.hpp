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

// Which VIP NPU a Vivante core is (VipNpu.md section 1) and every per-chip decision the rest of the unit takes from it: the feature
// database lookup of 1.2 over the generated table (VivVipChipTable.hpp), the NN core version and its coefficient format, the descriptor size
// of 11.11, the descriptor limits the database gives (offset bits, kernel size), the vendor's GL_NN_CONFIG rule of 10.4, the flop-reset
// classification of 16.3 and the register 0x090 bit 6 rule of 7.3.
//
// Pure functions over constant tables: no state, safe from any thread.
#pragma once
#include <stdint.h>
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipChipTable.hpp"

namespace hardware::viv_vip {

enum class ChipStatus : uint8_t {
  Npu,            // an NPU this unit drives
  NoCore,         // the model register read 0: nothing answered (Linux: ENXIO)
  NotInDatabase,  // the five-tuple has no entry: no NPU (section 1.1)
  NotAnNpu,       // the entry has no NN cores: a GPU, the GC unit's business
  NnV6,           // NN v6: neither the coefficient format nor the descriptor beyond a plain convolution has a public source (19)
};
const char* chip_status_name(ChipStatus status);

enum class CoefficientFormat : uint8_t { ZeroRunLength /* v7, 11.5 */, VariableLength /* v8, 11.6 */ };

// The largest number of NN cores the 64-byte NN v8 coefficient header can describe: stream_size[] starts at byte 0x1C (Descriptors 3).
inline constexpr uint32_t kV8HeaderMaxCores = 9;
// VIP SRAM bytes 0..0x7FF are never used for kernels or images (section 3): the kernel cache starts here.
inline constexpr uint32_t kSramReserved = 0x800;
// galcore reserves [4 MiB, 4 MiB + VIP_SRAM_SIZE) of the GPU address space for the SRAM window (3, 5.5, 9.1).
inline constexpr uint32_t kSramWindowBase = 0x00400000;

struct VivVipChip {
  const VivVipChipEntry* entry = nullptr;
  uint32_t nn_version = 0;            // 7 or 8
  CoefficientFormat coefficients = CoefficientFormat::ZeroRunLength;
  uint32_t nn_cores = 0;              // NNCoreCount
  uint32_t tp_cores = 0;              // TPEngine_CoreCount (0 on C20, C21: no TP operations)
  uint32_t vip_sram_bytes = 0;
  uint32_t axi_sram_bytes = 0;
  uint32_t zrl_bits = 0;              // NN_ZRL_BITS: the widest run-length field the v7 decoder takes
  uint32_t accum_buffer_depth = 0;    // NNAccumBufferDepth
  uint32_t input_buffer_depth = 0;    // NNInputBufferDepth
  bool float_post_mult = false;       // NN_FLOAT_POST_MULT (11.3)
  bool tp_bfloat16 = false;           // TP_BFLOAT16 (11.8)
  bool also_gpu = false;              // COMPUTE_ONLY = 0: the core can be a GPU as well (1.2)
  uint32_t nn_descriptor_bytes = 0;   // 128, or 192 with NN_TENSOR_ADD_FIELD_MOVE_TO_EXT_CMD (11.11)
  bool extended_descriptor = false;
  uint32_t offset_bits = 0;           // NN_INIMAGE_OFFSET_BITS: width of the two's-complement input offsets (11.2)
  uint32_t kernel_max = 0;            // NN_KERNEL_X_SIZE: the largest kernel extent (11.1)
  uint32_t nn_config = 0;             // GL_NN_CONFIG by the vendor generator's rule (10.4)
  bool coefficient_header_fits = true;   // v8: at most kV8HeaderMaxCores NN cores (19, "NN v8 header with 12 NN cores")
  bool shifted_instruction_address = false;   // customer 0x85: instruction-address registers hold address >> 6 in bits 25:0 (5.5)
  bool vendor_flop_reset = false;     // galcore selects its PPU/NN/TP flop resets for this core (16.3 item 1)
  bool vendor_nn_tp_flop_reset = false;   // ... and has the stored NN and TP jobs for it (0x8000/0x8002, customers 0x9F, 0xA0)
  bool reorder_fix_bit_without_axi_sram = false;   // galcore sets register 0x090 bit 6 when the platform declares no AXI SRAM (7.3)
  bool reorder_fix_bit_with_axi_sram = false;      // ... and when it does (only C6 lacks HI_REORDER_FIX)

  bool has(ChipFeature feature) const { return entry && entry->has(feature); }
  uint32_t value(ChipValue v) const { return entry ? entry->value(v) : 0; }
};

// Section 1.2 rules 1 and 2: a formal entry whose five values are all equal; failing that an informal entry with equal model, product,
// ECO and customer whose revision is equal, or else equal once both are masked with 0xFFF0. Null when nothing matches.
const VivVipChipEntry* find_chip_entry(uint32_t model, uint32_t revision, uint32_t product_id, uint32_t eco_id, uint32_t customer_id);

// The whole decision for an identified core. `out` is filled for Npu only.
[[nodiscard]] ChipStatus describe_chip(uint32_t model, uint32_t revision, uint32_t product_id, uint32_t eco_id, uint32_t customer_id,
                                       VivVipChip* out);
// The decisions for one database entry (the tests walk all 21).
[[nodiscard]] ChipStatus describe_entry(const VivVipChipEntry& entry, VivVipChip* out);

// GL_NN_CONFIG fields (5.5) and the vendor generator's rule (10.4).
inline constexpr uint32_t kNnConfigDisableZdpn = 1u << 2;
inline constexpr uint32_t kNnConfigDisableSwtiling = 1u << 3;
inline constexpr uint32_t kNnConfigSmallBatch = 1u << 4;
inline constexpr uint32_t kNnConfigDdrBurstShift = 5;
uint32_t vendor_nn_config(const VivVipChipEntry& entry);

// The customers on galcore's NN/TP flop-reset list (16.3 item 1).
bool on_flop_reset_customer_list(uint32_t customer_id);

}  // namespace hardware::viv_vip
