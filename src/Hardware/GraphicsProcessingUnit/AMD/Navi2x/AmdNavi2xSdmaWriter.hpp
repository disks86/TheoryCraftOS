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

// The SDMA 5.2 packets the kernel side writes (docs/Hardware/AMD/Navi2x.md 10.3; layouts of Navi2x.Packets.md 2.1 and 2.2, generated
// into AmdNavi2xSdmaPackets.hpp; the usage patterns of Navi1x.md 10.8): NOP and the two paddings, INDIRECT on its 8-dword boundary, the
// GCR_REQ cache flush, the HDP flush (POLL_REGMEM on instances 0 and 1, a register write to the remapped flush register on instances 2
// and 3), FENCE (32 and 64 bits) and TRAP, POLL_REGMEM on memory and registers, SRBM_WRITE, the VM invalidation packet and the VM flush,
// linear WRITE, CONSTANT_FILL, linear COPY (one packet, or a range split at the packet limit with the dword-tail rule), the global
// timestamp and PTE/PDE generation.
//
// SDMA 5.2 cache policy: with a policy set, the copy, write, fence, poll, fill and timestamp packets carry the "cache policy valid" bit
// and their 3-bit policy fields (GL2 policy in bits 1:0, LLC_NOALLOC in bit 2) at the positions of the 10.3 table. Without one the bit
// stays 0 and the engine uses its default policy.
//
// AmdgpuCore's AmdCoreSdmaWriter is not used: its SDMA 5 layout has the 22-bit count fields of SDMA 5.0 and no cache-policy fields, so it
// cannot write the 5.2 copy and fill limits of 10.3 (status file, integration note).
//
// The writer works on a linear buffer (an IB) or on a power-of-two ring with wrap-around, checks every argument and the room left, and
// fails for good on the first error (nothing more is written; ok() is false). Not synchronized: one writer per ring at a time.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xSdmaPackets.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi2x {

// 10.3: a cache-policy value. GL2 policy in bits 1:0, LLC_NOALLOC (do not allocate in the MALL) in bit 2.
namespace sdma_cache {
inline constexpr uint8_t kLru = 0, kStream = 1, kNoAllocate = 2, kBypass = 3;
inline constexpr uint8_t kLlcNoAlloc = 4;
// What user mode uses "with the same cache policy as the kernel": read NOA | LLC_NOALLOC, write BYPASS | LLC_NOALLOC.
inline constexpr uint8_t kKernelRead = kNoAllocate | kLlcNoAlloc;   // 6
inline constexpr uint8_t kKernelWrite = kBypass | kLlcNoAlloc;      // 7
}  // namespace sdma_cache

struct SdmaCachePolicy {
  bool valid = false;   // false: CPV 0, the policy fields stay 0
  uint8_t read = 0;     // source / poll policy
  uint8_t write = 0;    // destination policy
  static constexpr SdmaCachePolicy none() { return SdmaCachePolicy{}; }
  static constexpr SdmaCachePolicy kernel() { return SdmaCachePolicy{true, sdma_cache::kKernelRead, sdma_cache::kKernelWrite}; }
};

// The positions of the 5.2 extension (10.3 table) for the packets the writer uses.
namespace sdma52 {
using sdma_packet::PacketField;
inline constexpr PacketField kCopyLinearCpv{0, 19, 1};
inline constexpr PacketField kCopyLinearDstCp{2, 18, 3};
inline constexpr PacketField kCopyLinearSrcCp{2, 26, 3};
inline constexpr PacketField kWriteCpv{0, 28, 1};
inline constexpr PacketField kWriteCp{3, 26, 3};
inline constexpr PacketField kFenceCpv{0, 28, 1};
inline constexpr PacketField kFenceCp{0, 24, 3};
inline constexpr PacketField kPollCpv{0, 24, 1};
inline constexpr PacketField kPollCp{0, 20, 3};
inline constexpr PacketField kFillCpv{0, 28, 1};
inline constexpr PacketField kFillCp{0, 24, 3};
inline constexpr PacketField kTimestampCpv{0, 28, 1};
inline constexpr PacketField kTimestampCp{0, 24, 3};
// The wider count fields of 5.2 (10.3): a linear copy moves up to 0x3FFFFF00 bytes, a fill up to 1 GiB; byte count - 1 in [29:0]. The
// companion lists the 22-bit fields of SDMA 5.0 ([21:0]); the width of 30 bits is the one that holds the 10.3 limits (status file).
inline constexpr PacketField kCopyLinearCount{1, 0, 30};
inline constexpr PacketField kFillCount{4, 0, 30};
// Generate PTE/PDE (opcode 12, sub-opcode 0, Navi1x.md 10.8): 10 dwords; entry count - 1 in dword 9. The companion has no layout for it;
// the count is taken with the 19-bit width of the other PTEPDE packets of the companion (status file).
inline constexpr PacketField kPtepdeGenCount{9, 0, 19};
inline constexpr uint32_t kPtepdeGenWords = 10;
}  // namespace sdma52

