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

// The packet encoder of the copy engines (docs/Hardware/AMD/SouthernSeaIslands.md sections 9.3, 9.4, 10.5, 10.8, 10.9, 13.4):
//   - GFX6 DMA packets of 10.8: NOP, WRITE, COPY (word and byte aligned), INDIRECT_BUFFER with its 8-word end rule, FENCE, TRAP,
//     SEMAPHORE, SRBM_WRITE, CONSTANT_FILL and the page-table generate packet of 9.3;
//   - GFX7 SDMA packets of 10.9 with the fields of the SdmaPackets companion (AmdSiSdmaPackets.hpp, generated): NOP, COPY linear, WRITE
//     linear, INDIRECT_BUFFER, FENCE, TRAP, SEMAPHORE, POLL_REG_MEM, COND_EXEC, CONSTANT_FILL, GENERATE_PTE_PDE, TIMESTAMP, SRBM_WRITE;
//   - the compound sequences: copies and fills split at the packet limits, the fence with its trap and HDP flush (10.8, 10.9), the HDP
//     flush (10.5), the page-table updates of 9.3 (written, copied or generated entries, split at the limits) and the TLB flush of 9.4 in
//     its DMA form.
//
// The writer works like AmdSiPm4Writer: whole packets go into the caller's buffer of words; a packet that does not fit or whose arguments the
// engine cannot encode (an unaligned or too wide address, a count beyond its field, a register beyond the 16-bit index) is not written and
// makes the writer fail; once failed it writes nothing more. Word 0 of the buffer is taken to sit at an 8-word boundary of the ring or IB:
// AmdSiDmaRing::submit() places it so, and an IB starts on a 32-byte boundary (10.8), so the INDIRECT_BUFFER rule can be met from the
// buffer position alone.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiChip.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_si {

// 10.8: the NOP words. GFX7's is 0 (10.9).
inline constexpr uint32_t kDmaNopGfx6 = 0xF0000000u;
inline constexpr uint32_t kDmaNopGfx7 = 0;
// Submissions and IBs are padded to this many words (9.3 for IBs; the unit pads ring submissions the same way, see the status file).
inline constexpr uint32_t kDmaAlignWords = 8;

// Per-packet limits (10.8, 10.9, 9.3).
inline constexpr uint32_t kDmaGfx6WriteMaxWords = 0xFFFFE;     // 9.3: WRITE of entries
inline constexpr uint64_t kDmaGfx6CopyMaxBytes = 0xFFFF8;      // amdgpu's limit: inside the 20-bit count of both COPY forms
inline constexpr uint64_t kDmaGfx6FillMaxBytes = 0xFFFF8;      // amdgpu's fill limit (10.8)
inline constexpr uint32_t kDmaGfx6PteMaxEntries = 0xFFFFE / 2;  // 9.3: 2 data words per entry, at most 0xFFFFE
inline constexpr uint32_t kSdmaWriteMaxWords = 0x3FFFFF;       // the 22-bit count of WRITE_UNTILED
inline constexpr uint64_t kSdmaCopyMaxBytes = 0x1FFFF8;        // 9.3
inline constexpr uint64_t kSdmaFillMaxBytes = 0x1FFFF8;        // the copy limit (10.9 gives none for fills; see the status file)
inline constexpr uint32_t kSdmaPteMaxEntries = 0x7FFFF;        // 9.3
inline constexpr uint32_t kDmaIbMaxWords = 0xFFFFF;            // GFX6 bits 31:12 of word 2, GFX7 the 20-bit ib_size

// POLL_REG_MEM function (10.9: as WAIT_REG_MEM).
enum class DmaPollFunction : uint8_t { Always = 0, Less = 1, LessEqual = 2, Equal = 3, NotEqual = 4, GreaterEqual = 5, Greater = 6 };
// TIMESTAMP sub-opcodes (10.9).
enum class SdmaTimestamp : uint8_t { SetLocal = 0, GetLocal = 1, GetGlobal = 2 };

