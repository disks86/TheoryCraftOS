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

// Lookups over the generated Bifrost message rows (MaliIsaTablesBifrostMessages.cpp).
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBifrostMessages.hpp"

namespace hardware::mali_isa::bifrost {

const MessageRow* find_row(StringView mnemonic, table::Unit unit) {
  for (const MessageRow& row : kMessageRows) {
    if (row.unit == unit && mnemonic == StringView(row.mnemonic)) return &row;
  }
  return nullptr;
}

const MessageRow* row_of(const Codec& codec, uint16_t index) {
  if (codec.tables().isa != Isa::Bifrost || index >= codec.instruction_count()) [[unlikely]] return nullptr;
  const table::Instruction& ins = codec.instruction(index);
  if (const MessageRow* row = find_row(codec.tables().name(ins.name), ins.unit)) return row;
  // The rows named by encoding (the NOPs, NOP.i32 in the tables): the instruction whose fixed bits are that word.
  for (const MessageRow& row : kMessageRows) {
    if (row.encoding != 0 && row.unit == ins.unit && ins.match == row.encoding) return &row;
  }
  if (ins.alias_of == table::kNone || ins.alias_of >= codec.instruction_count()) return nullptr;
  const table::Instruction& base = codec.instruction(ins.alias_of);
  return find_row(codec.tables().name(base.name), base.unit);
}

uint8_t staging_registers(const MessageRow& row, uint8_t sr_count, uint8_t format_registers) {
  if (row.staging == StagingUse::None) return 0;
  if (row.staging_count == kCountFromSrCount) return sr_count;
  if (row.staging_count == kCountFromFormat) return format_registers;
  return row.staging_count;
}

}  // namespace hardware::mali_isa::bifrost