inline constexpr uint64_t kSdmaCopyMaxBytes = 0x3FFFFF00;      // 10.3: per linear-copy packet on SDMA 5.2
inline constexpr uint64_t kSdmaFillMaxBytesKernel = 1ull << 30;   // 10.3: the hardware limit, which the kernel uses
inline constexpr uint64_t kSdmaFillMaxBytesLegacy = 0x3FFFFC;  // 10.3: the 22-bit limit Mesa and PAL keep
inline constexpr uint32_t kSdmaIbAlignWords = 8;               // 10.3: buffers padded to 8 dwords
inline constexpr uint32_t kSdmaRingAlignWords = 16;            // Navi1x.md 10.8: ring submissions padded to 16 dwords
inline constexpr uint32_t kSdmaPollRetry = 0xFFF, kSdmaHdpPollInterval = 10, kSdmaFencePollInterval = 4, kSdmaRegisterPollInterval = 10;
inline constexpr uint32_t kSdmaFenceMtypeUc = 3;
inline constexpr uint32_t kSdmaNoMmEngine = 0x1F;
inline constexpr uint32_t kSdmaFillSizeDword = 2;
// 10.3: the kernel's flush before a buffer: GL2_INV | GL2_WB | GLM_INV | GL1_INV | GLV_INV | GLK_INV | GLI_INV = 1.
inline constexpr uint32_t kSdmaKernelGcrControl =
    sdma_packet::kGcrGl2Inv.place(1) | sdma_packet::kGcrGl2Wb.place(1) | sdma_packet::kGcrGlmInv.place(1) |
    sdma_packet::kGcrGl1Inv.place(1) | sdma_packet::kGcrGlvInv.place(1) | sdma_packet::kGcrGlkInv.place(1) |
    sdma_packet::kGcrGliInv.place(1);

enum class SdmaPollFunction : uint8_t { kAlways = 0, kLess = 1, kLessEqual = 2, kEqual = 3, kNotEqual = 4, kGreaterEqual = 5, kGreater = 6 };
enum class SdmaFillLimit : uint8_t { kKernel, kLegacy };

class AmdNavi2xSdmaWriter {
 public:
  // A linear buffer (an IB): packets from word 0.
  explicit AmdNavi2xSdmaWriter(ArrayView<uint32_t> buffer, SdmaCachePolicy policy = SdmaCachePolicy::none());
  // A ring of a power-of-two number of words (at most 2^31), writing from `start` (taken modulo the size) with `room` words free.
  AmdNavi2xSdmaWriter(ArrayView<uint32_t> ring, uint32_t start, uint32_t room, SdmaCachePolicy policy = SdmaCachePolicy::none());

  bool ok() const { return ok_; }
  void refuse() { ok_ = false; }
  uint32_t written() const { return count_; }
  uint32_t room() const { return room_ - count_; }
  // The ring index (or buffer index) of the next word.
  uint32_t position() const { return wrap(start_ + count_); }
  void set_policy(SdmaCachePolicy policy) { policy_ = policy; }
  SdmaCachePolicy policy() const { return policy_; }

