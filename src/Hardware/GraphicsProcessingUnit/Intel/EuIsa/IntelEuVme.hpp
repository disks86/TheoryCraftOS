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

// Video motion estimation (VME, SFID 8) and the check-and-refinement engine (CRE, SFID 13) messages of Gen6 to Gen9
// (docs/Hardware/Intel/ExecutionUnitIsa.Media.md section 3 and docs/Hardware/Intel/ExecutionUnitIsa.Vme.md; checklist items B6 and G15):
//   - the descriptor of every message (Gen6 and Gen7 intra and mixed, the Gen7 QP cost-set index, Gen7.5 to Gen9 IME with its stream
//     modes, SIC and FBR, Gen8/Gen9 IDM), its lengths, the parser and the SEND;
//   - the generated field layout of every message block per generation, read and written in a CPU-side image of the registers, and the
//     EU code that writes one field into a message register;
//   - the start of a message (zeroed registers, the dispatch ID in universal M0 byte 20) and the Gen6/Gen7 response fields of Media 3.6.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuMediaTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuSend.hpp"

namespace hardware::intel_eu {

using media_tables::VmeFbrInput;
using media_tables::VmeIdmInput;
using media_tables::VmeIdmOutput;
using media_tables::VmeImeInput;
using media_tables::VmeImeOutput;
using media_tables::VmeSicInput;
using media_tables::VmeUniInput;
using media_tables::VmeUniOutput;
using media_tables::VmeLocation;

// Intra, Inter and Mixed are the Gen6 and Gen7 message types (bits 14:13 = 2, 1, 3); Ime, Sic, Fbr and Idm the Gen7.5 to Gen9 ones.
enum class VmeOperation : uint8_t { Intra, Inter, Mixed, Ime, Sic, Fbr, Idm };
// IME descriptor bits 16:15.
enum class VmeStreamMode : uint8_t { None, StreamOut, StreamIn, Both };

struct VmeMessage {
  VmeOperation op = VmeOperation::Ime;
  uint8_t binding_table_index = 0;   // bits 7:0, the source VME surface
  VmeStreamMode stream = VmeStreamMode::None;   // IME only
  // IME: the search is "dual reference, dual record" (universal byte 13 bits 2:0 = 7), which lengthens a stream-in input to 6 registers
  // and a stream-out response to 11. Not in the descriptor: the parser reports it only when the lengths show it.
  bool dual_record = false;
  // Gen7 intra and mixed: the QP whose VME-state entry (bits 10:8 = QP bits 5:3) and cost set (bits 12:11 = QP bits 2:1) the descriptor
  // selects, 0 to 51. The parser reports the even QP of the set.
  uint8_t qp = 0;
  constexpr bool operator==(const VmeMessage&) const = default;
};

struct VmeRoute {
  uint8_t sfid = 0;
  uint8_t message_type = 0;          // bits 14:13
};
// Empty outside Gen6 to Gen9, for an operation the generation does not have (Inter on Gen6 and Gen7: the document gives no lengths for
// it), a stream mode or dual record outside IME, or a QP above 51 (or a nonzero QP outside the Gen7 intra and mixed messages).
[[nodiscard]] Optional<VmeRoute> vme_route(Generation g, const VmeMessage& m);
[[nodiscard]] Optional<Descriptor> vme_descriptor(Generation g, const VmeMessage& m);
[[nodiscard]] Optional<VmeMessage> parse_vme_descriptor(Generation g, uint8_t sfid, uint32_t desc);

// --- Message blocks ---------------------------------------------------------------------------------------------------------------------

enum class VmeBlock : uint8_t { UniInput, ImeInput, SicInput, FbrInput, IdmInput, UniOutput, ImeOutput, IdmOutput };

// Registers of the universal input: 3 on Gen7.5, 4 on Gen8 and Gen9 (empty elsewhere: the companion covers Gen7.5 to Gen9).
[[nodiscard]] Optional<uint32_t> vme_universal_registers(Generation g);
// Where a block starts in its message (input blocks after the universal input) or response (0), and how many registers it has in `m`.
// Empty when `m` (on Gen7.5 to Gen9) does not carry the block.
[[nodiscard]] Optional<uint32_t> vme_block_first_register(Generation g, const VmeMessage& m, VmeBlock block);
[[nodiscard]] Optional<uint32_t> vme_block_registers(Generation g, const VmeMessage& m, VmeBlock block);

// A field's position on `g` (Gen7.5, Gen8, Gen9). Empty when the generation has no such field or the index is out of range.
[[nodiscard]] Optional<VmeLocation> vme_field_location(Generation g, VmeBlock block, uint16_t field);
[[nodiscard]] const char* vme_field_name(VmeBlock block, uint16_t field);
uint32_t vme_field_count(VmeBlock block);

// Typed forms.
template <class F> struct VmeBlockOf;
template <> struct VmeBlockOf<VmeUniInput> { static constexpr VmeBlock kBlock = VmeBlock::UniInput; };
template <> struct VmeBlockOf<VmeImeInput> { static constexpr VmeBlock kBlock = VmeBlock::ImeInput; };
template <> struct VmeBlockOf<VmeSicInput> { static constexpr VmeBlock kBlock = VmeBlock::SicInput; };
template <> struct VmeBlockOf<VmeFbrInput> { static constexpr VmeBlock kBlock = VmeBlock::FbrInput; };
template <> struct VmeBlockOf<VmeIdmInput> { static constexpr VmeBlock kBlock = VmeBlock::IdmInput; };
template <> struct VmeBlockOf<VmeUniOutput> { static constexpr VmeBlock kBlock = VmeBlock::UniOutput; };
template <> struct VmeBlockOf<VmeImeOutput> { static constexpr VmeBlock kBlock = VmeBlock::ImeOutput; };
template <> struct VmeBlockOf<VmeIdmOutput> { static constexpr VmeBlock kBlock = VmeBlock::IdmOutput; };

// The image of a block: 32 bytes per register from the block's first register. `element` indexes the signed words of an array field
// (`Mvs`, `InterDistortion`; 16 per register) and must be 0 otherwise. A read returns the field's raw bits (the low 16 for array elements);
// a write fails for a value wider than the field, an image too short for the field or an absent field, and leaves other bits alone.
[[nodiscard]] Optional<uint32_t> vme_read_field(Generation g, VmeBlock block, uint16_t field, ConstByteView image, uint32_t element = 0);
[[nodiscard]] bool vme_write_field(Generation g, VmeBlock block, uint16_t field, ByteView image, uint32_t value, uint32_t element = 0);
template <class F>
[[nodiscard]] Optional<uint32_t> vme_read(Generation g, F field, ConstByteView image, uint32_t element = 0) {
  return vme_read_field(g, VmeBlockOf<F>::kBlock, static_cast<uint16_t>(field), image, element);
}
template <class F>
[[nodiscard]] bool vme_write(Generation g, F field, ByteView image, uint32_t value, uint32_t element = 0) {
  return vme_write_field(g, VmeBlockOf<F>::kBlock, static_cast<uint16_t>(field), image, value, element);
}

// The EU code that writes an immediate (type UD or D) into one field of a block whose first register is `block_base` (a GRF at subregister
// 0), per part: an AND that clears the field's bits of the containing doubleword and, for a nonzero value, an OR that sets them. (No field
// of the companion fills a whole doubleword, so there is no MOV form and no run-time value.) Empty for an absent field, a value wider than
// the field, an array field, or a base that is not a GRF (Gen6's MRFs cannot be read back).
[[nodiscard]] Optional<InstructionSequence> vme_field_code(const DeviceTraits& device, VmeBlock block, uint16_t field, const Operand& block_base,
                                                          const Operand& value, uint32_t element = 0);
template <class F>
[[nodiscard]] Optional<InstructionSequence> vme_code(const DeviceTraits& device, F field, const Operand& block_base, const Operand& value) {
  return vme_field_code(device, VmeBlockOf<F>::kBlock, static_cast<uint16_t>(field), block_base, value);
}

// The start of a message of `registers` registers at `message_base` (a GRF; an MRF on Gen6): every register zeroed, then universal M0
// byte 20 (DW5 bits 7:0) set to the dispatch ID of r0 byte 20, the only field every kernel copies from r0. Up to 5 registers (the
// sequence holds 6 instructions); longer messages zero the rest themselves. Empty outside Gen6 to Gen9.
[[nodiscard]] Optional<InstructionSequence> vme_message_start_code(const DeviceTraits& device, const Operand& message_base, uint32_t registers);

struct VmeSend {
  VmeMessage message;
  Operand payload;                   // the first message register (Gen6: an MRF)
  Operand response;                  // the first response register
  uint8_t exec_size = 8;
};
[[nodiscard]] Optional<Instruction> build_vme_send(const DeviceTraits& device, const VmeSend& send);

// --- Gen6 and Gen7 responses (Media 3.6; the companion's layout starts at Gen7.5) ------------------------------------------------------

struct VmeLegacyResult {
  uint8_t inter_shape = 0;           // wb0 DW0 bits 1:0: 0 16x16, 1 16x8, 2 8x16, 3 8x8
  bool intra = false;                // wb0 DW0 bit 13
  bool many_vectors = false;         // wb0 word 1 bit 4 (Gen6) or bit 5 (Gen7): more than one vector per 8x8 block
  uint32_t inter_distortion = 0;     // wb0 DW2
  uint16_t intra_distortion = 0;     // wb0 bytes 12-13
  uint32_t intra_modes[3] = {};      // wb0 DW4 to DW6
  constexpr bool operator==(const VmeLegacyResult&) const = default;
};
// wb0 of a Gen6 or Gen7 response (at least 32 bytes). Empty on other generations or for a short image.
[[nodiscard]] Optional<VmeLegacyResult> parse_vme_legacy_result(Generation g, ConstByteView wb0);
// A Gen6 motion vector component pair, the unsigned quarter-pixel position inside the reference window, as a vector relative to the
// macroblock: X - 4 x window_left and Y - 4 x window_top, the window's origin in pixels before the macroblock (16 and 12 for the 48x40
// window, giving the kernels' X - 64 and Y - 48).
struct VmeVector {
  int16_t x = 0, y = 0;
  constexpr bool operator==(const VmeVector&) const = default;
};
VmeVector vme_gen6_vector(uint8_t x, uint8_t y, uint8_t window_left = 16, uint8_t window_top = 12);

}  // namespace hardware::intel_eu
