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

// The generations of the Intel EU instruction set and what each one has (docs/Hardware/Intel/ExecutionUnitIsa.md sections 1.1, 1.2 and the
// opcode availability of 11.4). The instruction set has no identification register: the family unit knows the graphics version from the
// PCI device ID and asks here which encoding, register file and features follow from it.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuFieldTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuOpcodeTables.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_eu {

// In order: a later generation compares greater. Gen10 (Cannon Lake) never shipped with a driver and is not a generation here (1.1).
enum class Generation : uint8_t { Gen4, G45, Gen5, Gen6, Gen7, Gen7_5, Gen8, Gen9, Gen11, Gen12, Gen12_5, Xe2, Xe3, Xe3P };
inline constexpr uint32_t kGenerationCount = 14;

constexpr bool operator<(Generation a, Generation b) { return static_cast<uint8_t>(a) < static_cast<uint8_t>(b); }
constexpr bool operator<=(Generation a, Generation b) { return static_cast<uint8_t>(a) <= static_cast<uint8_t>(b); }
constexpr bool operator>(Generation a, Generation b) { return static_cast<uint8_t>(a) > static_cast<uint8_t>(b); }
constexpr bool operator>=(Generation a, Generation b) { return static_cast<uint8_t>(a) >= static_cast<uint8_t>(b); }

// The bit layouts (Encoding companion). Legacy: Gen4 to Gen8, one column each (Gen7.5 uses Gen7's); PreXe: Gen9 and Gen11; Xe: Gen12 and
// Gen12.5; Xe2: Xe2 and Xe3; Xe3P: graphics version 35.
enum class EncodingFamily : uint8_t { Legacy, PreXe, Xe, Xe2, Xe3P };

struct GenerationInfo {
  Generation generation;
  const char* name;
  uint8_t major, minor_first, minor_last;   // the graphics versions major.minor that are this generation (minor in hundredths: 12.55 is 12, 55)
  EncodingFamily family;
  fields::LegacyColumn legacy_column;        // Legacy family only
  OpcodeColumn opcode_column;                // PreXe and later
  uint16_t grf_count;                        // registers per thread (the default; Xe3 and later choose per kernel, see register_count_valid)
  uint16_t grf_bytes;                        // 32 or 64
  bool compaction;
};

const GenerationInfo& generation_info(Generation generation);

// The generation of graphics version major.minor (minor in hundredths, as Intel numbers them: 12.55 is (12, 55), 7.5 is (7, 50), G45 is
// (4, 50)). Empty for a version that has no EU or no encoding in the document (Gen3 and older, Gen10, an unknown future version).
[[nodiscard]] Optional<Generation> generation_from_version(uint32_t major, uint32_t minor);

inline EncodingFamily encoding_family(Generation g) { return generation_info(g).family; }
inline uint32_t grf_bytes(Generation g) { return generation_info(g).grf_bytes; }

// --- Register count (1.1) --------------------------------------------------------------------------------------------------------------

// Before Xe3 every thread has the generation's fixed count. On Xe3 and later the kernel chooses 32, 64, 96, 128, 160, 192 or 256 registers
// (224 is not supported).
[[nodiscard]] bool register_count_valid(Generation g, uint32_t registers);
// The "Registers Per Thread" field of the Xe3 thread state for a valid count: (registers / 32) - 1. Empty before Xe3 or for an invalid count.
[[nodiscard]] Optional<uint32_t> registers_per_thread_field(Generation g, uint32_t registers);
// The highest register number an operand may name: the encoder refuses beyond it (IGA accepts r255 from Gen12 on, but Gen12 to Gen12.5
// hardware has 128; the register count of the kernel is the real limit).
inline uint32_t register_limit(Generation g, uint32_t registers_per_thread) {
  const uint32_t fixed = generation_info(g).grf_count;
  return (g >= Generation::Xe3 && registers_per_thread) ? registers_per_thread : fixed;
}

// --- Features that change the generated code (1.2) --------------------------------------------------------------------------------------

