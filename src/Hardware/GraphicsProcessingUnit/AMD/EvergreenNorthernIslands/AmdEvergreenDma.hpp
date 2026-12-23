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

// The asynchronous DMA engines of docs/Hardware/AMD/EvergreenNorthernIslands.md 10.8 (DMA0 at 0xD000, the Cayman/Aruba DMA1 at
// 0xD800): the packet builders (WRITE, COPY, CONSTANT_FILL, INDIRECT_BUFFER, SEMAPHORE, FENCE, TRAP, SRBM_WRITE, SRBM_READ, the
// PTE_PDE generator, NOP), the fence and VM flush sequences, IB padding, VM page-table update IBs from RadeonKmsCore's
// AmdRadeonVmUpdate, the resume and stop register sequences, the ring's pointer registers and the ring test through the write-back
// page.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenPm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonSubmit.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonVm.hpp"

namespace hardware::amd_evergreen {
namespace dma {

inline constexpr uint32_t kEngineStride = 0x800;
inline constexpr uint32_t kCmdWrite = 0x2, kCmdCopy = 0x3, kCmdIndirectBuffer = 0x4, kCmdSemaphore = 0x5, kCmdFence = 0x6,
                          kCmdTrap = 0x7, kCmdSrbmWrite = 0x9, kCmdConstantFill = 0xD, kCmdNop = 0xF;
inline constexpr uint32_t kMaxCount = 0xFFFFF;          // the 20-bit count field
inline constexpr uint32_t kMaxBufferCopyWords = 0xFFFFF, kMaxVmCopyWords = 0xFFFFE;
inline constexpr uint32_t kMaxPtePdeEntries = 0x7FFFF;  // two dwords per entry within the 20-bit count (status file)
inline constexpr uint32_t kRingAlignWords = 8;
inline constexpr uint64_t kAddressMask40 = pm4::kMcAddressMask40;

// Evergreen `cmd << 28 | sub_cmd << 20 | n`. The Cayman form `cmd << 28 | t << 23 | s << 22 | n` is the same word with t and s as bits
// 3 and 2 of the sub-command, and the Cayman IB form puts the VMID in bits 23:20, which is the sub-command field again.
constexpr uint32_t header(uint32_t cmd, uint32_t sub, uint32_t n) { return ((cmd & 0xF) << 28) | ((sub & 0xFF) << 20) | (n & kMaxCount); }
inline constexpr uint32_t kNop = header(kCmdNop, 0, 0);
inline constexpr uint32_t kSemaphoreSignalBit = 1u << 2;   // `s` (header bit 22) in the sub-command
inline constexpr uint32_t kSrbmReadHeader = (9u << 28) | (1u << 27);
inline constexpr uint32_t kSrbmPollHeader = (9u << 28) | (1u << 27) | (1u << 26);
inline constexpr uint32_t kPtePdeHeaderBits = (2u << 28) | (1u << 26) | (1u << 21);

// Register block of engine 0 or 1.
constexpr uint32_t engine_register(uint32_t engine, uint32_t reg) { return reg + engine * kEngineStride; }

// --- Packet lengths.
inline constexpr uint32_t kCopyPacketWords = 5, kFillPacketWords = 4, kIbPacketWords = 3, kSemaphoreWords = 3, kSrbmWriteWords = 3,
                          kSrbmReadWords = 4, kFenceWords = 4 + 1 + kSrbmWriteWords, kPtePdePacketWords = 9,
                          kVmFlushWords = 3 * kSrbmWriteWords + kSrbmReadWords;
constexpr uint64_t chunks(uint64_t total, uint64_t per) { return (total + per - 1) / per; }
constexpr uint64_t copy_words(uint64_t bytes, uint32_t max_words = kMaxBufferCopyWords) {
  return chunks(bytes / 4, max_words) * kCopyPacketWords;
}
constexpr uint64_t fill_words(uint64_t bytes) { return chunks(bytes / 4, kMaxCount) * kFillPacketWords; }
constexpr uint32_t write_words(uint32_t data_words) { return 3 + data_words; }
// Words of the ring part of an IB call when the write pointer is at `wptr`: the optional next-rptr WRITE, the NOPs that bring the
// write pointer to 5 modulo 8, and the 3-dword packet.
constexpr uint32_t ib_call_words(uint32_t wptr, bool next_rptr) {
  const uint32_t start = wptr + (next_rptr ? write_words(1) : 0);
  return (next_rptr ? write_words(1) : 0) + ((5u - (start & 7)) & 7) + kIbPacketWords;
}

// --- Builders (Sink: `void write(uint32_t)`). Each refuses (writes nothing, false) what breaks a rule of 10.8.

// WRITE of `data` (1 .. 0xFFFFF dwords) to `dst` (4-byte aligned).
template <class Sink>
[[nodiscard]] bool emit_write(Sink& sink, uint64_t dst, ArrayView<const uint32_t> data) {
  if (data.empty() || data.size() > kMaxCount || (dst & 3) != 0 || dst > kAddressMask40 || data.size() * 4 > kAddressMask40 + 1 - dst)
      [[unlikely]] return false;
  sink.write(header(kCmdWrite, 0, static_cast<uint32_t>(data.size())));
  sink.write(static_cast<uint32_t>(dst) & ~3u);
  sink.write(static_cast<uint32_t>(dst >> 32) & 0xFF);
  for (const uint32_t word : data) sink.write(word);
  return true;
}

// Linear dword COPY of `bytes` (a multiple of 4, at most 4 GiB) in packets of at most `max_words` dwords.
template <class Sink>
[[nodiscard]] bool emit_copy(Sink& sink, uint64_t dst, uint64_t src, uint64_t bytes, uint32_t max_words = kMaxBufferCopyWords) {
  if (bytes == 0 || (bytes & 3) != 0 || bytes > 0xFFFFFFFFull || ((dst | src) & 3) != 0 || max_words == 0 || max_words > kMaxCount)
      [[unlikely]] return false;
  if (dst > kAddressMask40 || src > kAddressMask40 || bytes > kAddressMask40 + 1 - dst || bytes > kAddressMask40 + 1 - src) [[unlikely]]
    return false;
  uint64_t left = bytes / 4;
  while (left != 0) {
    const uint32_t n = left > max_words ? max_words : static_cast<uint32_t>(left);
    sink.write(header(kCmdCopy, 0, n));
    sink.write(static_cast<uint32_t>(dst) & ~3u);
    sink.write(static_cast<uint32_t>(src) & ~3u);
    sink.write(static_cast<uint32_t>(dst >> 32) & 0xFF);
    sink.write(static_cast<uint32_t>(src >> 32) & 0xFF);
    left -= n;
    dst += uint64_t{n} * 4;
    src += uint64_t{n} * 4;
  }
  return true;
}

// CONSTANT_FILL of `bytes` (a multiple of 4) at `dst` with `value`.
template <class Sink>
[[nodiscard]] bool emit_constant_fill(Sink& sink, uint64_t dst, uint32_t value, uint64_t bytes) {
  if (bytes == 0 || (bytes & 3) != 0 || bytes > 0xFFFFFFFFull || (dst & 3) != 0 || dst > kAddressMask40 ||
      bytes > kAddressMask40 + 1 - dst) [[unlikely]]
    return false;
  uint64_t left = bytes / 4;
  while (left != 0) {
    const uint32_t n = left > kMaxCount ? kMaxCount : static_cast<uint32_t>(left);
    sink.write(header(kCmdConstantFill, 0, n));
    sink.write(static_cast<uint32_t>(dst) & ~3u);
    sink.write(value);
    sink.write((static_cast<uint32_t>(dst >> 32) & 0xFF) << 16);
    left -= n;
    dst += uint64_t{n} * 4;
  }
  return true;
}

// The INDIRECT_BUFFER packet: a 32-byte aligned IB of 1 .. 0xFFFFF dwords; the VMID only on the Cayman path.
template <class Sink>
[[nodiscard]] bool emit_ib_packet(Sink& sink, bool cayman, uint64_t address, uint32_t words, uint32_t vmid) {
  if ((address & 0x1F) != 0 || address > kAddressMask40 || words == 0 || words > kMaxCount || vmid > 15 || (!cayman && vmid != 0))
      [[unlikely]] return false;
  sink.write(header(kCmdIndirectBuffer, cayman ? vmid : 0, 0));
  sink.write(static_cast<uint32_t>(address) & ~0x1Fu);
  sink.write((words << 12) | (static_cast<uint32_t>(address >> 32) & 0xFF));
  return true;
}

// SEMAPHORE: signal (`wait` false) or wait on the 8-byte semaphore at `address`.
template <class Sink>
[[nodiscard]] bool emit_semaphore(Sink& sink, uint64_t address, bool wait) {
  if ((address & 7) != 0 || address > kAddressMask40) [[unlikely]] return false;
  sink.write(header(kCmdSemaphore, wait ? 0 : kSemaphoreSignalBit, 0));
  sink.write(static_cast<uint32_t>(address) & ~3u);
  sink.write(static_cast<uint32_t>(address >> 32) & 0xFF);
  return true;
}

template <class Sink>
void emit_trap(Sink& sink) {
  sink.write(header(kCmdTrap, 0, 0));
}

// SRBM_WRITE of a register below 0x40000 (all byte lanes).
template <class Sink>
[[nodiscard]] bool emit_srbm_write(Sink& sink, uint32_t reg, uint32_t value) {
  if ((reg & 3) != 0 || reg >= 0x40000) [[unlikely]] return false;
  sink.write(header(kCmdSrbmWrite, 0, 0));
  sink.write((0xFu << 16) | (reg >> 2));
  sink.write(value);
  return true;
}

// SRBM_READ (the form the VM flush uses to wait for its writes): register, mask, value.
template <class Sink>
[[nodiscard]] bool emit_srbm_read(Sink& sink, uint32_t reg, uint32_t mask, uint32_t value) {
  if ((reg & 3) != 0 || reg >= 0x40000) [[unlikely]] return false;
  sink.write(kSrbmReadHeader);
  sink.write((0xFFu << 20) | (reg >> 2));
  sink.write(mask);
  sink.write(value);
  return true;
}

// The fence: FENCE (address, high, sequence), TRAP, then the HDP flush by SRBM_WRITE.
template <class Sink>
[[nodiscard]] bool emit_fence(Sink& sink, uint64_t address, uint32_t seq) {
  if ((address & 3) != 0 || address > kAddressMask40) [[unlikely]] return false;
  sink.write(header(kCmdFence, 0, 0));
  sink.write(static_cast<uint32_t>(address) & ~3u);
  sink.write(static_cast<uint32_t>(address >> 32) & 0xFF);
  sink.write(seq);
  emit_trap(sink);
  (void)emit_srbm_write(sink, reg::eg::kHdpMemCoherencyFlushCntl, 1);
  return true;
}

// The VM flush of VMID `vmid` (0 .. 7) to the page directory at `directory_address` (4 KiB aligned).
template <class Sink>
[[nodiscard]] bool emit_vm_flush(Sink& sink, uint32_t vmid, uint64_t directory_address) {
  if (vmid >= 8 || (directory_address & 0xFFF) != 0 || directory_address > kAddressMask40) [[unlikely]] return false;
  (void)emit_srbm_write(sink, reg::eg::kVmContext0PageTableBaseAddr + 4 * vmid, static_cast<uint32_t>(directory_address >> 12));
  (void)emit_srbm_write(sink, reg::eg::kHdpMemCoherencyFlushCntl, 1);
  (void)emit_srbm_write(sink, reg::ni::kVmInvalidateRequest, 1u << vmid);
  (void)emit_srbm_read(sink, reg::ni::kVmInvalidateRequest, 0, 0);
  return true;
}

// The PTE_PDE generator: `count` 8-byte entries from `pe`, entry i = `address` + i * `increment`, with `flags` as the flags mask.
template <class Sink>
[[nodiscard]] bool emit_pte_pde(Sink& sink, uint64_t pe, uint64_t address, uint32_t count, uint64_t increment, uint64_t flags) {
  if (count == 0 || (pe & 7) != 0 || pe > kAddressMask40 || uint64_t{count} * 8 > kAddressMask40 + 1 - pe) [[unlikely]] return false;
  uint32_t left = count;
  while (left != 0) {
    const uint32_t n = left > kMaxPtePdeEntries ? kMaxPtePdeEntries : left;
    sink.write(kPtePdeHeaderBits | (n * 2));
    sink.write(static_cast<uint32_t>(pe));
    sink.write(static_cast<uint32_t>(pe >> 32) & 0xFF);
    sink.write(static_cast<uint32_t>(flags));
    sink.write(0);
    sink.write(static_cast<uint32_t>(address));
    sink.write(static_cast<uint32_t>(address >> 32));
    sink.write(static_cast<uint32_t>(increment));
    sink.write(0);
    left -= n;
    pe += uint64_t{n} * 8;
    address += uint64_t{n} * increment;
  }
  return true;
}

// Pads an IB with NOPs to a multiple of 8 dwords. False if the IB has no room for the padding.
[[nodiscard]] bool pad_ib(AmdEvergreenWordWriter& ib);

}  // namespace dma

// What a DMA engine's resume programs. `ring_bytes`: a power of two from 4 KiB to 256 KiB (the pointer registers hold byte offsets
// masked with 0x3FFFC); `ring_address` 256-byte aligned.
struct DmaRingSetup {
  uint32_t engine = 0;              // 0, or 1 on the Cayman path
  uint64_t ring_address = 0;
  uint32_t ring_bytes = kDmaRingBytes;
  uint64_t writeback_address = 0;   // MC address of the write-back page (the read-pointer slot is written whether write-back is on or not)
  bool writeback = true;
};
// 10.8 resume of one engine. False, nothing written, for a bad configuration (engine 1 before Cayman, a bad size or alignment).
[[nodiscard]] bool dma_resume(AmdEvergreenHardware& hw, const DmaRingSetup& setup);
// 10.8 stop: RB_ENABLE cleared on engine 0 and, on the Cayman path, engine 1.
void dma_stop(AmdEvergreenHardware& hw);
// Clears RB_ENABLE of one engine (the soft reset of 15.2 stops only the engines in its mask).
void dma_stop_engine(AmdEvergreenHardware& hw, uint32_t engine);
// DMA_RB_CNTL's size field for a ring of `ring_bytes`.
uint32_t dma_ring_control(uint32_t ring_bytes);

// 9.4 / 10.8: an IB that applies `update` (CopyFromGart: COPY of the GART entries at most 0xFFFFE dwords a packet; Write: WRITE of
// the finished entries; Set: the PTE_PDE generator), padded to a multiple of 8 dwords. Returns the dwords written, 0 when the IB is too
// small or an operation is refused (the IB is then not to be submitted).
[[nodiscard]] uint32_t dma_vm_update_ib(ArrayView<uint32_t> ib, const amd_radeon::AmdRadeonVmUpdate& update);
// The dwords dma_vm_update_ib needs for `update` (padding included).
uint64_t dma_vm_update_words(const amd_radeon::AmdRadeonVmUpdate& update);

// RadeonKmsCore's ring hardware for a DMA engine: the read pointer from the write-back page (byte offset / 4) when write-back is on, else
// DMA_RB_RPTR; the write pointer into DMA_RB_WPTR as a byte offset. No HDP flush of its own (the fence carries it).
class AmdEvergreenDmaRing final : public amd_radeon::IAmdRadeonRingHardware {
 public:
  // `writeback`: the CPU view of the write-back page, empty when write-back is off.
  AmdEvergreenDmaRing(driver::IRegisterSpace& mmio, uint32_t engine, ArrayView<uint32_t> writeback)
      : mmio_(mmio), engine_(engine), writeback_(writeback) {}
  uint32_t read_rptr() override;
  void write_wptr(uint32_t wptr) override;
  // RadeonKmsCore ring parameters of the DMA rings (7.2 step 11, R600R700.md 10.8).
  static constexpr uint32_t kNopWord = dma::kNop;
  static constexpr uint32_t kAlignWords = dma::kRingAlignWords;

 private:
  driver::IRegisterSpace& mmio_;
  uint32_t engine_;
  ArrayView<uint32_t> writeback_;
};

// The ring and IB tests of a DMA engine through its write-back test slot (3588 for DMA0, 3592 for DMA1): the "scratch" is that dword.
class AmdEvergreenDmaScratch final : public amd_radeon::IAmdRadeonScratchTest {
 public:
  AmdEvergreenDmaScratch(ArrayView<uint32_t> writeback, uint64_t writeback_address, uint32_t engine)
      : writeback_(writeback), slot_(engine == 0 ? wb::kDmaRingTest : wb::kDma1RingTest), address_(writeback_address + slot_) {}
  uint32_t read_scratch() override { return wb::load(writeback_, slot_); }
  void write_scratch(uint32_t value) override { wb::store(writeback_, slot_, value); }
  uint32_t scratch_write_words() const override { return dma::write_words(1); }
  void emit_scratch_write(amd_radeon::AmdRadeonRing& ring, uint32_t value) override;
  uint32_t ib_scratch_write(ArrayView<uint32_t> ib, uint32_t value) override;

 private:
  ArrayView<uint32_t> writeback_;
  uint32_t slot_;
  uint64_t address_;
};

}  // namespace hardware::amd_evergreen
