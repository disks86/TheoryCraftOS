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

// The pixel interpolator, SFID 11, Gen7 to Xe3 (docs/Hardware/Intel/ExecutionUnitIsa.md 11.11.7; checklist item G10): the descriptor
// with its message data (shared offset, sample index), slot group, location type, perspective, coarse pixel rate and SIMD mode, the
// payload and response lengths, the parser, the run-time message data through a register descriptor, and the SEND. Xe3P has no pixel
// interpolator.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuSend.hpp"

namespace hardware::intel_eu {

enum class PiLocation : uint8_t { SharedOffset, SamplePosition, Centroid, PerSlotOffset };

struct PixelInterpolatorMessage {
  PiLocation location = PiLocation::Centroid;
  bool linear = false;               // bit 14: non-perspective
  bool coarse = false;               // bit 15: coarse pixel rate (Gen11 and later)
  uint8_t channels = 8;              // bit 16: SIMD8 or SIMD16
  bool high_slot_group = false;      // bit 11: channels 16 to 31
  int8_t x_offset = 0, y_offset = 0; // SharedOffset: signed, in 1/16 pixel, -8 to 7 (bits 3:0 and 7:4)
  uint8_t sample_index = 0;          // SamplePosition: 0 to 15 (bits 7:4)
  // The message data comes from a register descriptor at run time (pixel_interpolator_dynamic_code): bits 7:0 of the immediate stay 0,
  // and the offsets and sample index above must be 0.
  bool dynamic_data = false;
  constexpr bool operator==(const PixelInterpolatorMessage&) const = default;
};

// Payload registers: 1 (a dummy register, no header) for the shared offset, sample position and centroid; two vectors of per-channel D
// offsets (X then Y, 1/16 pixel, -8 to 7) for the per-slot offset. Response: two vectors (the barycentric coordinates). A vector is
// channels x 4 bytes, so 1 register for SIMD8 and 2 for SIMD16 with 32-byte registers, 1 for SIMD16 from Xe2.
[[nodiscard]] Optional<Descriptor> pixel_interpolator_descriptor(Generation g, const PixelInterpolatorMessage& m);
// Empty for a descriptor with bits the interpolator does not define (bits 10:8, 18:17 and the header bit) or whose message data does not
// match its type.
[[nodiscard]] Optional<PixelInterpolatorMessage> parse_pixel_interpolator_descriptor(Generation g, uint32_t desc);
// The message data byte of a shared offset (x in bits 3:0, y in 7:4) or of a sample index (bits 7:4). Empty out of range.
[[nodiscard]] Optional<uint8_t> pi_shared_offset_data(int32_t x_sixteenths, int32_t y_sixteenths);
[[nodiscard]] Optional<uint8_t> pi_sample_data(uint32_t sample_index);

// Run-time message data: AND temp, data, 0xff; OR a0.0, temp, static_desc. `static_desc` is the descriptor value of a dynamic_data message
// (its bits 7:0 zero); `data` holds the message data byte computed by the kernel. Empty for a static descriptor with bits 7:0 set or
// operands that are not GRF scalars.
[[nodiscard]] Optional<InstructionSequence> pixel_interpolator_dynamic_code(const DeviceTraits& device, uint32_t static_desc, const Operand& data,
                                                                           const Operand& temp);

struct PixelInterpolatorSend {
  PixelInterpolatorMessage message;
  Operand payload;                   // the dummy register or the first offset register
  Operand response;                  // the first of the coordinate registers
  bool register_descriptor = false;  // the descriptor is in a0.0 (pixel_interpolator_dynamic_code); requires message.dynamic_data
};
// The SEND, execution size = the message's channels. Empty for a message the descriptor builder refuses or a register descriptor without
// dynamic data.
[[nodiscard]] Optional<Instruction> build_pixel_interpolator_send(const DeviceTraits& device, const PixelInterpolatorSend& send);

}  // namespace hardware::intel_eu
