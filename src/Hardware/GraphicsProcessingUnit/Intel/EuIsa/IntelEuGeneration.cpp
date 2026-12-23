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

#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuGeneration.hpp"

namespace hardware::intel_eu {

namespace {

using fields::LegacyColumn;

// Section 1.1. Register counts and widths; compaction exists from G45. Xe3 and Xe3P: 256 registers of 64 bytes (the data-centre Xe3P
// model of IGA allows 512, which Mesa does not support and this unit does not either).
constexpr GenerationInfo kGenerations[kGenerationCount] = {
    {Generation::Gen4, "Gen4", 4, 0, 49, EncodingFamily::Legacy, LegacyColumn::Gen4, OpcodeColumn::Gen9To11, 128, 32, false},
    {Generation::G45, "G45", 4, 50, 99, EncodingFamily::Legacy, LegacyColumn::G45, OpcodeColumn::Gen9To11, 128, 32, true},
    {Generation::Gen5, "Gen5", 5, 0, 99, EncodingFamily::Legacy, LegacyColumn::Gen5, OpcodeColumn::Gen9To11, 128, 32, true},
    {Generation::Gen6, "Gen6", 6, 0, 99, EncodingFamily::Legacy, LegacyColumn::Gen6, OpcodeColumn::Gen9To11, 128, 32, true},
    {Generation::Gen7, "Gen7", 7, 0, 49, EncodingFamily::Legacy, LegacyColumn::Gen7, OpcodeColumn::Gen9To11, 128, 32, true},
    {Generation::Gen7_5, "Gen7.5", 7, 50, 99, EncodingFamily::Legacy, LegacyColumn::Gen7, OpcodeColumn::Gen9To11, 128, 32, true},
    {Generation::Gen8, "Gen8", 8, 0, 99, EncodingFamily::Legacy, LegacyColumn::Gen8, OpcodeColumn::Gen9To11, 128, 32, true},
    {Generation::Gen9, "Gen9", 9, 0, 99, EncodingFamily::PreXe, LegacyColumn::Gen8, OpcodeColumn::Gen9To11, 128, 32, true},
    {Generation::Gen11, "Gen11", 11, 0, 99, EncodingFamily::PreXe, LegacyColumn::Gen8, OpcodeColumn::Gen9To11, 128, 32, true},
    {Generation::Gen12, "Gen12", 12, 0, 49, EncodingFamily::Xe, LegacyColumn::Gen8, OpcodeColumn::Gen12, 128, 32, true},
    {Generation::Gen12_5, "Gen12.5", 12, 50, 99, EncodingFamily::Xe, LegacyColumn::Gen8, OpcodeColumn::Gen12, 128, 32, true},
    {Generation::Xe2, "Xe2", 20, 0, 99, EncodingFamily::Xe2, LegacyColumn::Gen8, OpcodeColumn::Xe2Xe3, 128, 64, true},
    {Generation::Xe3, "Xe3", 30, 0, 99, EncodingFamily::Xe2, LegacyColumn::Gen8, OpcodeColumn::Xe2Xe3, 256, 64, true},
    {Generation::Xe3P, "Xe3P", 35, 0, 99, EncodingFamily::Xe3P, LegacyColumn::Gen8, OpcodeColumn::Xe3P, 256, 64, true},
};

constexpr uint8_t kNoOpcode = 0xFF;

// The legacy generation index of the Opcodes companion's Gen4-to-Gen8 table.
constexpr uint8_t legacy_index(Generation g) { return static_cast<uint8_t>(g); }   // Gen4 .. Gen8 are 0 .. 6 in both enumerations
static_assert(static_cast<uint8_t>(LegacyGeneration::Gen8) == static_cast<uint8_t>(Generation::Gen8));

const OpcodeRow* modern_row(Mnemonic m) {
  for (const OpcodeRow& row : kOpcodeRows)
    if (row.mnemonic == m) return &row;
  return nullptr;
}

// Section 11.4, "Opcode availability per platform" (IGA's opcode tables), applied on top of Mesa's columns: the Gen9-11 column also
// serves Gen9 and Gen11 separately, the Gen12 column Gen12.0 and Gen12.5, the Xe2/Xe3 column both.
bool modern_available(Generation g, Mnemonic m) {
  switch (m) {
    case Mnemonic::Rol:
    case Mnemonic::Ror:
      return g >= Generation::Gen11;                                  // from Gen11 (Mesa lists them for Gen9 as well)
    case Mnemonic::Line:
    case Mnemonic::Pln:
    case Mnemonic::Dp2:
    case Mnemonic::Dp3:
    case Mnemonic::Dp4:
    case Mnemonic::Dph:
    case Mnemonic::Lrp:
      return g <= Generation::Gen9;                                   // up to Gen10: none on Gen11
    case Mnemonic::Add3:
    case Mnemonic::Bfn:
    case Mnemonic::Dpas:
      return g >= Generation::Gen12_5;                                // not in IGA's Gen12.0 table
    case Mnemonic::Madm:
      return g != Generation::Gen12;                                  // Gen8 to Gen11 and Gen12.5 and later, not Gen12.0
    case Mnemonic::Smov:
    case Mnemonic::Wait:
      return g <= Generation::Gen11;                                  // SMOV ends with Gen11, WAIT is replaced by SYNC.bar from Gen12
    case Mnemonic::Brc:
    case Mnemonic::Brd:
      return g < Generation::Xe3;                                     // absent from IGA's Xe3 table on
    default:
      return true;
  }
}

// SAD2 and SADA2: IGA has them on Gen7.5 to Gen10 as 0x50 and 0x51; Mesa's Gen9-and-later table omits them.
constexpr uint8_t kSad2Opcode = 0x50, kSada2Opcode = 0x51;

}  // namespace

const GenerationInfo& generation_info(Generation generation) {
  const uint8_t index = static_cast<uint8_t>(generation);
  return kGenerations[index < kGenerationCount ? index : kGenerationCount - 1];
}

Optional<Generation> generation_from_version(uint32_t major, uint32_t minor) {
  if (minor > 99) [[unlikely]] return {};
  for (const GenerationInfo& info : kGenerations)
    if (info.major == major && minor >= info.minor_first && minor <= info.minor_last) return info.generation;
  return {};
}

bool register_count_valid(Generation g, uint32_t registers) {
  if (g < Generation::Xe3) return registers == generation_info(g).grf_count;
  // 32 to 256 in steps of 32, except 224 (1.1).
  return registers >= 32 && registers <= 256 && registers % 32 == 0 && registers != 224;
}

Optional<uint32_t> registers_per_thread_field(Generation g, uint32_t registers) {
  if (g < Generation::Xe3 || !register_count_valid(g, registers)) [[unlikely]] return {};
  return registers / 32 - 1;
}

DeviceTraits default_device_traits(Generation g) {
  DeviceTraits t;
  t.generation = g;
  // 64-bit float: Gen7 to Gen9 and devices that report it; not Gen11. The common Gen12 parts (Tiger Lake, Alder Lake) lack it, Gen12.5
  // data-centre parts and Meteor Lake have it (executed by the math pipe on Meteor Lake and later).
  t.float64 = (g >= Generation::Gen7 && g <= Generation::Gen9) || g >= Generation::Gen12_5;
  t.float64_in_math_pipe = g >= Generation::Gen12_5;
  t.int64 = g >= Generation::Gen8 && g != Generation::Gen12;
  t.half_float = g >= Generation::Gen8;
  t.bfloat16 = g >= Generation::Gen12_5;
  t.dword_multiply = g >= Generation::Gen8;
  t.restricted_64bit = false;
  t.cherryview_three_source_compaction = false;
  t.registers_per_thread = generation_info(g).grf_count;
  return t;
}

namespace {

struct PlatformRow {
  Platform platform;
  const char* name;
  Generation generation;
};

constexpr PlatformRow kPlatforms[kPlatformCount] = {
    {Platform::Unknown, "unknown", Generation::Gen9},
    {Platform::Cherryview, "CHV", Generation::Gen8},
    {Platform::Broxton, "BXT", Generation::Gen9},
    {Platform::GeminiLake, "GLK", Generation::Gen9},
    {Platform::IceLake, "ICL", Generation::Gen11},
    {Platform::ElkhartLake, "EHL", Generation::Gen11},
    {Platform::TigerLake, "TGL", Generation::Gen12},
    {Platform::RocketLake, "RKL", Generation::Gen12},
    {Platform::Dg1, "DG1", Generation::Gen12},
    {Platform::AlderLake, "ADL", Generation::Gen12},
    {Platform::RaptorLake, "RPL", Generation::Gen12},
    {Platform::Dg2, "DG2", Generation::Gen12_5},
    {Platform::AtsM, "ATS-M", Generation::Gen12_5},
    {Platform::MeteorLake, "MTL", Generation::Gen12_5},
    {Platform::ArrowLakeS, "ARL-S", Generation::Gen12_5},
    {Platform::ArrowLakeH, "ARL-H", Generation::Gen12_5},
    {Platform::ArrowLakeU, "ARL-U", Generation::Gen12_5},
    {Platform::LunarLake, "LNL", Generation::Xe2},
    {Platform::Battlemage, "BMG", Generation::Xe2},
    {Platform::PantherLake, "PTL", Generation::Xe3},
    {Platform::WildcatLake, "WCL", Generation::Xe3},
    {Platform::NovaLakeU, "NVL-U", Generation::Xe3},
};

const PlatformRow& platform_row(Platform p) {
  const uint32_t i = static_cast<uint8_t>(p);
  return kPlatforms[i < kPlatformCount ? i : 0];
}

}  // namespace

const char* platform_name(Platform p) { return platform_row(p).name; }

Optional<Generation> platform_generation(Platform p) {
  if (p == Platform::Unknown || static_cast<uint8_t>(p) >= kPlatformCount) [[unlikely]] return {};
  return platform_row(p).generation;
}

Optional<DeviceTraits> platform_device_traits(Platform p, uint8_t stepping) {
  const Optional<Generation> g = platform_generation(p);
  if (!g.has_value()) [[unlikely]] return {};
  DeviceTraits t = default_device_traits(g.value());
  t.platform = p;
  t.stepping = stepping;
  switch (p) {
    case Platform::Cherryview:
      t.restricted_64bit = true;
      t.dword_multiply = false;
      t.cherryview_three_source_compaction = true;
      break;
    case Platform::Broxton:
    case Platform::GeminiLake:
      t.restricted_64bit = true;
      t.dword_multiply = false;
      break;
    case Platform::Dg2:
    case Platform::AtsM:
      // 64-bit float runs in the math pipe from Meteor Lake on (1.2); before it, in the long pipe.
      t.float64_in_math_pipe = false;
      break;
    default:
      break;
  }
  return t;
}

Optional<uint8_t> opcode_of(Generation g, Mnemonic mnemonic) {
  if (g <= Generation::Gen8) {
    const uint8_t index = legacy_index(g);
    for (const LegacyOpcodeRow& row : kLegacyOpcodeRows)
      if (row.mnemonic == mnemonic && index >= static_cast<uint8_t>(row.first) && index <= static_cast<uint8_t>(row.last)) return row.opcode;
    return {};
  }
  if (g == Generation::Gen9 && (mnemonic == Mnemonic::Sad2 || mnemonic == Mnemonic::Sada2))
    return mnemonic == Mnemonic::Sad2 ? kSad2Opcode : kSada2Opcode;
  const OpcodeRow* row = modern_row(mnemonic);
  if (!row || !modern_available(g, mnemonic)) return {};
  int16_t op = row->opcode[static_cast<uint8_t>(generation_info(g).opcode_column)];
  // Xe3P: SENDG and SENDGC exist only in the 64-bit descriptor column; every other row is the same in both columns.
  if (op < 0 && g >= Generation::Xe3P) op = row->opcode[static_cast<uint8_t>(OpcodeColumn::Xe3P64)];
  if (op < 0) return {};
  return static_cast<uint8_t>(op);
}

Optional<Mnemonic> mnemonic_of(Generation g, uint8_t opcode) {
  if (opcode > 0x7F || opcode == kNoOpcode) [[unlikely]] return {};
  if (g <= Generation::Gen8) {
    const uint8_t index = legacy_index(g);
    for (const LegacyOpcodeRow& row : kLegacyOpcodeRows)
      if (row.opcode == opcode && index >= static_cast<uint8_t>(row.first) && index <= static_cast<uint8_t>(row.last)) return row.mnemonic;
    return {};
  }
  if (g == Generation::Gen9 && (opcode == kSad2Opcode || opcode == kSada2Opcode)) return opcode == kSad2Opcode ? Mnemonic::Sad2 : Mnemonic::Sada2;
  const uint8_t column = static_cast<uint8_t>(generation_info(g).opcode_column);
  for (const OpcodeRow& row : kOpcodeRows)
    if (row.opcode[column] == opcode && modern_available(g, row.mnemonic)) return row.mnemonic;
  // Xe3P: SENDG and SENDGC share their opcodes with nothing in the SEND/SENDC column; the 64-bit column has them.
  if (g >= Generation::Xe3P)
    for (const OpcodeRow& row : kOpcodeRows)
      if (row.opcode[static_cast<uint8_t>(OpcodeColumn::Xe3P64)] == opcode && row.opcode[column] < 0) return row.mnemonic;
  return {};
}

Format format_of(Mnemonic mnemonic) {
  if (const OpcodeRow* row = modern_row(mnemonic)) return row->format;
  switch (mnemonic) {
    case Mnemonic::Dim:
    case Mnemonic::F32to16:
    case Mnemonic::F16to32:
      return Format::OneSource;
    case Mnemonic::Sad2:
    case Mnemonic::Sada2:
    case Mnemonic::Pop:
      return Format::TwoSources;
    case Mnemonic::Iff:
      return Format::BranchTwoSources;
    case Mnemonic::Nenop:
      return Format::Nop;
    default:
      // DO, CASE, FORK, MSAVE, MRSET, PUSH: Gen4 to Gen6 flow instructions whose operands are implicit (zero in the Opcodes companion).
      return Format::BranchOneSource;
  }
}

uint8_t properties_of(Mnemonic mnemonic) {
  const OpcodeRow* row = modern_row(mnemonic);
  return row ? row->properties : 0;
}

}  // namespace hardware::intel_eu
