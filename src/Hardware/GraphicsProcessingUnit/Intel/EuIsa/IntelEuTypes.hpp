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

// Data types, their codes per generation, immediates and the numeric codes of the control fields (docs/Hardware/Intel/ExecutionUnitIsa.md
// sections 5.4, 5.5 and 11.3; checklist items C2 to C4). Floating-point immediates are handled as IEEE bit patterns only: the kernel is
// built without floating-point registers on some architectures, so nothing here computes with float or double.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuGeneration.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_eu {

// Every operand type of any generation. V, UV and VF exist only as immediates.
enum class Type : uint8_t { UB, B, UW, W, UD, D, UQ, Q, HF, F, DF, BF, HF8, BF8, V, UV, VF };
inline constexpr uint32_t kTypeCount = 17;

// Element size in bytes (V and UV fill word channels, VF float channels).
uint32_t type_size(Type type);
bool type_is_float(Type type);              // HF, F, DF, BF, HF8, BF8, VF
bool type_is_signed_integer(Type type);     // B, W, D, Q, V
bool type_is_vector_immediate(Type type);   // V, UV, VF
const char* type_name(Type type);

// Whether `type` can be a register operand, or an immediate, on the device (generation plus the device's 64-bit and bfloat16 support).
bool register_type_supported(const DeviceTraits& device, Type type);
bool immediate_type_supported(const DeviceTraits& device, Type type);

// Register-operand type codes (5.4): 3 bits before Gen8, 4 bits from Gen8. Empty when the generation has no such type.
[[nodiscard]] Optional<uint8_t> register_type_code(Generation g, Type type);
[[nodiscard]] Optional<Type> register_type_from_code(Generation g, uint8_t code);
// Immediate type codes (5.4).
[[nodiscard]] Optional<uint8_t> immediate_type_code(Generation g, Type type);
[[nodiscard]] Optional<Type> immediate_type_from_code(Generation g, uint8_t code);

// Three-source type codes (5.4). Gen6 has no field (float only): empty. Gen7 to Gen9 (Align16): one code for every source and one for the
// destination. Gen11 and later: 3 bits per operand, qualified by the execution-type bit returned in `float_exec` (Gen11: integer UD, D, UW,
// W, UB, B and float HF, F; Gen12 and later: integer UB, UW, UD, UQ, B, W, D, Q and float BF8, HF, F, DF, HF8, BF).
[[nodiscard]] Optional<uint8_t> three_source_type_code(Generation g, Type type);
[[nodiscard]] Optional<Type> three_source_type_from_code(Generation g, uint8_t code, bool float_exec);

// --- Immediates (11.3) -------------------------------------------------------------------------------------------------------------------

// A 16-bit immediate (UW, W, HF) is stored twice, in both halves of the 32-bit field.
constexpr uint32_t replicate16(uint16_t value) { return uint32_t(value) | (uint32_t(value) << 16); }

// V: eight signed 4-bit integers, nibble i = element i. Empty if a value is outside -8..7.
[[nodiscard]] Optional<uint32_t> pack_v(const int8_t (&values)[8]);
// UV: eight unsigned 4-bit integers. Empty if a value is above 15.
[[nodiscard]] Optional<uint32_t> pack_uv(const uint8_t (&values)[8]);
// Element i (0..7) of a V or UV immediate, extended to a word.
int16_t v_element(uint32_t packed, uint32_t index);
uint16_t uv_element(uint32_t packed, uint32_t index);

// VF: one restricted 8-bit float, bit 7 sign, bits 6:4 exponent biased by 3, bits 3:0 mantissa; 0x00 is +0.0 and 0x80 is -0.0.
// The IEEE single-precision bit pattern of a VF byte.
uint32_t vf_to_f32_bits(uint8_t vf);
// The VF byte of an IEEE single-precision value, or empty when the value is not exactly representable (out of range, too many mantissa
// bits, infinity, NaN, a denormal; 0.125 and -0.125 are not representable because the exponent-0, mantissa-0 code is zero).
[[nodiscard]] Optional<uint8_t> vf_from_f32_bits(uint32_t f32);
// Four VF values packed byte i = element i, or empty when one of them is not representable.
[[nodiscard]] Optional<uint32_t> pack_vf(const uint32_t (&f32_bits)[4]);

// --- Control-field codes (5.5) ----------------------------------------------------------------------------------------------------------

inline constexpr uint8_t kVxH = 0xFF;   // the vertical stride value meaning "VxH" (one-dimensional indirect)

// log2 of the channel count, 1 to 32 channels. Empty otherwise.
[[nodiscard]] Optional<uint8_t> exec_size_code(uint32_t channels);
inline uint32_t exec_size_from_code(uint8_t code) { return code <= 5 ? 1u << code : 0u; }
// Horizontal stride 0, 1, 2, 4 -> 0..3.
[[nodiscard]] Optional<uint8_t> hstride_code(uint32_t stride);
inline uint32_t hstride_from_code(uint8_t code) { return code == 0 ? 0u : 1u << (code - 1); }
// Width 1, 2, 4, 8, 16 -> 0..4.
[[nodiscard]] Optional<uint8_t> width_code(uint32_t width);
inline uint32_t width_from_code(uint8_t code) { return code <= 4 ? 1u << code : 0u; }
// Vertical stride 0, 1, 2, 4, 8, 16, 32 -> 0..6, VxH -> 15. Xe2 and later store 3 bits: VxH is 7 and 32 cannot be encoded.
[[nodiscard]] Optional<uint8_t> vstride_code(Generation g, uint32_t stride);
[[nodiscard]] Optional<uint32_t> vstride_from_code(Generation g, uint8_t code);
// Align1 three-source vertical stride (Gen11 and later): 0, 1 (Gen12 and later) or 2 (Gen11), 4, 8 -> 0..3. Code 3 also stands for 16
// when 16 elements of the operand's type are exactly one register (5.5); decoding code 3 gives 8.
[[nodiscard]] Optional<uint8_t> three_source_vstride_code(Generation g, uint32_t stride, uint32_t type_bytes);
uint32_t three_source_vstride_from_code(Generation g, uint8_t code, uint32_t type_bytes);

}  // namespace hardware::intel_eu