struct SdmaPollRegMem {
  DmaPollFunction function = DmaPollFunction::Always;
  bool memory = false;            // bit 15 of the extra bits: poll memory (`address`) instead of a register
  bool write_wait_write = false;  // operation 1 (10.5): the register form with a second register (word 2); register polls only
  uint64_t address = 0;           // word 1: a register byte offset (below 0x40000), or a 4-aligned memory address
  uint32_t second_register = 0;   // word 2 of a write-wait-write (byte offset; 10.5 puts GPU_HDP_FLUSH_REQ here); 0 otherwise
  uint32_t reference = 0;
  uint32_t mask = 0xFFFFFFFFu;
  uint32_t retry_count = 0xFFF;   // 12 bits
  uint32_t interval = 10;         // 16 bits
};

class AmdSiDmaWriter {
 public:
  AmdSiDmaWriter(Generation generation, ArrayView<uint32_t> buffer);

  Generation generation() const { return generation_; }
  [[nodiscard]] bool ok() const { return ok_; }
  uint32_t position() const { return position_; }
  uint32_t remaining() const { return static_cast<uint32_t>(buffer_.size()) - position_; }
  ArrayView<const uint32_t> written() const { return ArrayView<const uint32_t>(buffer_.data(), position_); }
  void reset();
  // Marks the writer failed: the encoders built on it (AmdSiDmaSubwindow) call it when they refuse a packet's arguments.
  void refuse() { ok_ = false; }
  // The largest address a packet of the generation carries: 40 bits on GFX6 (address high & 0xFF), 48 on GFX7 (as the CP packets).
  uint64_t address_limit() const;

  // --- raw and padding ---
  void raw(ArrayView<const uint32_t> words);
  void nop();
  // NOPs up to a multiple of `alignment` words (a power of two). 9.3: an IB of DMA packets is padded to 8.
  void pad(uint32_t alignment = kDmaAlignWords);

  // --- single packets ---
  // WRITE of `data` (1 word at least) to the 4-aligned `destination`. Fails beyond one packet's count (use write_words for more).
  void write(uint64_t destination, ArrayView<const uint32_t> data);
  // One COPY packet of `bytes` (1 to the packet limit). GFX6 picks the word-aligned form when both addresses and the size are multiples of
  // 4, else the byte-aligned form (b = 1).
  void copy_packet(uint64_t destination, uint64_t source, uint32_t bytes);
  // One CONSTANT_FILL of `bytes` (a multiple of 4, 4-aligned destination).
  void fill_packet(uint64_t destination, uint32_t value, uint32_t bytes);
  // 10.8 / 10.9: INDIRECT_BUFFER of `words` (1 to 0xFFFFF) at the 32-byte aligned `address` for `vmid` (0 to 15). Pads with NOPs first so
  // the packet ends on an 8-word boundary (GFX6: until position & 7 == 5; GFX7: == 4).
  void indirect_buffer(uint64_t address, uint32_t words, uint32_t vmid);
  // FENCE writing `sequence` to the 4-aligned `address`.
  void fence(uint64_t address, uint32_t sequence);
  void trap();
  // SEMAPHORE signal or wait at `address` (GFX6 4-aligned; GFX7 8-aligned, with `write_one` (O) and `mailbox` (M)).
  void semaphore(uint64_t address, bool signal, bool write_one = false, bool mailbox = false);
  // SRBM_WRITE of `value` to the register at byte offset `offset` (below 0x40000), all four bytes enabled.
  void srbm_write(uint32_t offset, uint32_t value);
  // GFX7 only.
  void poll_reg_mem(const SdmaPollRegMem& poll);
  // GFX7 COND_EXEC (10.9: SDMA 2.0 form, 4 words): `count` (1 to 0x3FFF) following words depend on the word at the 4-aligned `address`.
  // 10.9 warns that the polarity is not stated; the unit emits it only for callers that know it.
  void cond_exec(uint64_t address, uint32_t count);
  // GFX7 TIMESTAMP: SetLocal writes `value` as the local counter; GetLocal / GetGlobal store the counter at the 8-aligned `address`.
  void timestamp(SdmaTimestamp kind, uint64_t address_or_value);
  // 9.3: `count` page-table entries at the 8-aligned `destination`, entry i = (value + i * increment) | flags, one packet (count 1 to the
  // generation's limit).
  void generate_ptes_packet(uint64_t destination, uint32_t count, uint64_t value, uint64_t increment, uint64_t flags);

