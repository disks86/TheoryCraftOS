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

// Lookups over the generated Midgard tables (MaliIsaTablesMidgard.cpp). The tables are short (at most 142 rows), so a scan is enough.
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaMidgardTables.hpp"

namespace hardware::mali_isa::midgard {

namespace {

template <typename Row, uint64_t N>
const Row* by_opcode(const Row (&rows)[N], uint8_t opcode) {
  for (const Row& row : rows) {
    if (row.opcode == opcode) return &row;
  }
  return nullptr;
}

// By the description's name, which is unique (the assembler spellings are not: iadd and ishladd are both ADD, signed and unsigned forms share one).
template <typename Row, uint64_t N>
const Row* by_name(const Row (&rows)[N], StringView name) {
  if (name.empty()) [[unlikely]] return nullptr;
  for (const Row& row : rows) {
    if (name == StringView(row.name)) return &row;
  }
  return nullptr;
}

}  // namespace

const AluOpcode* find_alu(uint8_t opcode) { return by_opcode(kAluOpcodes, opcode); }
const AluOpcode* find_alu(StringView name) { return by_name(kAluOpcodes, name); }
const LoadStoreOpcode* find_load_store(uint8_t opcode) { return by_opcode(kLoadStoreOpcodes, opcode); }
const LoadStoreOpcode* find_load_store(StringView name) { return by_name(kLoadStoreOpcodes, name); }
const TextureOpcode* find_texture(uint8_t opcode) { return opcode > 15 ? nullptr : by_opcode(kTextureOpcodes, opcode); }
const TextureOpcode* find_texture(StringView name) { return by_name(kTextureOpcodes, name); }

}  // namespace hardware::mali_isa::midgard
