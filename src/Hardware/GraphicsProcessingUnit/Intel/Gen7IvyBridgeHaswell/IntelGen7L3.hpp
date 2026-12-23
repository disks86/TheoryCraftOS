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

// The L3 cache configuration of docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 11 ("L3 cache configuration"): choosing one of
// the chip's valid partitionings for what a workload needs, the values of L3SQCREG1, L3CNTLREG2, L3CNTLREG3 and (Haswell) the L3
// atomics registers for it, and the programming sequence that switches the partitioning inside a command stream.
//
// The choice is the document's: a weight vector over the eight partitions (SLM, URB, ALL, DC, RO, IS, C, T), normalized to sum 1,
// against each configuration's way counts normalized the same way; the configuration with the smallest sum of absolute differences
// wins, the first one on a tie. A configuration that lacks a partition the workload needs (SLM, URB, or DC with no ALL) is excluded.
// The arithmetic is exact: weights are integers (tenths of the document's values) and the sums are compared by cross-multiplication,
// so no floating point is needed in the kernel.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7PipeControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_gen7 {

// Weights per partition (index doc::L3Partition), in tenths: 10 is the document's 1.0.
struct L3Weights {
  uint16_t w[doc::kL3PartitionCount] = {};
};

// What a workload needs from the L3.
struct L3Needs {
  bool urb = true;                  // the 3D pipeline (vertices between stages, push constants)
  bool data_cluster = false;        // shaders read or write memory through the data cluster (DC 0.1)
  bool shared_local_memory = false; // compute shaders use shared local memory (SLM 1)
};

// The document's default weights (Mesa's): URB 1.0, RO 1.0 (0.5 on Bay Trail), DC 0.1 and SLM 1 when needed.
L3Weights default_l3_weights(const Gen7Variant& variant, const L3Needs& needs);

// The index (into l3_configs(variant)) of the configuration closest to `weights`. Unsupported when every configuration lacks a
// partition the weights need; BadArgument for all-zero weights.
[[nodiscard]] intel_mem::MemStatus choose_l3_config(const Gen7Variant& variant, const L3Weights& weights, uint32_t* index);

// Size in KiB of a partition of `ways` ways: ways x 2 KiB x the chip's L3 banks (section 11).
uint32_t l3_partition_kib(const Gen7Variant& variant, uint32_t ways);
// The URB size the 3D pipeline can use with a configuration (its URB partition).
uint32_t l3_urb_kib(const Gen7Variant& variant, const doc::L3Config& config);
// Whether a configuration has a data-cluster partition (its own DC ways or an ALL partition, which holds the data cluster too).
bool l3_has_dc(const doc::L3Config& config);

// The register values for a configuration (steps 2 to 5).
struct L3Registers {
  uint32_t sqcreg1 = 0;      // GEN7_L3SQCREG1 0xb010
  uint32_t cntlreg2 = 0;     // GEN7_L3CNTLREG2 0xb020
  uint32_t cntlreg3 = 0;     // GEN7_L3CNTLREG3 0xb024
  bool haswell = false;      // the two below are written (Haswell only)
  uint32_t scratch1 = 0;     // HSW_SCRATCH1 0xb038: bit 27 L3 data atomics disable, set when there is no DC partition
  uint32_t row_chicken3 = 0; // HSW_ROW_CHICKEN3 0xe49c: masked, bit 22 the write enable of bit 6 (global atomics disable)
};
// Invalid when a way count does not fit its field (a configuration that is not one of the chip's).
[[nodiscard]] intel_mem::MemStatus l3_registers(const Gen7Variant& variant, const doc::L3Config& config, L3Registers* out);

// The L3SQCREG1 value with the credits only (0x00730000 Ivy Bridge, 0x00d30000 Bay Trail, 0x00610000 Haswell).
uint32_t l3_sqcreg1_credits(const Gen7Variant& variant);

// Dwords the programming sequence takes at most: three PIPE_CONTROL requests of at most kMaxCommands commands each, and five
// single-register MI_LOAD_REGISTER_IMMs.
inline constexpr uint32_t kL3SequenceMaxDwords = 3 * IntelGen7PipeControl::kMaxCommands * pc::kDwords + 5 * 3;

// Writes the programming sequence (step 1's three PIPE_CONTROLs through the rule function, then one MI_LOAD_REGISTER_IMM per
// register in the document's order). Nothing is written (and the PIPE_CONTROL count is unchanged) unless all of it fits: NoSpace.
[[nodiscard]] intel_mem::MemStatus emit_l3_config(intel_mem::IntelMemCommandWriter& writer, IntelGen7PipeControl& pipe_control,
                                                  const Gen7Variant& variant, const doc::L3Config& config);

}  // namespace hardware::intel_gen7
