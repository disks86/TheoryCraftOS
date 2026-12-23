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

// Buffer moves of an R600/R700 (docs/Hardware/AMD/R600R700.md sections 10.7 and 10.8): the CP_DMA packet and the kernel's copy on
// the GFX ring (the R6xx path), the asynchronous DMA engine's ring (start, pointers, halt, lockup test), its packets (WRITE, linear
// and tiled COPY, CONSTANT_FILL, INDIRECT_BUFFER on an 8-word boundary, SEMAPHORE, FENCE with TRAP, NOP padding), the ring and IB
// test word of the write-back page, and the checker for DMA streams from user space (only WRITE, COPY, CONSTANT_FILL on R7xx and NOP;
// relocations in order, bounds against the buffer, addresses patched).
//
// The ring bookkeeping and the scheduler are RadeonKmsCore's; AmdR600CpPackets (AmdR600Cp.hpp) routes the scheduler's DMA ring
// requests to dma_emit_ib / dma_emit_fence / dma_emit_semaphore here.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Cp.hpp"

namespace hardware::amd_r600 {

// --- 10.7 CP DMA ------------------------------------------------------------------------------------------------------------------

inline constexpr uint32_t kCpDmaMaxBytes = 0x1FFFFF;   // bits 20:0 of word 4; the kernel splits larger copies
inline constexpr uint32_t kCpDmaPacketWords = 6;

struct AmdR600CpDma {
  uint64_t source = 0;          // address, or a register offset with source_register
  uint64_t destination = 0;
  uint32_t bytes = 0;           // 1 to kCpDmaMaxBytes
  bool sync = false;            // CP_SYNC: wait for completion before the next packet
  bool source_register = false; // SAS
  bool destination_register = false;   // DAS
  bool source_fixed = false;    // SAIC: the source address does not increment
  bool destination_fixed = false;      // DAIC
};
// The six words of one CP_DMA packet into anything with write(uint32_t). False (nothing written) for 0 bytes, more than the maximum,
// or an address above 40 bits.
template <typename Sink>
[[nodiscard]] bool emit_cp_dma(Sink& sink, const AmdR600CpDma& p);

// Ring words of the kernel's copy of `bytes` bytes: WAIT_UNTIL, the packets, WAIT_UNTIL (0 for 0 bytes).
uint32_t cp_dma_copy_words(uint64_t bytes);
// 10.7 "Kernel copy": WAIT_UNTIL = WAIT_3D_IDLE; packets of at most kCpDmaMaxBytes, CP_SYNC on the last; WAIT_UNTIL =
// WAIT_CP_DMA_IDLE. The ring must have cp_dma_copy_words(bytes) words allocated. False (nothing written) for 0 bytes or addresses
// that run past 40 bits.
[[nodiscard]] bool emit_cp_dma_copy(amd_radeon::AmdRadeonRing& ring, uint64_t source, uint64_t destination, uint64_t bytes);

// --- 10.8 the DMA engine --------------------------------------------------------------------------------------------------------

namespace dma {
inline constexpr uint32_t kNop = 0xF0000000u;
inline constexpr uint32_t kAlignWords = 8;
constexpr uint32_t header(uint32_t command, bool tiled, bool signal, uint32_t count) {
  return (command & 0xF) << 28 | (tiled ? 1u << 23 : 0u) | (signal ? 1u << 22 : 0u) | (count & 0xFFFF);
}
constexpr uint32_t command(uint32_t header) { return header >> 28; }
constexpr bool tiled(uint32_t header) { return (header >> 23) & 1; }
constexpr uint32_t count(uint32_t header) { return header & 0xFFFF; }
inline constexpr uint32_t kMaxCopyWordsR6xx = 0xFFFE;
inline constexpr uint32_t kMaxCopyWordsR7xx = 0xFFFF;
inline constexpr uint32_t kMaxFillWords = 0xFFFF;
}  // namespace dma

class AmdR600DmaRing final : public amd_radeon::IAmdRadeonRingHardware {
 public:
  AmdR600DmaRing(AmdR600Mmio& mmio, const AmdR600Writeback& writeback) : mmio_(mmio), writeback_(writeback), ring_(*this) {}
  AmdR600DmaRing(const AmdR600DmaRing&) = delete;
  AmdR600DmaRing& operator=(const AmdR600DmaRing&) = delete;

  // `words`: the ring (a power of two of 4 KiB to 256 KiB: the pointers are byte offsets masked with 0x3FFFC); `gpu` 256-byte aligned.
  [[nodiscard]] AmdR600CpStatus init(ArrayView<uint32_t> words, uint64_t gpu);
  // 10.8 steps 1 to 6. NotReady without init() or without the write-back page (the fence and test words live in it).
  [[nodiscard]] AmdR600CpStatus start();
  // 7.7: clear DMA_RB_ENABLE.
  void halt();
  amd_radeon::AmdRadeonRing& ring() { return ring_; }
  bool started() const { return started_; }
  uint32_t rb_cntl() const { return rb_cntl_; }
  // 15.1: DMA_STATUS_REG not idle and the read pointer still for `timeout_us`.
  bool locked_up(uint64_t timeout_us = kLockupTimeoutUs);

  // --- amd_radeon::IAmdRadeonRingHardware (pointers in words; the registers count bytes)
  uint32_t read_rptr() override;
  void write_wptr(uint32_t wptr) override;

