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

// The SDMA packets the kernel writes (docs/Hardware/AMD/AmdgpuCore.md 10.8 and 10.10) for every SDMA version of
// AmdgpuCore.Packets.md (2.4, 3.0, 4.x, 5.x, 6.x/7.0, 7.1): NOP and padding, INDIRECT with the 8-word alignment rule, FENCE (32 and 64
// bits), TRAP, POLL_REGMEM on memory and registers, the HDP flush, SRBM_WRITE, the VM invalidation packet, linear WRITE, CONSTANT_FILL,
// linear COPY and the global timestamp. The field positions come from the generated SdmaLayout of the version, so one encoder serves
// every version; a packet that uses a field the version does not have is refused.
//
// Like AmdCorePm4Writer, the writer works on a linear IB or on a power-of-two ring with wrap-around, checks every argument and the room
// left, and fails for good on the first error. Not synchronized.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePacketTables.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_core {

enum class SdmaVersion : uint8_t { k2_4, k3_0, k4, k5, k6, k7_1 };
// The packet table of an SDMA IP version: 2.4, 3.x, 4.x, 5.x, 6.x and 7.0 (one table), 7.1. Absent for others.
[[nodiscard]] Optional<SdmaVersion> sdma_version(IpVersion sdma);
const packet::SdmaLayout& sdma_layout(SdmaVersion version);

// POLL_REGMEM compare functions (the same encoding as PM4's WAIT_REG_MEM).
enum class SdmaPollFunction : uint8_t { kAlways = 0, kLess = 1, kLessEqual = 2, kEqual = 3, kNotEqual = 4, kGreaterEqual = 5, kGreater = 6 };

inline constexpr uint32_t kSdmaRingAlignWords = 16;      // 10.1: SDMA rings are padded to 16 words
inline constexpr uint32_t kSdmaIndirectWords = 6;
inline constexpr uint32_t kSdmaFenceMtypeUc = 3;
inline constexpr uint32_t kSdmaHdpFlushRetry = 0xFFF, kSdmaHdpFlushInterval = 10;
inline constexpr uint32_t kSdmaFencePollInterval = 4;
inline constexpr uint32_t kSdmaNoMmEngine = 0x1F;

class AmdCoreSdmaWriter {
 public:
  AmdCoreSdmaWriter(ArrayView<uint32_t> buffer, SdmaVersion version);
  AmdCoreSdmaWriter(ArrayView<uint32_t> ring, uint32_t start, uint32_t room, SdmaVersion version);

  bool ok() const { return ok_; }
  // Marks the writer failed (a caller that found its own request invalid); nothing more is written.
  void refuse() { ok_ = false; }
  uint32_t written() const { return count_; }
  uint32_t room() const { return room_ - count_; }
  uint32_t position() const { return wrap(start_ + count_); }
  SdmaVersion version() const { return version_; }

  // One NOP packet that takes `words` words (its count field holds the words that follow it); nothing for 0.
  void nop(uint32_t words);
  // 10.8 IB: the NOPs that make a following INDIRECT end on an 8-word boundary, then the INDIRECT (address 32-byte aligned).
  void indirect(uint64_t address, uint32_t size_words, uint32_t vmid, uint64_t csa_address = 0, bool privileged = false);
  // FENCE of a 32-bit value (MTYPE UC where the version has the field); `address` 4-byte aligned.
  void fence32(uint64_t address, uint32_t value);
  // 10.8 fence: the low half, for 64 bits a second FENCE at address + 4 with the high half, then TRAP when interrupting.
  void fence(uint64_t address, uint64_t sequence, bool wide, bool interrupt);
  void trap(uint32_t context = 0);
  void poll_memory(uint64_t address, uint32_t reference, uint32_t mask, SdmaPollFunction function, uint32_t interval, uint32_t retry);
  void poll_register(uint32_t reg, uint32_t reference, uint32_t mask, SdmaPollFunction function, uint32_t interval, uint32_t retry);
  // 10.8 HDP flush: POLL_REGMEM with HDP_FLUSH on the NBIO done/request registers (dword indices), reference = mask = the engine's bit.
  void hdp_flush(uint32_t done_reg, uint32_t request_reg, uint32_t engine_bit);
  // 10.8 pipeline sync: wait until the fence slot equals `sequence`.
  void pipeline_sync(uint64_t fence_address, uint32_t sequence) {
    poll_memory(fence_address, sequence, 0xFFFFFFFFu, SdmaPollFunction::kEqual, kSdmaFencePollInterval, kSdmaHdpFlushRetry);
  }
  // SRBM_WRITE with byte enable 0xF.
  void register_write(uint32_t reg, uint32_t value);
  // 10.8 VM flush: the invalidation packet (SDMA 5 and later) for `vmid` through GFXHUB engine `engine` with the hub's REQ value.
  void vm_invalidation(uint32_t engine, uint32_t request, uint32_t vmid);
  // Linear WRITE of `values` to `address` (4-byte aligned).
  void write_linear(uint64_t address, ArrayView<const uint32_t> values);
  // CONSTANT_FILL of `bytes` (a multiple of 4) with `value` at `address` (4-byte aligned).
  void fill(uint64_t address, uint32_t value, uint64_t bytes);
  // Linear COPY of `bytes`.
  void copy(uint64_t source, uint64_t destination, uint64_t bytes, bool tmz = false);
  // TIMESTAMP_GET_GLOBAL to `address` (8-byte aligned).
  void timestamp(uint64_t address);

  // The value of a count field for `n` units: SDMA 2.4 and 3.0 count units, later versions units - 1.
  uint64_t count_value(uint64_t n) const;

 private:
  uint32_t wrap(uint32_t index) const { return index & mask_; }
  bool reserve(uint32_t words);
  void fail() { ok_ = false; }
  // Writes a packet of `dwords` words, zeroed, then lets set() place fields into it.
  bool begin(uint32_t dwords);
  void set(const packet::SdmaField& field, uint32_t value);
  void header(uint8_t opcode, uint8_t sub_opcode);
  void address(const packet::SdmaField& low, uint64_t value);   // low half at the field's dword, high half in the next

  ArrayView<uint32_t> buffer_;
  const packet::SdmaLayout* layout_;
  uint32_t mask_ = 0xFFFFFFFFu;
  uint32_t start_ = 0, room_ = 0, count_ = 0;
  uint32_t packet_ = 0, packet_words_ = 0;   // the packet being formed: its first word and length
  SdmaVersion version_;
  bool ok_ = true;
};

}  // namespace hardware::amd_core
