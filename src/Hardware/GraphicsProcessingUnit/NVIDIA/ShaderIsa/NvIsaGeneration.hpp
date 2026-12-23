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

// Which NVIDIA shader instruction set a chip runs, and the limits that come with it (docs/Hardware/Nvidia/ShaderIsa.md sections 1.1, 1.2, 5.1,
// 5.2). Everything else in the unit is chosen through a Generation: the encoder, the framing of scheduling information, the register files,
// the guard-predicate field, the per-SM resources that bound occupancy.
//
// The shader model is NVIDIA's compute capability times ten (SM 7.5 is 75). The chipset id is the one read from PMC_BOOT_0 (bits 28:20 on
// the chips that have them; the family units read it, this unit only maps it).
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::nv_isa {

// NAK's grouping of shader models (1.1): Tesla is everything before Fermi (NAK does not support it).
enum class Family : uint8_t { Tesla, Fermi, KeplerA, KeplerB, Maxwell, Pascal, Volta, Turing, Ampere, Ada, Hopper, BlackwellA, BlackwellB };

// The instruction encoding. Sm20 is also Kepler A (SM 3.0): the Fermi encodings with Kepler scheduling words.
enum class Encoder : uint8_t { Nv50, Sm20, Sm32, Sm50, Sm70 };

// Where scheduling information lives (6.3-6.5).
enum class Framing : uint8_t {
  None,          // NV50, Fermi: hardware interlocks, nothing encoded
  KeplerSm30,    // one 64-bit scheduling word (base 0x2000000000000007) before every 7 instructions, byte i at bit 8i+4
  KeplerSm32,    // the same with base 0x0800000000000000, byte i at bit 8i+2
  Maxwell,       // one 64-bit control word before every 3 instructions, 21-bit field i at bit 21i
  Volta,         // control fields inside every 128-bit instruction
};

// The Gallium codegen emitter Mesa uses for the chip (none: the Gallium driver does not accept it).
enum class CodegenEmitter : uint8_t { None, Nv50, Nvc0, Gk110, Gm107, Gv100 };

struct Generation {
  uint16_t chipset = 0;
  uint8_t sm = 0;                         // compute capability x 10
  Family family = Family::Tesla;
  Encoder encoder = Encoder::Nv50;
  Framing framing = Framing::None;
  CodegenEmitter codegen = CodegenEmitter::None;
  bool nak = false;                       // NAK (the NVK compiler) supports it: SM 2.0 and later
  uint8_t instruction_bytes = 8;          // 16 from Volta; NV50 also has 4-byte short forms
  uint8_t group_instructions = 0;         // instructions per scheduling group: 7 (Kepler), 3 (Maxwell, Pascal), 0 otherwise
  uint8_t group_bytes = 0;                // bytes of a group with its scheduling word: 64 (Kepler), 32 (Maxwell, Pascal), 0 otherwise
  bool uniform_datapath = false;          // uniform registers and the uniform ALU forms exist (SM 7.3 and later, as NAK enables them)
  bool ampere_memory_order = false;       // loads, stores and atomics use the combined SM 8.0 memory-order field (6.5)
  bool wide_uniform_registers = false;    // 8-bit uniform register fields, URZ = 255, the SM 10.0 opcode changes (6.5)
  bool control_yield_reuse = false;       // the yield and reuse control bits exist (Maxwell to SM 10.x; zero on SM 12.x)
};

// The generation of a chipset (1.1 and the pre-Fermi mapping after it). False for an id no row of the table covers (0xb0-0xbf, below 0x50,
// 0x51-0x7f, above 0x1ff).
[[nodiscard]] bool generation_for_chipset(uint32_t chipset, Generation* out);
// The family of a shader model (NAK's grouping); false for a model no group covers (SM 1.4-1.9, 3.x above 3.9, 11.x ...).
[[nodiscard]] bool family_for_sm(uint32_t sm, Family* out);
const char* family_name(Family family);

// --- 5.1 register files ---------------------------------------------------------------------------------------------------------------------

inline constexpr uint8_t kNoRegister = 0xFF;   // in RegisterFiles: the file or register does not exist

struct RegisterFiles {
  uint16_t gprs = 0;                 // usable 32-bit GPRs: 127 (NV50), 63 (SM 2.x, 3.0), 255 (SM 3.2-6.x), 253 (SM 7.0 and later)
  uint8_t zero_register = kNoRegister;   // RZ: 63 or 255; NV50 has none (its 127 is the discard destination, below)
  uint8_t discard_register = kNoRegister;   // NV50: 127 as a destination discards the result
  uint8_t predicates = 0;            // P0-P6 (PT = 7 is the always-true register); 0 on NV50
  uint8_t true_predicate = kNoRegister;
  uint8_t condition_codes = 0;       // NV50 $c0-$c3
  uint8_t address_registers = 0;     // NV50 $a1-$a4 (encoded as number + 1, 0 = no index)
  bool carry = false;                // one carry flag (CC), SM 2.x to 6.x
  uint8_t uniform_gprs = 0;          // UR0-UR62 below SM 10.0, UR0-UR79 from SM 10.0 (SM 7.3 and later)
  uint8_t uniform_zero = kNoRegister;   // URZ: 63 below SM 10.0, 255 from
  uint8_t uniform_predicates = 0;    // UP0-UP6, UPT = 7
  uint8_t barriers = 0;              // convergence barriers B0-B15 from SM 7.0
  uint8_t reserved_gprs = 0;         // GPRs the hardware takes from every thread (2 from Volta: the per-thread program counter)
};

RegisterFiles register_files(const Generation& generation);

// The register count given to the hardware (SET_PIPELINE_REGISTER_COUNT, the QMD): the GPRs the program uses plus the reserved ones, at
// least 4. False when `used` is more than the generation's usable GPRs.
[[nodiscard]] bool hardware_register_count(const Generation& generation, uint32_t used, uint32_t* out);

// The first-register alignment NAK gives a value of `registers` consecutive registers: 1, 2, or 4 for 3 and 4 (the next power of two). 0 for
// a count that is not 1-4.
uint32_t register_alignment(uint32_t registers);

// --- 1.2 per-SM resources ------------------------------------------------------------------------------------------------------------------

struct SmResources {
  uint16_t max_warps = 0;
  uint16_t max_workgroups = 0;
  uint8_t sms_per_tpc = 1;
  uint32_t register_file = 0;                  // 32-bit registers per SM (0: no source gives it, NV50)
  uint32_t max_workgroup_shared_kib = 0;       // 48 on GK210; 0 where the document gives no per-workgroup limit
  ArrayView<const uint16_t> shared_configurations;   // KiB per SM that the QMD or 3D class may select
};

// The resources of a generation. `sm` may differ from generation.sm to ask for SM 3.7 (GK210, which Mesa does not distinguish from 3.5); a
// model the table has no row for gives all zero and false.
[[nodiscard]] bool sm_resources(const Generation& generation, uint32_t sm, SmResources* out);
// Warps per SM as NAK computes occupancy: min(round_down_4((register_file / 32) / round_up_8(registers)), max_warps). `registers` is the
// hardware register count (hardware_register_count). 0 when the register file is unknown or registers is 0.
uint32_t occupancy_warps(const SmResources& resources, uint32_t registers);

// --- 5.2 guard predicate ---------------------------------------------------------------------------------------------------------------------

struct GuardField {
  uint8_t predicate_bit = 0;   // lowest of the 3 predicate-number bits (7 = PT, always)
  uint8_t invert_bit = 0;
};
// False for NV50, which predicates on condition codes (nv50_guard below).
[[nodiscard]] bool guard_field(const Generation& generation, GuardField* out);

// NV50 long-form condition-code guard: register $cN at bit 44 (2 bits), condition at 43:39 (0xf "always" on $c0 is 0x0780 in word 1), and the
// flags write enable at bit 38 with the register at bit 36 (2 bits).
inline constexpr uint8_t kNv50GuardRegisterBit = 44, kNv50GuardConditionBit = 39, kNv50FlagsWriteBit = 38, kNv50FlagsRegisterBit = 36;

// NV50 condition codes (6.1), 5 bits.
enum class Nv50Condition : uint8_t {
  Fl = 0, Lt = 1, Eq = 2, Le = 3, Gt = 4, Ne = 5, Ge = 6, Ltu = 9, Equ = 0xa, Leu = 0xb, Gtu = 0xc, Neu = 0xd, Geu = 0xe, Tr = 0xf,
  O = 0x10, C = 0x11, A = 0x12, S = 0x13, Ns = 0x1c, Na = 0x1d, Nc = 0x1e, No = 0x1f,
};
// The same condition in codegen's NVC0 flow-control field (6.2): NV50 values except the flag tests. False for a value with no NVC0 form.
[[nodiscard]] bool nvc0_condition(Nv50Condition condition, uint8_t* out);

}  // namespace hardware::nv_isa