inline bool has_message_registers(Generation g) { return g <= Generation::Gen6; }
inline bool has_math_shared_function(Generation g) { return g <= Generation::Gen5; }
inline bool has_math_instruction(Generation g) { return g >= Generation::Gen6; }
inline bool has_three_source(Generation g) { return g >= Generation::Gen6; }
inline bool has_lrp(Generation g) { return g >= Generation::Gen6 && g <= Generation::Gen9; }
inline bool has_jip_uip(Generation g) { return g >= Generation::Gen6; }
// f0 only before Gen7; f0 and f1 Gen7 to Gen12.5; f0 to f3 on Xe2 and later.
inline uint32_t flag_register_count(Generation g) { return g < Generation::Gen7 ? 1u : (g < Generation::Xe2 ? 2u : 4u); }
inline bool has_bitfield_instructions(Generation g) { return g >= Generation::Gen7; }
inline bool has_split_send_opcodes(Generation g) { return g == Generation::Gen9 || g == Generation::Gen11; }
inline bool has_align16(Generation g) { return g <= Generation::Gen9; }
inline bool has_align1_three_source(Generation g) { return g >= Generation::Gen11; }
// LINE, PLN, DP2, DP3, DP4, DPH, LRP: up to Gen10 per IGA, so none on Gen11 or later. PLN starts with G45.
inline bool has_legacy_dot_products(Generation g) { return g <= Generation::Gen9; }
inline bool has_software_scoreboard(Generation g) { return g >= Generation::Gen12; }
inline bool has_rotate(Generation g) { return g >= Generation::Gen11; }
inline bool has_dp4a(Generation g) { return g >= Generation::Gen12; }
inline bool has_add3_bfn(Generation g) { return g >= Generation::Gen12_5; }
inline bool has_dpas(Generation g) { return g >= Generation::Gen12_5; }
inline bool has_lsc(Generation g) { return g >= Generation::Gen12_5; }
inline bool has_urb_through_lsc(Generation g) { return g >= Generation::Xe2; }
inline bool has_scalar_register(Generation g) { return g >= Generation::Xe3; }
inline bool has_sendg(Generation g) { return g >= Generation::Xe3P; }
// The SBID tokens of the scoreboard: 16 before Xe3, 32 from Xe3.
inline uint32_t sbid_count(Generation g) { return g >= Generation::Xe3 ? 32u : 16u; }
// The accumulator write control bit exists up to Gen12.5 (Xe2 and later imply it in the instructions that need it).
inline bool has_acc_wr_control(Generation g) { return g < Generation::Xe2; }

// --- Per-device properties (1.2, 6.7) ----------------------------------------------------------------------------------------------------

// The platforms that section 16 names. A workaround applies to the platforms of its row (IntelEuWorkarounds); a device whose platform the
// family unit does not set (Unknown) gets only the workarounds that apply to a whole generation. ARL names every Arrow Lake, ARL-U only
// the U parts (the document lists the two separately).
enum class Platform : uint8_t {
  Unknown,
  Cherryview,      // Gen8
  Broxton,         // Gen9
  GeminiLake,      // Gen9
  IceLake,         // Gen11
  ElkhartLake,     // Gen11
  TigerLake,       // Gen12
  RocketLake,      // Gen12
  Dg1,             // Gen12
  AlderLake,       // Gen12
  RaptorLake,      // Gen12
  Dg2,             // Gen12.5
  AtsM,            // Gen12.5
  MeteorLake,      // Gen12.5
  ArrowLakeS,      // Gen12.5
  ArrowLakeH,      // Gen12.5
  ArrowLakeU,      // Gen12.5
  LunarLake,       // Xe2
  Battlemage,      // Xe2
  PantherLake,     // Xe3
  WildcatLake,     // Xe3
  NovaLakeU,       // Xe3
};
inline constexpr uint32_t kPlatformCount = 22;
const char* platform_name(Platform p);
// The generation of a platform; empty for Unknown.
[[nodiscard]] Optional<Generation> platform_generation(Platform p);