  // --- sequences ---
  // Copies `bytes` (0 writes nothing) as packets of at most the limit; 64-bit address arithmetic checked against the address limit.
  void copy(uint64_t destination, uint64_t source, uint64_t bytes);
  // Fills `bytes` (a multiple of 4) with `value`.
  void fill(uint64_t destination, uint32_t value, uint64_t bytes);
  // Writes `data` as WRITE packets of at most the limit.
  void write_words(uint64_t destination, ArrayView<const uint32_t> data);
  // 10.5 for this engine: GFX6 SRBM_WRITE of 1 to HDP_MEM_COHERENCY_FLUSH_CNTL; GFX7 POLL_REG_MEM write-wait-write on GPU_HDP_FLUSH_DONE /
  // _REQ with the engine's bit (hdp_flush_sdma_bit). `engine` 0 or 1.
  void hdp_flush(uint32_t engine);
  // The fence of 10.8 / 10.9: FENCE, TRAP when `interrupt`, then the HDP flush (radeon's order).
  void fence_sequence(uint32_t engine, uint64_t address, uint32_t sequence, bool interrupt);
  // 9.3: page-table entries for `count` consecutive pages: entry i = (address + i * 4096) | flags (with `flags` holding the flag and
  // fragment bits of 9.2), written with generate packets split at the limit.
  void generate_ptes(uint64_t destination, uint64_t count, uint64_t address, uint64_t flags);
  // 9.3: the 64-bit entries of `entries` written as data (each entry two words, low first), split at the limit.
  void write_ptes(uint64_t destination, ArrayView<const uint64_t> entries);
  // 9.3: `count` entries copied from another table.
  void copy_ptes(uint64_t destination, uint64_t source, uint64_t count);
  // 9.4 on the DMA ring: SRBM_WRITE of the context's page-table base (`directory` >> 12), on GFX7 with `program_sh_mem` the SH_MEM_* reset of
  // the VMID through SRBM_GFX_CNTL, the HDP flush, SRBM_WRITE of VM_INVALIDATE_REQUEST = 1 << vmid, and on GFX7 the POLL_REG_MEM delay on
  // VM_INVALIDATE_REQUEST. GFX6 has no poll packet in the document (see the status file): its sequence ends at the invalidate write.
  void vm_flush(uint32_t engine, uint32_t vmid, uint64_t directory, bool program_sh_mem = true);

  // How many packets copy() / fill() / generate_ptes() emit for a size (for sizing buffers).
  static uint32_t copy_packets(Generation generation, uint64_t bytes);
  static uint32_t fill_packets(Generation generation, uint64_t bytes);
  static uint32_t pte_packets(Generation generation, uint64_t count);

 private:
  [[nodiscard]] bool room(uint64_t words);
  void fail() { ok_ = false; }
  void put(uint32_t word) { buffer_[position_++] = word; }
  [[nodiscard]] bool address_ok(uint64_t address, uint64_t alignment, uint64_t span = 1) const;
  bool gfx6() const { return generation_ == Generation::Gfx6; }

  Generation generation_;
  ArrayView<uint32_t> buffer_;
  uint32_t position_ = 0;
  bool ok_ = true;
};

}  // namespace hardware::amd_si
