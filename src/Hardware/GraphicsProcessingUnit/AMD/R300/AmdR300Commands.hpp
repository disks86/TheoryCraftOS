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

// A command buffer under construction (docs/Hardware/AMD/R300.md 10.1): type-0 register writes and type-3 packets appended to an
// allocator-backed word list. A failed append (out of memory, a count the header cannot hold) makes the writer fail for good, so a
// caller builds a whole state block and checks ok() once at the end.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Cp.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_r300 {

// A buffer an address register or packet parameter points at (17.2, 17.5). Native form (`reloc` < 0): `address` is the GPU address
// written into the command word. Kernel command-stream form (`reloc` >= 0): `address` is the offset inside the buffer and `reloc` the
// index of its relocation record; the kernel adds the buffer's address when it checks the stream.
struct BufferRef {
  uint64_t address = 0;
  int32_t reloc = -1;
  bool relocated() const { return reloc >= 0; }
};

// How a stream is emitted. `keep_tiling` (the FLAGS chunk bit, 17.2): the stream carries the tiling bits of pitch and TX_OFFSET
// registers itself and pitch registers take no relocation; only meaningful with relocated buffers.
struct StreamForm {
  bool keep_tiling = false;
};

class AmdR300CommandWriter {
 public:
  explicit AmdR300CommandWriter(List<uint32_t>& words) : words_(words) {}

  // One register.
  void reg(uint32_t offset, uint32_t value) {
    word(packet::type0(offset, 1));
    word(value);
  }
  // Consecutive registers from `offset` (1 to 16384 values, offset below 0x8000).
  void regs(uint32_t offset, ArrayView<const uint32_t> values) {
    if (values.empty() || values.size() > 0x4000 || offset >= 0x8000 || (offset & 3) != 0) [[unlikely]] {
      ok_ = false;
      return;
    }
    word(packet::type0(offset, static_cast<uint32_t>(values.size())));
    for (uint32_t value : values) word(value);
  }
  // A type-3 packet with its parameters (1 to 16384 words).
  void packet3(uint32_t opcode, ArrayView<const uint32_t> params) {
    if (params.empty() || params.size() > 0x4000) [[unlikely]] {
      ok_ = false;
      return;
    }
    word(packet::type3(opcode, static_cast<uint32_t>(params.size())));
    for (uint32_t value : params) word(value);
  }
  // The two-word relocation of 17.2 (a type-3 NOP carrying the record offset in dwords) after a word that holds an address; nothing
  // for a native (unrelocated) buffer.
  void reloc(const BufferRef& buffer) {
    if (!buffer.relocated()) return;
    if (static_cast<uint32_t>(buffer.reloc) > 0x3FFFFFFFu) [[unlikely]] {
      ok_ = false;
      return;
    }
    word(packet::type3(packet::kNop, 1));
    word(static_cast<uint32_t>(buffer.reloc) * 4);
  }
  // An address register: the low 32 bits of the buffer reference, then its relocation. An address above 4 GiB fails the writer.
  void reg_address(uint32_t offset, const BufferRef& buffer, uint32_t low_bits = 0) {
    if (buffer.address > 0xFFFFFFFFull) [[unlikely]] {
      ok_ = false;
      return;
    }
    reg(offset, static_cast<uint32_t>(buffer.address) | low_bits);
    reloc(buffer);
  }
  // Marks the stream as failed (a caller found an argument it cannot encode).
  void fail() { ok_ = false; }
  void word(uint32_t value) {
    if (ok_ && !words_.push_back(value)) [[unlikely]] ok_ = false;
  }

  [[nodiscard]] bool ok() const { return ok_; }
  uint64_t size() const { return words_.count(); }

 private:
  List<uint32_t>& words_;
  bool ok_ = true;
};

}  // namespace hardware::amd_r300