// Steppings as (letter - 'A') << 4 | digit: A0 = 0x00, B0 = 0x10. kSteppingProduction is a part past every stepping range of section 16.
inline constexpr uint8_t kSteppingA0 = 0x00, kSteppingB0 = 0x10, kSteppingProduction = 0xFF;

// Whether a part has 64-bit floats, 64-bit integers and a 32x32 integer multiply is a property of the device, not of the generation. A
// family unit fills this from its device table; default_device_traits() gives the generation's common case.
struct DeviceTraits {
  Platform platform = Platform::Unknown;
  uint8_t stepping = kSteppingProduction;
  Generation generation = Generation::Gen9;
  bool float64 = false;              // DF operands (Gen7 and later parts that report it; never Gen11)
  bool int64 = false;                // Q and UQ operands (Gen8 and later, device dependent)
  bool half_float = false;           // HF operands (Gen8 and later)
  bool bfloat16 = false;             // BF operands (Gen12 and later devices with bfloat16)
  bool dword_multiply = true;        // a 32x32 integer multiply gives the low 32 bits in one MUL (Gen8 and later, not Cherryview/Broxton)
  bool restricted_64bit = false;     // Cherryview, Broxton, Gemini Lake: the 64-bit operand restrictions of 6.7
  bool float64_in_math_pipe = false; // Meteor Lake and later: DF is executed by the math pipe and is unordered for the scoreboard (1.2, 11.9)
  bool cherryview_three_source_compaction = false;   // Gen8: Cherryview's three-source compaction keys (Compaction companion)
  uint16_t registers_per_thread = 0; // Xe3 and later: the kernel's chosen register count (0: the generation's default)
};

DeviceTraits default_device_traits(Generation g);
// The traits of a named platform: the generation's defaults with the platform set and the per-device differences the document states
// (Cherryview, Broxton and Gemini Lake: the 64-bit restrictions and no 32x32 multiply; Cherryview's three-source compaction keys; Gen12
// parts without 64-bit float; 64-bit float in the math pipe from Meteor Lake on). Empty for Unknown.
[[nodiscard]] Optional<DeviceTraits> platform_device_traits(Platform p, uint8_t stepping = kSteppingProduction);

// --- Opcodes (Opcodes companion, availability per 11.4) ----------------------------------------------------------------------------------

// The 7-bit opcode of `mnemonic` on `g` (for Xe3P: the SEND/SENDC encoding; SENDG and SENDGC have their own opcodes, see sendg_opcode).
// Empty when the instruction does not exist on that generation.
[[nodiscard]] Optional<uint8_t> opcode_of(Generation g, Mnemonic mnemonic);
// The instruction an opcode is on `g`. Empty for an opcode the generation does not have.
[[nodiscard]] Optional<Mnemonic> mnemonic_of(Generation g, uint8_t opcode);
inline const char* mnemonic_name(Mnemonic m) { return kMnemonicNames[static_cast<uint8_t>(m)]; }

// The format of an instruction (one, two, three sources, branch, send, nop). Defined for every mnemonic; the Gen4 to Gen8-only instructions
// (IFF, DO, MSAVE, ...) are given the format of their modern counterpart or of their operands.
Format format_of(Mnemonic mnemonic);
// Instruction properties of the Gen9-and-later table (kHasJip, kHasUip, kNoDestination, kBranchControl); 0 for legacy-only mnemonics.
uint8_t properties_of(Mnemonic mnemonic);
inline bool is_send(Mnemonic m) {
  return m == Mnemonic::Send || m == Mnemonic::Sendc || m == Mnemonic::Sends || m == Mnemonic::Sendsc || m == Mnemonic::Sendg || m == Mnemonic::Sendgc;
}
inline bool is_branch(Mnemonic m) {
  const Format f = format_of(m);
  return f == Format::BranchOneSource || f == Format::BranchTwoSources;
}

}  // namespace hardware::intel_eu