 private:
  AmdR600Mmio& mmio_;
  const AmdR600Writeback& writeback_;
  amd_radeon::AmdRadeonRing ring_;
  uint64_t gpu_ = 0;
  uint32_t rb_cntl_ = 0;
  bool started_ = false;
};

// The kernel's DMA packets (called by AmdR600CpPackets for RingIndex::Dma0).
inline constexpr uint32_t kDmaFenceWords = 5;      // FENCE (4) + TRAP (1)
inline constexpr uint32_t kDmaSemaphoreWords = 3;
// Optional next-rptr WRITE (4 words, with write-back), NOP up to (wptr & 7) == 5, INDIRECT_BUFFER (3 words). `call.words` padded by
// the caller to a multiple of 8 words.
void dma_emit_ib(amd_radeon::AmdRadeonRing& ring, const AmdR600Writeback& writeback, const amd_radeon::IbCall& call);
void dma_emit_fence(amd_radeon::AmdRadeonRing& ring, const AmdR600Writeback& writeback, uint64_t seq);
// False (nothing written) for an address that is not 8-byte aligned.
[[nodiscard]] bool dma_emit_semaphore(amd_radeon::AmdRadeonRing& ring, uint64_t address, bool wait);

// Kernel copies and fills on the DMA ring. Words needed, then the emitter (the ring must have the words allocated). `bytes` must be a
// multiple of 4; false (nothing written) otherwise, for 0 bytes, for CONSTANT_FILL on R6xx, or for addresses past 40 bits.
uint32_t dma_copy_words(const AmdR600Chip& chip, uint64_t bytes);
[[nodiscard]] bool dma_emit_copy(amd_radeon::AmdRadeonRing& ring, const AmdR600Chip& chip, uint64_t source, uint64_t destination,
                                 uint64_t bytes);
uint32_t dma_fill_words(uint64_t bytes);
[[nodiscard]] bool dma_emit_fill(amd_radeon::AmdRadeonRing& ring, const AmdR600Chip& chip, uint64_t destination, uint32_t value,
                                 uint64_t bytes);

// 10.8 step 7 and the IB test: a WRITE of one word to the DMA test word of the write-back page (byte 3588).
class AmdR600DmaScratchTest final : public amd_radeon::IAmdRadeonScratchTest {
 public:
  explicit AmdR600DmaScratchTest(const AmdR600Writeback& writeback) : writeback_(writeback) {}
  uint32_t read_scratch() override;
  void write_scratch(uint32_t value) override;
  uint32_t scratch_write_words() const override { return 4; }
  void emit_scratch_write(amd_radeon::AmdRadeonRing& ring, uint32_t value) override;
  // The WRITE padded with NOP to 8 words (a DMA IB is a multiple of 8 words).
  uint32_t ib_scratch_write(ArrayView<uint32_t> ib, uint32_t value) override;

 private:
  const AmdR600Writeback& writeback_;
};

class AmdR600DmaFenceSource final : public amd_radeon::AmdRadeonFenceRing::ISource {
 public:
  AmdR600DmaFenceSource(AmdR600DmaRing& ring, const AmdR600Writeback& writeback) : ring_(ring), writeback_(writeback) {}
  uint32_t read_fence_slot() override;
  bool locked_up() override { return ring_.locked_up(); }

 private:
  AmdR600DmaRing& ring_;
  const AmdR600Writeback& writeback_;
};

// --- 10.8 the checker of user DMA streams ------------------------------------------------------------------------------------------

// A buffer a relocation resolved to: its GPU address (where the kernel placed it) and its size.
struct AmdR600CsBuffer {
  uint64_t gpu = 0;
  uint64_t bytes = 0;
};

enum class AmdR600DmaCheckStatus : uint8_t {
  Ok,
  Truncated,      // a packet runs past the end of the IB
  BadCommand,     // a command user streams may not contain (INDIRECT_BUFFER, SEMAPHORE, FENCE, TRAP, unknown values)
  NotOnR6xx,      // CONSTANT_FILL on an R6xx chip
  NoRelocation,   // more relocations used than the submission has
  OutOfBounds,    // address + size past the end of the buffer, or past 40 bits after patching
};
const char* dma_check_status_name(AmdR600DmaCheckStatus status);

struct AmdR600DmaCheckResult {
  AmdR600DmaCheckStatus status = AmdR600DmaCheckStatus::Ok;
  uint32_t word = 0;          // the header of the packet that failed
  uint32_t relocations = 0;   // relocations used (all packets, when Ok)
};

// Checks `ib` packet by packet and patches its address words in place with the buffers' GPU addresses. `relocations` in submission
// order (each WRITE, COPY and CONSTANT_FILL takes the next ones: COPY the source first). On failure the IB may be partly patched
// and must not be run.
[[nodiscard]] AmdR600DmaCheckResult check_dma_stream(const AmdR600Chip& chip, ArrayView<uint32_t> ib,
                                                     ArrayView<const AmdR600CsBuffer> relocations);

// --- template body

template <typename Sink>
bool emit_cp_dma(Sink& sink, const AmdR600CpDma& p) {
  if (p.bytes == 0 || p.bytes > kCpDmaMaxBytes || (p.source >> 40) != 0 || (p.destination >> 40) != 0) [[unlikely]] return false;
  sink.write(pm4::type3(pm4::kCpDma, 5));
  sink.write(static_cast<uint32_t>(p.source));
  sink.write((static_cast<uint32_t>(p.source >> 32) & 0xFF) | (p.sync ? 1u << 31 : 0u));
  sink.write(static_cast<uint32_t>(p.destination));
  sink.write(static_cast<uint32_t>(p.destination >> 32) & 0xFF);
  sink.write(p.bytes | (p.source_register ? 1u << 26 : 0u) | (p.destination_register ? 1u << 27 : 0u) |
             (p.source_fixed ? 1u << 28 : 0u) | (p.destination_fixed ? 1u << 29 : 0u));
  return true;
}

}  // namespace hardware::amd_r600
