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

// The PM4 packet builders of docs/Hardware/AMD/EvergreenNorthernIslands.md 10.2, 10.5, 10.6 and 11.13 (the R600 header forms of
// R600R700.md 10.1 and 10.6): type-0 writes, SET_CONFIG_REG, CP_DMA copy / clear / GDS load, SET_APPEND_CNT, the indirect-buffer call
// of both paths, the fences of both paths, MEM_SEMAPHORE and the Cayman VM flush.
//
// Every builder writes into a `Sink` with `void write(uint32_t)`: RadeonKmsCore's AmdRadeonRing (inside an allocation) or the bounded
// AmdEvergreenWordWriter for an IB. Each has a `*_words` function giving its exact length, so a caller reserves the right amount. A
// builder whose arguments break a rule of the document writes nothing and returns false.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRegisters.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_evergreen {

// A bounded word writer over an IB (or any word buffer). Writing past the end is refused and remembered.
class AmdEvergreenWordWriter {
 public:
  explicit AmdEvergreenWordWriter(ArrayView<uint32_t> out) : out_(out) {}
  void write(uint32_t word) {
    if (used_ >= out_.size()) [[unlikely]] {
      overflow_ = true;
      return;
    }
    out_[used_++] = word;
  }
  uint32_t used() const { return static_cast<uint32_t>(used_); }
  uint64_t room() const { return out_.size() - used_; }
  bool overflowed() const { return overflow_; }

 private:
  ArrayView<uint32_t> out_;
  uint64_t used_ = 0;
  bool overflow_ = false;
};