  // One NOP packet of `words` words (its count holds the words after the header); nothing for 0.
  void nop(uint32_t words);
  // 10.3: pads with one burst NOP to a multiple of 8 words (an IB).
  void pad_ib();
  // Navi1x.md 10.8: pads with single NOPs until the position is a multiple of 16 words (a ring submission).
  void pad_ring();
  // 10.3: (2 - position) & 7 NOP words, then the 6-word INDIRECT (address 32-byte aligned, `vmid` 0-15, size in words).
  void indirect(uint64_t address, uint32_t size_words, uint32_t vmid, uint64_t csa_address = 0, bool privileged = false);
  // GCR_REQ: `control` the 19-bit request value of 2.1; base and limit 128-byte aligned, below 2^48; `vmid` 0-15.
  void gcr(uint64_t base, uint64_t limit, uint32_t control, uint32_t vmid);
  // 10.3: the kernel's flush before a buffer (the whole range, VMID 0).
  void cache_flush() { gcr(0, 0, kSdmaKernelGcrControl, 0); }
  // 10.3 HDP flush of `instance`: instances 0 and 1 poll the NBIO done/request registers (dword indices) with reference = mask =
  // SDMA0 << instance (`sdma0_bit` the instance-0 bit of the flush registers); instances 2 and 3 write 0 to the remapped HDP memory-flush
  // register (`remap_flush_word`, a dword index). Instances above 3 fail.
  void hdp_flush(uint32_t instance, uint32_t done_word, uint32_t request_word, uint32_t sdma0_bit, uint32_t remap_flush_word);
  // FENCE of a 32-bit value (MTYPE UC; `address` 4-byte aligned).
  void fence32(uint64_t address, uint32_t value);
  // 10.3: one fence, or two for a 64-bit sequence (address 8-byte aligned), then TRAP when interrupting.
  void fence(uint64_t address, uint64_t sequence, bool wide, bool interrupt);
  void trap(uint32_t context = 0);
  void poll_memory(uint64_t address, uint32_t reference, uint32_t mask, SdmaPollFunction function, uint32_t interval, uint32_t retry);
  void poll_register(uint32_t word, uint32_t reference, uint32_t mask, SdmaPollFunction function, uint32_t interval, uint32_t retry);
  // Navi1x.md 10.8: wait until the fence slot equals `sequence` (interval 4, retry 0xFFF).
  void pipeline_sync(uint64_t fence_address, uint32_t sequence) {
    poll_memory(fence_address, sequence, 0xFFFFFFFFu, SdmaPollFunction::kEqual, kSdmaFencePollInterval, kSdmaPollRetry);
  }
  // Navi1x.md 10.8: wait until (register & mask) == value (interval 10, retry 0xFFF).
  void register_wait(uint32_t word, uint32_t value, uint32_t mask) {
    poll_register(word, value, mask, SdmaPollFunction::kEqual, kSdmaRegisterPollInterval, kSdmaPollRetry);
  }
  // SRBM_WRITE with byte enable 0xF; `word` a dword index below 2^18.
  void register_write(uint32_t word, uint32_t value);
  // 10.3: the invalidation packet through GFXHUB engine `engine` (0-31) with the hub's request value, acknowledge bit 1 << vmid.
  void vm_invalidation(uint32_t engine, uint32_t request, uint32_t vmid);
  // 10.3 VM flush: SRBM_WRITEs of the context's page-table base (dword indices of its LO and HI registers), then the invalidation.
  void vm_flush(uint32_t base_lo_word, uint32_t base_hi_word, uint64_t page_directory, uint32_t engine, uint32_t request, uint32_t vmid);
  // Linear WRITE of `values` (1 to 2^20 words) to `address` (4-byte aligned).
  void write_linear(uint64_t address, ArrayView<const uint32_t> values);
  // CONSTANT_FILL of `bytes` (a multiple of 4, up to the limit) with `value` at `address` (4-byte aligned), dword fill size.
  void fill(uint64_t address, uint32_t value, uint64_t bytes, SdmaFillLimit limit = SdmaFillLimit::kKernel);
  // One linear COPY of 1 to 0x3FFFFF00 bytes.
  void copy(uint64_t source, uint64_t destination, uint64_t bytes, bool tmz = false);
  // 10.3: a copy of any size as packets of at most 0x3FFFFF00 bytes; when source and destination are both dword aligned and the size is
  // not, the whole dwords go first and the 1-3 byte tail in its own packet (the firmware's dword path). Fails on address wrap-around.
  void copy_range(uint64_t source, uint64_t destination, uint64_t bytes, bool tmz = false);
  // The number of packets copy_range() writes for these arguments.
  static uint64_t copy_range_packets(uint64_t source, uint64_t destination, uint64_t bytes);
  // TIMESTAMP_GET_GLOBAL to `address` (8-byte aligned).
  void timestamp(uint64_t address);
  // Generate PTE/PDE (Navi1x.md 10.8): `count` entries (1 to 2^19) at `table` (8-byte aligned), entry i = (value + i * increment) | flags.
  void ptepde_generate(uint64_t table, uint64_t flags, uint64_t value, uint64_t increment, uint32_t count);

 private:
  uint32_t wrap(uint32_t index) const { return index & mask_; }
  [[nodiscard]] bool begin(uint32_t words);
  void set(const sdma_packet::PacketField& field, uint64_t value);
  void set_word(uint32_t word, uint32_t value);
  void header(uint8_t opcode, uint8_t sub_opcode);
  void address(const sdma_packet::PacketField& low, uint64_t value);   // low half in the field's word, high half in the next
  void fail() { ok_ = false; }

  ArrayView<uint32_t> buffer_;
  uint32_t mask_ = 0xFFFFFFFFu;
  uint32_t start_ = 0, room_ = 0, count_ = 0;
  uint32_t packet_ = 0, packet_words_ = 0;
  SdmaCachePolicy policy_;
  bool ok_ = true;
};

}  // namespace hardware::amd_navi2x
