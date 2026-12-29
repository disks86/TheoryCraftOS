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

// USC instruction groups of a PowerVR Rogue core (docs/Hardware/Imagination/PowerVrRogue.md section 11, "USC instruction groups"; the bit sets and
// variants in PowerVrRogue.UscIsa.md, generated into PvrRogueUscIsa.hpp).
//
//   usc_pack     one part (a header, an instruction of one phase, a source or destination block, the ISS) from its variant and the values of
//                its free fields. Each value is given decoded and stored with its field type's encoding (1..4 as 0..3, 16 as 0, offsets >> 1,
//                multiples of 4 >> 2); the variant's fixed fields are set from the table; a field the variant does not leave free is refused.
//   usc_unpack   reads one field back (tests, and checking code).
//   usc_assemble a program from groups: per group the header variant (main-brief when it can carry the group, else main, bitwise or
//                control), the length in 16-bit units (16 as 0), the decode-assist offset `da`, the phases in reverse order (backend, phase 2
//                move, phase 2 test, phase 2 / pack, phase 1, phase 0 or control), lower sources, upper sources, ISS, destinations, one 0xFF
//                when the group is odd, and the instruction-cache alignment: the last group is padded so the program ends on an 8-byte
//                boundary, and the penultimate one so that the last group starts on one (padding: 0xF0 | (bytes / 2), then bytes - 1 of 0xFF).
//
// Locking: none; plain functions over caller-owned buffers.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueUscIsa.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::pvr_rogue {

enum class UscStatus : uint8_t {
  Ok,
  Invalid,     // a value outside its field or encoding, a field not free in the variant, a group the header cannot describe
  Unusable,    // a variant the document lists inconsistently (fields past its length)
  NoSpace,     // the output buffer is too small
};

// A free field's decoded value. `field` is the index of the field in its bit set (the generated <Set>Field enumerations).
struct UscValue {
  uint8_t field = 0;
  uint32_t value = 0;
};
template <class F>
constexpr UscValue usc_value(F field, uint32_t value) {
  return UscValue{static_cast<uint8_t>(field), value};
}
template <class F, class E>
constexpr UscValue usc_value(F field, E value) {
  return UscValue{static_cast<uint8_t>(field), static_cast<uint32_t>(value)};
}

inline constexpr uint32_t kUscMaxPartBytes = 8;   // the longest variant (itrsmp_ext2)
struct UscPart {
  uint8_t bytes[kUscMaxPartBytes] = {};
  uint8_t length = 0;   // 0: absent (some control variants are 0 bytes long and are present; see UscGroup::phase_present)
  ArrayView<const uint8_t> view() const { return ArrayView<const uint8_t>(bytes, length); }
};

// The stored form of a decoded value for a field (its encoding and width), or false.
[[nodiscard]] bool usc_store_value(const usc_isa::FieldDef& field, uint32_t decoded, uint32_t* stored);

[[nodiscard]] UscStatus usc_pack(usc_isa::BitSet set, uint32_t variant, ArrayView<const UscValue> values, UscPart* out);
template <class V>
[[nodiscard]] UscStatus usc_pack(usc_isa::BitSet set, V variant, ArrayView<const UscValue> values, UscPart* out) {
  return usc_pack(set, static_cast<uint32_t>(variant), values, out);
}
// The decoded value of `field` in `part` (whatever the variant), or false when the part is too short for it or the stored value has no decoded
// form (an odd Offset31 cannot happen; PosInc / PosWrap always decode).
[[nodiscard]] bool usc_unpack(usc_isa::BitSet set, uint32_t field, ArrayView<const uint8_t> part, uint32_t* value);
// The variant table of a bit set (for tests and decoders).
ArrayView<const usc_isa::VariantDef> usc_variants(usc_isa::BitSet set);
ArrayView<const usc_isa::FieldDef> usc_fields(usc_isa::BitSet set);

// ---- Instruction groups ------------------------------------------------------------------------------------------------------------------------
enum class UscGroupKind : uint8_t { Main, Bitwise, Control };
// Phase slots, numbered as the document's op_phase: phase 0 (or the control instruction), 1, 2 (or 2 pack), 2 test, 2 move, backend.
inline constexpr uint32_t kUscPhases = 6;
inline constexpr uint32_t kUscPhaseBackend = 5;

struct UscGroup {
  UscGroupKind kind = UscGroupKind::Main;
  // Header.
  bool olchk = false, w1p = false, w0p = false;
  usc_isa::Cc cc = usc_isa::Cc::kE1Zx;
  bool end = false, atom = false;   // main and bitwise
  uint32_t repeat = 1;              // main and bitwise: 1..4
  uint32_t miscctl = 0;             // control
  usc_isa::Ctrlop ctrlop = usc_isa::Ctrlop::kNop;   // control
  // Parts.
  bool phase_present[kUscPhases] = {};
  UscPart phases[kUscPhases];
  UscPart lower_sources, upper_sources, iss, destinations;
};

inline constexpr uint32_t kUscIcacheAlign = 8;
inline constexpr uint32_t kUscMaxGroupBytes = 32;   // length 1..16 units of 2 bytes

struct UscAssembly {
  uint32_t bytes = 0;    // program length (a multiple of kUscIcacheAlign)
  uint32_t groups = 0;
};
// Assembles `groups` into `out` (the program starts at an 8-byte aligned address). Nothing is reported written on failure.
[[nodiscard]] UscStatus usc_assemble(ArrayView<const UscGroup> groups, ArrayView<uint8_t> out, UscAssembly* result);

}  // namespace hardware::pvr_rogue
