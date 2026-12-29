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

// Host tests only: splits a Gen7 render command stream into its commands, from the header rules of
// docs/Hardware/Intel/Gen7IvyBridgeHaswell.Commands.md (written from the document, not from the driver):
//
//  1. A 3D command (DW0 bits 31:29 = 3) is DW0 bits 7:0 + 2 dwords long; it is named by DW0 bits 31:16.
//  2. PIPE_CONTROL is the 3D command 0x7a00 (4 dwords in the form the driver uses).
//  3. An MI command (bits 31:29 = 0) with opcode (bits 28:23) below 0x10 is one dword; others are bits 5:0 + 2 dwords long
//     (bits 7:0 for MI_LOAD_REGISTER_IMM and MI_STORE_DATA_IMM is enough here: only those appear).
//  Anything else stops the split (parse() returns false).
#pragma once
#include <stdint.h>
#include <vector>

namespace drivertest {

struct Gen7Command {
  uint32_t opcode = 0;               // DW0 bits 31:16
  std::vector<uint32_t> dw;          // every dword, DW0 first
};

class FakeIntelGen7CommandStream {
 public:
  bool parse(const uint32_t* words, size_t count) {
    commands.clear();
    size_t i = 0;
    while (i < count) {
      const uint32_t dw0 = words[i];
      const uint32_t type = dw0 >> 29;
      size_t length = 0;
      if (type == 3) {
        length = (dw0 & 0xffu) + 2;
      } else if (type == 0) {
        const uint32_t op = (dw0 >> 23) & 0x3fu;
        length = op < 0x10 ? 1 : (dw0 & 0xffu) + 2;
      } else {
        return false;
      }
      if (i + length > count) return false;
      Gen7Command c;
      c.opcode = dw0 >> 16;
      c.dw.assign(words + i, words + i + length);
      commands.push_back(c);
      i += length;
    }
    return true;
  }
  // The commands with the opcode (DW0 bits 31:16), in order.
  std::vector<const Gen7Command*> all(uint32_t opcode) const {
    std::vector<const Gen7Command*> out;
    for (const auto& c : commands)
      if (c.opcode == opcode) out.push_back(&c);
    return out;
  }
  const Gen7Command* first(uint32_t opcode) const {
    for (const auto& c : commands)
      if (c.opcode == opcode) return &c;
    return nullptr;
  }
  // Index of the first command with the opcode, or -1.
  int index(uint32_t opcode) const {
    for (size_t i = 0; i < commands.size(); ++i)
      if (commands[i].opcode == opcode) return static_cast<int>(i);
    return -1;
  }
  std::vector<uint32_t> opcodes() const {
    std::vector<uint32_t> out;
    for (const auto& c : commands) out.push_back(c.opcode);
    return out;
  }
  std::vector<Gen7Command> commands;
};

// The opcodes (DW0 bits 31:16) the tests look for, from the Commands companion.
namespace gen7op {
inline constexpr uint32_t kPipeControl = 0x7a00, kDepthBuffer = 0x7805, kStencilBuffer = 0x7806, kHierDepthBuffer = 0x7807,
                          kClearParams = 0x7804, kVs = 0x7810, kGs = 0x7811, kClip = 0x7812, kSf = 0x7813, kWm = 0x7814,
                          kHs = 0x781b, kTe = 0x781c, kDs = 0x781d, kStreamout = 0x781e, kSbe = 0x781f, kPs = 0x7820,
                          kConstantPs = 0x7817, kSampleMask = 0x7818, kBindingTablePs = 0x782a, kMultisample = 0x790d,
                          kDepthStencilPointers = 0x7825, kCcPointers = 0x780e, kBlendPointers = 0x7824, kDrawingRectangle = 0x7900,
                          kVertexBuffers = 0x7808, kVertexElements = 0x7809, kPrimitive = 0x7b00;
}  // namespace gen7op

}  // namespace drivertest
