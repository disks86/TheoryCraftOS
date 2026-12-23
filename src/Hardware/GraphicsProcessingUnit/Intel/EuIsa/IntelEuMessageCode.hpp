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


// Internal helpers of the shared-function message builders (IntelEuSend, IntelEuSampler, IntelEuRenderTarget, IntelEuUrb, IntelEuLsc, ...):
// the one-channel ALU instructions that set up headers and descriptor registers. Not part of the unit's interface.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuInstruction.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_eu {

// `inst` when the native encoder accepts it for `device`, empty otherwise: a builder never hands out what the device cannot execute.
[[nodiscard]] Optional<Instruction> if_encodable(const DeviceTraits& device, const Instruction& inst);
// Doubleword channels of one register: 8 for 32-byte registers, 16 for 64-byte ones.
uint8_t register_channels(Generation g);
// A register that can hold a message header: a GRF, or an MRF on Gen4 to Gen6, at subregister 0, direct.
bool header_register_ok(Generation g, const Operand& header);
// A dword scalar in a GRF (type D or UD, direct, dword aligned): an index or temporary of the run-time descriptor code.
bool is_grf_scalar(const Operand& o);
// That scalar as a source: region <0;1,0>, type UD.
Operand scalar_source(const Operand& o);
// a0.0 as a UD destination, the register descriptor of a SEND.
Operand a0_descriptor_destination();
// One channel, NoMask: `op dst:UD, src0, src1` (src1 an ARF null for a one-source operation).
[[nodiscard]] Optional<Instruction> scalar_op(const DeviceTraits& device, Mnemonic op, const Operand& dst, const Operand& src0,
                                              const Operand& src1);
// The same with header doubleword `dword` as the destination.
[[nodiscard]] Optional<Instruction> header_scalar_op(const DeviceTraits& device, Mnemonic op, const Operand& header, uint32_t dword,
                                                     const Operand& src0, const Operand& src1);
// Header doubleword `dword` as a scalar UD source (the header must be a GRF).
Operand header_dword_source(const Operand& header, uint32_t dword);
// A whole register of zeros: MOV reg:UD, 0:UD over the register's doubleword channels, NoMask (any generation; a GRF, or an MRF on Gen4 to
// Gen6, at subregister 0).
[[nodiscard]] Optional<Instruction> zero_register(const DeviceTraits& device, const Operand& reg);
// A run-time or constant doubleword value: an immediate of type UD or D, or a GRF scalar (is_grf_scalar).
bool is_dword_value(const Operand& value);
// MOV header.dword:UD, value (an immediate or a GRF scalar, see is_dword_value), one channel, NoMask.
[[nodiscard]] Optional<Instruction> set_header_dword_from(const DeviceTraits& device, const Operand& header, uint32_t dword, const Operand& value);

}  // namespace hardware::intel_eu
