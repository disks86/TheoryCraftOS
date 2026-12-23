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

// The A2xx unit's entry in the driver registry (docs/Hardware/DriverArchitecture.md; docs/Hardware/Qualcomm/AdrenoA2xx.md 1, 4, 15, 18).
//
// A node matches through "qcom,adreno", "amd,imageon" or "qcom,kgsl-3d0" (the specific "-XYZ.W" strings come first in a node's list, so the generic
// ones are what the registry sees). The factory takes the chip ID from the node: a "qcom,adreno-XYZ.W", "amd,imageon-200.N" or "qcom,adreno-%08x"
// compatible, else the legacy "qcom,chipid" cell. An ID of another generation refuses the node (the A3xx and later units take it); a node with no ID
// at all is accepted and start() reads the ID from the GPU in KGSL's numbering.
//
// start(): the register range ("kgsl_3d0_reg_memory", or the only one), every listed clock on (the rate on "core", else "core_clk", 200 MHz without
// an OPP table), the chip ID read if the node gave none, the two microcode images, the GPU's init, then the interrupt ("kgsl_3d0_irq", or the only
// one) with its thread half; without a line the unit polls. Every failure undoes what was done, in reverse order.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxChip.hpp"

namespace hardware::adreno_a2xx {

enum class NodeId : uint8_t {
  Known,         // the node names an A2xx chip: `chip` holds it
  NoId,          // the node gives no chip ID (read it from the GPU)
  OtherChip,     // the node names a chip of another generation
};
struct NodeIdentity {
  NodeId kind = NodeId::NoId;
  ChipIdentity chip;
};
// The chip the node describes (its compatibles in order, then `qcom,chipid`, which `chipid` holds, empty if absent).
NodeIdentity identify_node(const driver::PlatformDevice& device, ConstByteView chipid);

void register_adreno_a2xx(driver::DriverRegistry& registry);

}  // namespace hardware::adreno_a2xx