namespace pm4 {

inline constexpr bool kBigEndianHostOrder = __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__;
inline constexpr uint32_t kSetBase = 0x11, kWaitRegMem = 0x3C;
inline constexpr uint64_t kMcAddressMask40 = (uint64_t{1} << 40) - 1;

// R600R700.md 10.1: a type-0 write of `count` consecutive registers from `reg` (byte offset below 0x40000).
constexpr uint32_t type0(uint32_t reg, uint32_t count) { return (((count - 1) & 0x3FFF) << 16) | ((reg >> 2) & 0xFFFF); }

// --- Event types and fields (R600R700.StateRegisters.md section 1; the Evergreen companion encodes CACHE_FLUSH_AND_INV_EVENT_TS as a
// bit range, see the status file).
inline constexpr uint32_t kEventCacheFlushAndInvTs = 0x14, kEventCacheFlushAndInv = 0x16;
constexpr uint32_t event_type(uint32_t type, uint32_t index) { return (type & 0x3F) | ((index & 0xF) << 8); }
inline constexpr uint32_t kEopDataSel32 = 1u << 29;   // DATA_SEL(1): a 32-bit value
inline constexpr uint32_t kEopIntSelAfterWrite = 2u << 24;   // INT_SEL(2): interrupt once the write landed
// SURFACE_SYNC CP_COHER_CNTL bits.
inline constexpr uint32_t kCoherFullCache = 1u << 20, kCoherTcAction = 1u << 23, kCoherVcAction = 1u << 24,
                          kCoherShAction = 1u << 27, kCoherEngineMe = 1u << 31;
// MEM_SEMAPHORE (R600R700.md 10.2): select in bits 31:29 of the high dword, wait-on-signal bit 12.
inline constexpr uint32_t kSemaphoreSignal = 6u << 29, kSemaphoreWait = 7u << 29, kSemaphoreWaitOnSignal = 1u << 12;
// WAIT_UNTIL fields (StateRegisters companion).
inline constexpr uint32_t kWait3dIdle = 1u << 15, kWait3dIdleClean = 1u << 17;
// CP_INT_STATUS.RB_INT_STAT.
inline constexpr uint32_t kRbIntStat = 1u << 31;
// MEM_WRITE high dword: 32-bit data.
inline constexpr uint32_t kMemWrite32Bit = 1u << 18;

// --- SET_CONFIG_REG of one register (range 0x8000 - 0xABFF).
inline constexpr uint32_t kSetConfigRegWords = 3;
template <class Sink>
[[nodiscard]] bool emit_set_config_reg(Sink& sink, uint32_t reg, uint32_t value) {
  if (reg < 0x8000 || reg >= 0xAC00 || (reg & 3) != 0) [[unlikely]] return false;
  sink.write(type3(kSetConfigReg, 2));
  sink.write((reg - 0x8000) >> 2);
  sink.write(value);
  return true;
}

// --- PFP_SYNC_ME (count field 0: one body dword, 0).
inline constexpr uint32_t kPfpSyncMeWords = 2;
template <class Sink>
void emit_pfp_sync_me(Sink& sink) {
  sink.write(type3(kPfpSyncMe, 1));
  sink.write(0);
}

// --- CP_DMA (10.2). Fields of the second and fifth body dwords.
namespace cp_dma {
inline constexpr uint32_t kCpSync = 1u << 31;
inline constexpr uint32_t kSrcSelAddress = 0u << 29, kSrcSelGds = 1u << 29, kSrcSelData = 2u << 29;
inline constexpr uint32_t kEnginePfp = 1u << 27;
inline constexpr uint32_t kDstSelAddress = 0u << 20, kDstSelGds = 1u << 20;
inline constexpr uint32_t kByteCountMask = 0x1FFFFF;
inline constexpr uint32_t kDisWc = 1u << 21, kSas = 1u << 26, kDas = 1u << 27, kSaic = 1u << 28, kDaic = 1u << 29;
inline constexpr uint32_t kSrcSwapShift = 22, kDstSwapShift = 24;   // the kernel's positions (10.2; open on hardware)
// The largest chunk Mesa moves with one packet.
inline constexpr uint32_t kMaxChunkBytes = (1u << 21) - 8;
inline constexpr uint32_t kPacketWords = 6;
inline constexpr uint32_t kMaxGdsCounters = 12;
}  // namespace cp_dma

// Packets a copy or clear of `bytes` needs (0 for 0 bytes).
constexpr uint32_t cp_dma_chunks(uint64_t bytes) {
  return static_cast<uint32_t>((bytes + cp_dma::kMaxChunkBytes - 1) / cp_dma::kMaxChunkBytes);
}
// Words of a copy or clear of `bytes`, the PFP_SYNC_ME included.
constexpr uint64_t cp_dma_words(uint64_t bytes) { return uint64_t{cp_dma_chunks(bytes)} * cp_dma::kPacketWords + kPfpSyncMeWords; }

// 10.2 item 1: a buffer copy in chunks, CP_SYNC on the last one, then PFP_SYNC_ME. False (nothing written) for 0 bytes, for an address
// range beyond 40 bits, or for more than 4 GiB.
template <class Sink>
[[nodiscard]] bool emit_cp_dma_copy(Sink& sink, uint64_t dst, uint64_t src, uint64_t bytes) {
  if (bytes == 0 || bytes > 0xFFFFFFFFull) [[unlikely]] return false;
  if (src > kMcAddressMask40 || dst > kMcAddressMask40 || bytes > kMcAddressMask40 + 1 - src || bytes > kMcAddressMask40 + 1 - dst)
      [[unlikely]] return false;
  uint64_t left = bytes;
  while (left != 0) {
    const uint32_t chunk = left > cp_dma::kMaxChunkBytes ? cp_dma::kMaxChunkBytes : static_cast<uint32_t>(left);
    left -= chunk;
    const uint32_t sync = left == 0 ? cp_dma::kCpSync : 0;
    sink.write(type3(kCpDma, 5));
    sink.write(static_cast<uint32_t>(src));
    sink.write(sync | cp_dma::kSrcSelAddress | cp_dma::kDstSelAddress | (static_cast<uint32_t>(src >> 32) & 0xFF));
    sink.write(static_cast<uint32_t>(dst));
    sink.write(static_cast<uint32_t>(dst >> 32) & 0xFF);
    sink.write(chunk);
    src += chunk;
    dst += chunk;
  }
  emit_pfp_sync_me(sink);
  return true;
}

// 10.2 item 2: fill `bytes` (a multiple of 4) at `dst` (4-byte aligned) with `value`.
template <class Sink>
[[nodiscard]] bool emit_cp_dma_clear(Sink& sink, uint64_t dst, uint32_t value, uint64_t bytes) {
  if (bytes == 0 || (bytes & 3) != 0 || (dst & 3) != 0 || bytes > 0xFFFFFFFFull) [[unlikely]] return false;
  if (dst > kMcAddressMask40 || bytes > kMcAddressMask40 + 1 - dst) [[unlikely]] return false;
  uint64_t left = bytes;
  while (left != 0) {
    const uint32_t chunk = left > cp_dma::kMaxChunkBytes ? cp_dma::kMaxChunkBytes : static_cast<uint32_t>(left);
    left -= chunk;
    sink.write(type3(kCpDma, 5));
    sink.write(value);
    sink.write((left == 0 ? cp_dma::kCpSync : 0) | cp_dma::kSrcSelData);
    sink.write(static_cast<uint32_t>(dst));
    sink.write(static_cast<uint32_t>(dst >> 32) & 0xFF);
    sink.write(chunk);
    dst += chunk;
  }
  emit_pfp_sync_me(sink);
  return true;
}

// 10.2 item 3 / 11.13 (Cayman, Aruba): load `counters` GDS append counters from first_counter on from memory at `src`.
inline constexpr uint32_t kCpDmaGdsLoadWords = cp_dma::kPacketWords;
template <class Sink>
[[nodiscard]] bool emit_cp_dma_gds_load(Sink& sink, uint64_t src, uint32_t first_counter, uint32_t counters) {
  if (counters == 0 || first_counter >= cp_dma::kMaxGdsCounters || counters > cp_dma::kMaxGdsCounters - first_counter) [[unlikely]]
    return false;
  if ((src & 3) != 0 || src > kMcAddressMask40 - counters * 4 + 1) [[unlikely]] return false;
  sink.write(type3(kCpDma, 5));
  sink.write(static_cast<uint32_t>(src));
  sink.write(cp_dma::kCpSync | cp_dma::kDstSelGds | (static_cast<uint32_t>(src >> 32) & 0xFF));
  sink.write(first_counter * 4);
  sink.write(0);
  sink.write(cp_dma::kDas | (counters * 4));
  return true;
}

// --- SET_APPEND_CNT (10.2, 11.13).
enum class AppendSource : uint32_t { Data = 0, Register = 1, Gds = 2, Memory = 3 };
inline constexpr uint32_t kGdsAppendCount0 = 0x2872C;
inline constexpr uint32_t kSetAppendCntWords = 4;
// Loads GDS_APPEND_COUNT_<counter> (0 .. 11) from `source`: `operand` is the data value, register, GDS offset or memory address (bits
// 39:32 go to the third dword; for memory it must be 4-byte aligned).
template <class Sink>
[[nodiscard]] bool emit_set_append_cnt(Sink& sink, uint32_t counter, AppendSource source, uint64_t operand) {
  if (counter >= cp_dma::kMaxGdsCounters) [[unlikely]] return false;
  if (source == AppendSource::Memory && ((operand & 3) != 0 || operand > kMcAddressMask40)) [[unlikely]] return false;
  if (source != AppendSource::Memory && operand > 0xFFFFFFFFull) [[unlikely]] return false;
  const uint32_t context_index = (kGdsAppendCount0 + counter * 4 - 0x28000) >> 2;
  sink.write(type3(kSetAppendCnt, 3));
  sink.write((context_index << 16) | static_cast<uint32_t>(source));
  sink.write(static_cast<uint32_t>(operand));
  sink.write(static_cast<uint32_t>(operand >> 32) & 0xFF);
  return true;
}

// --- Indirect buffers (10.5).
struct IbCallConfig {
  bool cayman = false;
  bool big_endian = kBigEndianHostOrder;
  // Next-read-pointer bookkeeping: a scratch register (SET_CONFIG_REG form) when non-zero, else the write-back slot (MEM_WRITE form)
  // when `next_rptr_address` is non-zero, else none.
  uint32_t rptr_save_register = 0;
  uint64_t next_rptr_address = 0;
};
inline constexpr uint32_t kModeControlWords = 2, kMemWriteWords = 5, kIndirectBufferWords = 4, kSurfaceSyncWords = 5;
inline constexpr uint32_t kMaxIbWords = 0xFFFFF;
// Words of one call (the bookkeeping, the call and, on Cayman, the SURFACE_SYNC after it).
constexpr uint32_t ib_call_words(const IbCallConfig& config) {
  const uint32_t bookkeeping = config.rptr_save_register != 0 ? kSetConfigRegWords : (config.next_rptr_address != 0 ? kMemWriteWords : 0);
  return kModeControlWords + bookkeeping + kIndirectBufferWords + (config.cayman ? kSurfaceSyncWords : 0);
}
// The next-read-pointer value of 10.5: the ring position after the call. `wptr` is the ring's write pointer when the bookkeeping
// packet starts (after MODE_CONTROL).
constexpr uint32_t ib_next_rptr(const IbCallConfig& config, uint32_t wptr) {
  const uint32_t own = config.rptr_save_register != 0 ? kSetConfigRegWords : kMemWriteWords;
  return wptr + own + kIndirectBufferWords + (config.cayman ? 8u : 0u);
}
// MODE_CONTROL 1, the bookkeeping, INDIRECT_BUFFER and (Cayman) SURFACE_SYNC with the VMID. `wptr` as for ib_next_rptr. False (nothing
// written) for an IB address that is not 4-byte aligned or beyond 40 bits, an empty or too long IB, or a VMID above 15 (or any VMID on
// the Evergreen path).
template <class Sink>
[[nodiscard]] bool emit_ib_call(Sink& sink, const IbCallConfig& config, uint32_t wptr, uint64_t address, uint32_t words, uint32_t vmid) {
  if ((address & 3) != 0 || address > kMcAddressMask40 || words == 0 || words > kMaxIbWords) [[unlikely]] return false;
  if (vmid > 15 || (!config.cayman && vmid != 0)) [[unlikely]] return false;
  if (config.rptr_save_register != 0 && (config.rptr_save_register < 0x8000 || config.rptr_save_register >= 0xAC00)) [[unlikely]]
    return false;
  sink.write(type3(kModeControl, 1));
  sink.write(1);
  const uint32_t next = ib_next_rptr(config, wptr);
  if (config.rptr_save_register != 0) {
    (void)emit_set_config_reg(sink, config.rptr_save_register, next);
  } else if (config.next_rptr_address != 0) {
    sink.write(type3(kMemWrite, 4));
    sink.write(static_cast<uint32_t>(config.next_rptr_address) & ~3u);
    sink.write((static_cast<uint32_t>(config.next_rptr_address >> 32) & 0xFF) | kMemWrite32Bit);
    sink.write(next);
    sink.write(0);
  }
  sink.write(type3(kIndirectBuffer, 3));
  sink.write((static_cast<uint32_t>(address) & ~3u) | (config.big_endian && !config.cayman ? 2u : 0u));
  sink.write(static_cast<uint32_t>(address >> 32) & 0xFF);
  sink.write(config.cayman ? (words | (vmid << 24)) : words);
  if (config.cayman) {
    sink.write(type3(kSurfaceSync, 4));
    sink.write(kCoherEngineMe | kCoherFullCache | kCoherTcAction | kCoherShAction);
    sink.write(0xFFFFFFFF);
    sink.write(0);
    sink.write((vmid << 24) | 10);
  }
  return true;
}

// --- Fences (10.6; R600R700.md 10.6 for the Evergreen path).
struct FenceConfig {
  bool cayman = false;
  uint64_t fence_address = 0;        // the ring's event slot (write-back page + 3072 + 4 * ring); 0: the scratch form (Evergreen only)
  uint32_t fence_scratch_register = 0;   // the scratch form's register (SCRATCH_REG0..7)
};
inline constexpr uint32_t kEventWriteEopWords = 6;
inline constexpr uint32_t kScratchFenceWords = 2 + kSetConfigRegWords + kSetConfigRegWords + 2;
constexpr uint32_t fence_words(const FenceConfig& config) {
  return kSurfaceSyncWords + (config.fence_address != 0 ? kEventWriteEopWords : kScratchFenceWords);
}
// SURFACE_SYNC then the EOP event (or, without the event slot on the Evergreen path, the cache flush, WAIT_UNTIL, the scratch write
// and the ring interrupt). False (nothing written) for a fence slot that is not 4-byte aligned or beyond 40 bits, the scratch form on
// the Cayman path, or a scratch register outside SCRATCH_REG0..7.
template <class Sink>
[[nodiscard]] bool emit_fence(Sink& sink, const FenceConfig& config, uint32_t seq) {
  const bool event = config.fence_address != 0;
  if (event && ((config.fence_address & 3) != 0 || config.fence_address > kMcAddressMask40)) [[unlikely]] return false;
  if (!event && (config.cayman || config.fence_scratch_register < reg::eg::kScratchReg0 ||
                 config.fence_scratch_register > reg::eg::kScratchReg7 || (config.fence_scratch_register & 3) != 0)) [[unlikely]]
    return false;
  sink.write(type3(kSurfaceSync, 4));
  sink.write(config.cayman ? (kCoherEngineMe | kCoherFullCache | kCoherTcAction | kCoherShAction)
                           : (kCoherTcAction | kCoherVcAction | kCoherShAction | kCoherFullCache));
  sink.write(0xFFFFFFFF);
  sink.write(0);
  sink.write(10);
  if (event) {
    sink.write(type3(kEventWriteEop, 5));
    sink.write(event_type(kEventCacheFlushAndInvTs, 5));
    sink.write(static_cast<uint32_t>(config.fence_address) & ~3u);
    sink.write((static_cast<uint32_t>(config.fence_address >> 32) & 0xFF) | kEopDataSel32 | kEopIntSelAfterWrite);
    sink.write(seq);
    sink.write(0);
    return true;
  }
  sink.write(type3(kEventWrite, 1));
  sink.write(event_type(kEventCacheFlushAndInv, 0));
  (void)emit_set_config_reg(sink, reg::eg::kWaitUntil, kWait3dIdle | kWait3dIdleClean);
  (void)emit_set_config_reg(sink, config.fence_scratch_register, seq);
  sink.write(type0(reg::eg::kCpIntStatus, 1));
  sink.write(kRbIntStat);
  return true;
}

// --- MEM_SEMAPHORE (10.6, as on R700).
inline constexpr uint32_t kSemaphoreWords = 3;
template <class Sink>
[[nodiscard]] bool emit_semaphore(Sink& sink, uint64_t address, bool wait) {
  if ((address & 7) != 0 || address > kMcAddressMask40) [[unlikely]] return false;
  sink.write(type3(kMemSemaphore, 2));
  sink.write(static_cast<uint32_t>(address));
  sink.write((static_cast<uint32_t>(address >> 32) & 0xFF) | (wait ? (kSemaphoreWait | kSemaphoreWaitOnSignal) : kSemaphoreSignal));
  return true;
}

// --- Cayman VM flush on the GFX ring (10.6).
inline constexpr uint32_t kVmFlushWords = 2 + 2 + 2 + 7 + kPfpSyncMeWords;
template <class Sink>
[[nodiscard]] bool emit_vm_flush(Sink& sink, uint32_t vmid, uint64_t directory_address) {
  if (vmid >= 8 || (directory_address & 0xFFF) != 0 || directory_address > kMcAddressMask40) [[unlikely]] return false;
  sink.write(type0(reg::eg::kVmContext0PageTableBaseAddr + 4 * vmid, 1));
  sink.write(static_cast<uint32_t>(directory_address >> 12));
  sink.write(type0(reg::eg::kHdpMemCoherencyFlushCntl, 1));
  sink.write(1);
  sink.write(type0(reg::ni::kVmInvalidateRequest, 1));
  sink.write(1u << vmid);
  sink.write(type3(kWaitRegMem, 6));
  sink.write(0);                                         // function "always", register space, engine ME
  sink.write(reg::ni::kVmInvalidateRequest >> 2);
  sink.write(0);
  sink.write(0);                                         // reference
  sink.write(0);                                         // mask
  sink.write(0x20);                                      // poll interval
  emit_pfp_sync_me(sink);
  return true;
}

}  // namespace pm4
}  // namespace hardware::amd_evergreen
