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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Dma.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"

namespace hardware::amd_r600 {
namespace {

namespace wb = amd_radeon::writeback;
constexpr bool kBigEndianHost = __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__;
constexpr uint32_t kMinRingBytes = 4096;
constexpr uint32_t kMaxRingBytes = 256u << 10;   // DMA_RB_RPTR/WPTR mask 0x3FFFC
constexpr uint32_t kPointerMask = 0x3FFFC;
constexpr uint64_t kAddressLimit = 1ull << 40;
constexpr uint32_t kDmaRingIndex = static_cast<uint32_t>(amd_radeon::RingIndex::Dma0);

uint32_t high8(uint64_t address) { return static_cast<uint32_t>(address >> 32) & 0xFF; }

// Whether [address, address + bytes) stays below 40 bits.
bool fits40(uint64_t address, uint64_t bytes) { return address < kAddressLimit && bytes <= kAddressLimit - address; }

uint32_t div_round_up(uint64_t value, uint64_t divisor) { return static_cast<uint32_t>((value + divisor - 1) / divisor); }

}  // namespace

// --- 10.7

uint32_t cp_dma_copy_words(uint64_t bytes) {
  if (bytes == 0) return 0;
  return 3 + kCpDmaPacketWords * div_round_up(bytes, kCpDmaMaxBytes) + 3;
}

bool emit_cp_dma_copy(amd_radeon::AmdRadeonRing& ring, uint64_t source, uint64_t destination, uint64_t bytes) {
  if (bytes == 0 || !fits40(source, bytes) || !fits40(destination, bytes)) [[unlikely]] return false;
  pm4::set_config_reg(ring, r6::kWaitUntil, r6::kWaitUntil_Wait_3dIdleBit.mask());
  uint64_t done = 0;
  while (done < bytes) {
    const uint64_t left = bytes - done;
    AmdR600CpDma p;
    p.bytes = static_cast<uint32_t>(left < kCpDmaMaxBytes ? left : kCpDmaMaxBytes);
    p.source = source + done;
    p.destination = destination + done;
    p.sync = p.bytes == left;   // the last packet
    (void)emit_cp_dma(ring, p);  // (cannot fail: sizes and addresses were checked above)
    done += p.bytes;
  }
  pm4::set_config_reg(ring, r6::kWaitUntil, r6::kWaitUntil_WaitCpDmaIdleBit.mask());
  return true;
}

// --- 10.8 ring

AmdR600CpStatus AmdR600DmaRing::init(ArrayView<uint32_t> words, uint64_t gpu) {
  const uint64_t bytes = words.size() * 4;
  if (bytes < kMinRingBytes || bytes > kMaxRingBytes || (bytes & (bytes - 1)) != 0 || (gpu & 0xFF) != 0 || (gpu >> 40) != 0) [[unlikely]] {
    return AmdR600CpStatus::BadRing;
  }
  if (!ring_.init(words, dma::kNop, dma::kAlignWords)) [[unlikely]] return AmdR600CpStatus::BadRing;
  gpu_ = gpu;
  rb_cntl_ = static_cast<uint32_t>(__builtin_ctzll(bytes / 4)) << 1;
  if (kBigEndianHost) rb_cntl_ |= r6::kDmaRbCntl_DmaRbSwapEnable.mask() | r6::kDmaRbCntl_DmaRptrWritebackSwapEnable.mask();
  rb_cntl_ |= r6::kDmaRbCntl_DmaRptrWritebackEnable.mask();
  return AmdR600CpStatus::Ok;
}

AmdR600CpStatus AmdR600DmaRing::start() {
  if (!ring_.ready() || !writeback_.enabled()) [[unlikely]] return AmdR600CpStatus::NotReady;
  mmio_.write(r6::kDmaSemIncompleteTimerCntl, 0);                                               // step 1
  mmio_.write(r6::kDmaSemWaitFailTimerCntl, 0);
  const uint32_t v = rb_cntl_;
  mmio_.write(r6::kDmaRbCntl, v & ~r6::kDmaRbCntl_DmaRptrWritebackEnable.mask());               // step 2
  mmio_.write(r6::kDmaRbRptr, 0);
  mmio_.write(r6::kDmaRbWptr, 0);
  const uint64_t rptr_address = writeback_.gpu + wb::kDma0Rptr;                                 // step 3
  mmio_.write(r6::kDmaRbRptrAddrHi, high8(rptr_address));
  mmio_.write(r6::kDmaRbRptrAddrLo, static_cast<uint32_t>(rptr_address) & 0xFFFFFFFCu);
  mmio_.write(r6::kDmaRbBase, static_cast<uint32_t>(gpu_ >> 8));                                // step 4
  mmio_.write(r6::kDmaIbCntl, r6::kDmaIbCntl_DmaIbEnable.mask() | (kBigEndianHost ? r6::kDmaIbCntl_DmaIbSwapEnable.mask() : 0));
  mmio_.clear_bits(r6::kDmaCntl, r6::kDmaCntl_CtxemptyIntEnable.mask());                        // step 5
  if (mmio_.chip().r7xx()) mmio_.write(r6::kDmaMode, 1);
  mmio_.write(r6::kDmaRbWptr, 0);                                                               // step 6
  mmio_.write(r6::kDmaRbCntl, v | r6::kDmaRbCntl_DmaRbEnable.mask());
  if (!ring_.restart_at(0)) [[unlikely]] return AmdR600CpStatus::NotReady;
  ring_.lockup_reset(read_rptr(), mmio_.time().now_us());
  started_ = true;
  return AmdR600CpStatus::Ok;
}

void AmdR600DmaRing::halt() {
  mmio_.clear_bits(r6::kDmaRbCntl, r6::kDmaRbCntl_DmaRbEnable.mask());
  started_ = false;
}

uint32_t AmdR600DmaRing::read_rptr() {
  const uint32_t bytes = writeback_.enabled() ? writeback_.read(wb::kDma0Rptr) : mmio_.read(r6::kDmaRbRptr);
  return ((bytes & kPointerMask) >> 2) & ring_.mask();
}

void AmdR600DmaRing::write_wptr(uint32_t wptr) {
  mmio_.write(r6::kDmaRbWptr, (wptr << 2) & kPointerMask);
  mmio_.posting_read(r6::kDmaRbWptr);
}

bool AmdR600DmaRing::locked_up(uint64_t timeout_us) {
  const bool busy = (mmio_.read(r6::kDmaStatusReg) & r6::kDmaStatusReg_DmaIdle.mask()) == 0;
  const uint32_t rptr = read_rptr();
  const uint64_t now = mmio_.time().now_us();
  if (!busy) {
    ring_.lockup_reset(rptr, now);
    return false;
  }
  return ring_.lockup_check(rptr, now, timeout_us, true);
}

// --- 10.8 kernel packets

void dma_emit_ib(amd_radeon::AmdRadeonRing& ring, const AmdR600Writeback& writeback, const amd_radeon::IbCall& call) {
  const uint32_t mask = ring.mask();
  if (writeback.enabled()) {
    // The read pointer once the IB packet has been fetched: after this WRITE (4 words), the NOPs up to (wptr & 7) == 5, the call.
    uint32_t next = (ring.wptr() + 4) & mask;
    while ((next & 7) != 5) next = (next + 1) & mask;
    next = (next + 3) & mask;
    const uint64_t slot = writeback.gpu + wb::next_rptr(kDmaRingIndex);
    ring.write(dma::header(r6::kDmaPacketWrite, false, false, 1));
    ring.write(static_cast<uint32_t>(slot) & ~3u);
    ring.write(high8(slot));
    ring.write(next);
  }
  while ((ring.wptr() & 7) != 5 && ring.remaining() != 0) ring.write(dma::kNop);
  ring.write(dma::header(r6::kDmaPacketIndirectBuffer, false, false, 0));
  ring.write(static_cast<uint32_t>(call.address) & 0xFFFFFFE0u);
  ring.write((call.words << 16) | high8(call.address));
}

void dma_emit_fence(amd_radeon::AmdRadeonRing& ring, const AmdR600Writeback& writeback, uint64_t seq) {
  const uint64_t slot = writeback.gpu + wb::fence(kDmaRingIndex);
  ring.write(dma::header(r6::kDmaPacketFence, false, false, 0));
  ring.write(static_cast<uint32_t>(slot) & ~3u);
  ring.write(high8(slot));
  ring.write(static_cast<uint32_t>(seq));
  ring.write(dma::header(r6::kDmaPacketTrap, false, false, 0));
}

bool dma_emit_semaphore(amd_radeon::AmdRadeonRing& ring, uint64_t address, bool wait) {
  if ((address & 7) != 0 || (address >> 40) != 0) [[unlikely]] return false;
  ring.write(dma::header(r6::kDmaPacketSemaphore, false, !wait, 0));
  ring.write(static_cast<uint32_t>(address) & ~3u);
  ring.write(high8(address));
  return true;
}

uint32_t dma_copy_words(const AmdR600Chip& chip, uint64_t bytes) {
  if (bytes == 0 || (bytes & 3) != 0) return 0;
  const uint32_t per = chip.r7xx() ? dma::kMaxCopyWordsR7xx : dma::kMaxCopyWordsR6xx;
  return (chip.r7xx() ? 5u : 4u) * div_round_up(bytes / 4, per);
}

bool dma_emit_copy(amd_radeon::AmdRadeonRing& ring, const AmdR600Chip& chip, uint64_t source, uint64_t destination, uint64_t bytes) {
  if (bytes == 0 || (bytes & 3) != 0 || !fits40(source, bytes) || !fits40(destination, bytes)) [[unlikely]] return false;
  const bool r7 = chip.r7xx();
  const uint64_t per = r7 ? dma::kMaxCopyWordsR7xx : dma::kMaxCopyWordsR6xx;
  uint64_t done = 0;   // words
  const uint64_t total = bytes / 4;
  while (done < total) {
    const uint64_t left = total - done;
    const uint32_t n = static_cast<uint32_t>(left < per ? left : per);
    const uint64_t src = source + done * 4, dst = destination + done * 4;
    ring.write(dma::header(r6::kDmaPacketCopy, false, false, n));
    ring.write(static_cast<uint32_t>(dst) & ~3u);
    ring.write(static_cast<uint32_t>(src) & ~3u);
    if (r7) {
      ring.write(high8(dst));
      ring.write(high8(src));
    } else {
      ring.write(high8(dst) << 16 | high8(src));
    }
    done += n;
  }
  return true;
}

uint32_t dma_fill_words(uint64_t bytes) {
  if (bytes == 0 || (bytes & 3) != 0) return 0;
  return 4 * div_round_up(bytes / 4, dma::kMaxFillWords);
}

bool dma_emit_fill(amd_radeon::AmdRadeonRing& ring, const AmdR600Chip& chip, uint64_t destination, uint32_t value, uint64_t bytes) {
  if (!chip.r7xx() || bytes == 0 || (bytes & 3) != 0 || !fits40(destination, bytes)) [[unlikely]] return false;
  const uint64_t total = bytes / 4;
  uint64_t done = 0;
  while (done < total) {
    const uint64_t left = total - done;
    const uint32_t n = static_cast<uint32_t>(left < dma::kMaxFillWords ? left : dma::kMaxFillWords);
    const uint64_t dst = destination + done * 4;
    ring.write(dma::header(r6::kDmaPacketConstantFill, false, false, n));
    ring.write(static_cast<uint32_t>(dst) & ~3u);
    ring.write(value);
    ring.write(high8(dst) << 16);
    done += n;
  }
  return true;
}

uint32_t AmdR600DmaScratchTest::read_scratch() { return writeback_.read(wb::kDma0Test); }
void AmdR600DmaScratchTest::write_scratch(uint32_t value) { (void)writeback_.write(wb::kDma0Test, value); }
void AmdR600DmaScratchTest::emit_scratch_write(amd_radeon::AmdRadeonRing& ring, uint32_t value) {
  const uint64_t address = writeback_.gpu + wb::kDma0Test;
  ring.write(dma::header(r6::kDmaPacketWrite, false, false, 1));
  ring.write(static_cast<uint32_t>(address) & ~3u);
  ring.write(high8(address));
  ring.write(value);
}
uint32_t AmdR600DmaScratchTest::ib_scratch_write(ArrayView<uint32_t> ib, uint32_t value) {
  if (ib.size() < dma::kAlignWords) [[unlikely]] return 0;
  const uint64_t address = writeback_.gpu + wb::kDma0Test;
  ib[0] = dma::header(r6::kDmaPacketWrite, false, false, 1);
  ib[1] = static_cast<uint32_t>(address) & ~3u;
  ib[2] = high8(address);
  ib[3] = value;
  for (uint32_t i = 4; i < dma::kAlignWords; ++i) ib[i] = dma::kNop;
  return dma::kAlignWords;
}

uint32_t AmdR600DmaFenceSource::read_fence_slot() { return writeback_.read(wb::fence(kDmaRingIndex)); }

// --- 10.8 checker

const char* dma_check_status_name(AmdR600DmaCheckStatus status) {
  switch (status) {
    case AmdR600DmaCheckStatus::Ok: return "ok";
    case AmdR600DmaCheckStatus::Truncated: return "packet runs past the end of the stream";
    case AmdR600DmaCheckStatus::BadCommand: return "command not allowed in a user DMA stream";
    case AmdR600DmaCheckStatus::NotOnR6xx: return "CONSTANT_FILL does not exist on R6xx";
    case AmdR600DmaCheckStatus::NoRelocation: return "missing relocation";
    case AmdR600DmaCheckStatus::OutOfBounds: return "access past the end of the buffer";
  }
  return "unknown";
}

namespace {

// The walk over one user stream: the next relocation, and the patching of the three address-word forms.
class DmaChecker {
 public:
  DmaChecker(ArrayView<uint32_t> ib, ArrayView<const AmdR600CsBuffer> relocs) : ib_(ib), relocs_(relocs) {}

  uint32_t used() const { return next_; }

  [[nodiscard]] bool next(AmdR600CsBuffer* out) {
    if (next_ >= relocs_.size()) [[unlikely]] return false;
    *out = relocs_[next_++];
    return true;
  }
  // A 40-bit offset in (low word at `lo`, bits 39:32 at bits shift+7:shift of word `hi`); checks `bytes` from it against the buffer
  // and writes the patched address back. False when out of bounds.
  [[nodiscard]] bool patch_split(uint32_t lo, uint32_t hi, uint32_t shift, uint64_t bytes, const AmdR600CsBuffer& buffer) {
    const uint64_t offset = (uint64_t{(ib_[hi] >> shift) & 0xFF} << 32) | ib_[lo];
    if (!inside(offset, bytes, buffer)) [[unlikely]] return false;
    const uint64_t address = buffer.gpu + offset;
    if (!fits40(address, bytes)) [[unlikely]] return false;
    ib_[lo] = static_cast<uint32_t>(address);
    ib_[hi] = (ib_[hi] & ~(0xFFu << shift)) | (high8(address) << shift);
    return true;
  }
  // A base word in 256-byte units (tiled forms).
  [[nodiscard]] bool patch_base(uint32_t at, uint64_t bytes, const AmdR600CsBuffer& buffer) {
    const uint64_t offset = uint64_t{ib_[at]} << 8;
    if (!inside(offset, bytes, buffer)) [[unlikely]] return false;
    const uint64_t address = buffer.gpu + offset;
    if ((address >> 8) > 0xFFFFFFFFu || !fits40(address, bytes)) [[unlikely]] return false;
    ib_[at] = static_cast<uint32_t>(address >> 8);
    return true;
  }

 private:
  static bool inside(uint64_t offset, uint64_t bytes, const AmdR600CsBuffer& buffer) {
    return offset <= buffer.bytes && bytes <= buffer.bytes - offset;
  }
  ArrayView<uint32_t> ib_;
  ArrayView<const AmdR600CsBuffer> relocs_;
  uint32_t next_ = 0;
};

}  // namespace

AmdR600DmaCheckResult check_dma_stream(const AmdR600Chip& chip, ArrayView<uint32_t> ib, ArrayView<const AmdR600CsBuffer> relocations) {
  DmaChecker checker(ib, relocations);
  AmdR600DmaCheckResult result;
  const uint64_t size = ib.size();
  uint64_t at = 0;
  auto fail = [&](AmdR600DmaCheckStatus status, uint32_t header) {
    result.status = status;
    result.word = header;
    result.relocations = checker.used();
    return result;
  };
  while (at < size) {
    const uint32_t header = ib[at];
    const uint32_t command = dma::command(header);
    const bool tiled = dma::tiled(header);
    const uint64_t count = dma::count(header);
    const uint64_t bytes = count * 4;
    uint64_t words = 0;
    switch (command) {
      case r6::kDmaPacketNop:
        words = 1;
        break;
      case r6::kDmaPacketWrite:
        words = tiled ? count + 5 : count + 3;
        break;
      case r6::kDmaPacketCopy:
        words = tiled ? 7 : (chip.r7xx() ? 5 : 4);
        break;
      case r6::kDmaPacketConstantFill:
        if (!chip.r7xx()) [[unlikely]] return fail(AmdR600DmaCheckStatus::NotOnR6xx, header);
        words = 4;
        break;
      default:
        return fail(AmdR600DmaCheckStatus::BadCommand, header);
    }
    if (words > size - at) [[unlikely]] return fail(AmdR600DmaCheckStatus::Truncated, header);
    const uint32_t p = static_cast<uint32_t>(at);
    AmdR600CsBuffer a, b;
    switch (command) {
      case r6::kDmaPacketWrite:
        if (!checker.next(&a)) [[unlikely]] return fail(AmdR600DmaCheckStatus::NoRelocation, header);
        if (!(tiled ? checker.patch_base(p + 1, bytes, a) : checker.patch_split(p + 1, p + 2, 0, bytes, a))) [[unlikely]] {
          return fail(AmdR600DmaCheckStatus::OutOfBounds, header);
        }
        break;
      case r6::kDmaPacketCopy:
        // Source relocation first, then the destination.
        if (!checker.next(&a) || !checker.next(&b)) [[unlikely]] return fail(AmdR600DmaCheckStatus::NoRelocation, header);
        if (tiled) {
          const bool detile = (ib[p + 2] >> 31) != 0;   // 1: tiled source, linear destination
          const AmdR600CsBuffer& tiled_buffer = detile ? a : b;
          const AmdR600CsBuffer& linear_buffer = detile ? b : a;
          if (!checker.patch_base(p + 1, bytes, tiled_buffer) || !checker.patch_split(p + 5, p + 6, 0, bytes, linear_buffer)) [[unlikely]] {
            return fail(AmdR600DmaCheckStatus::OutOfBounds, header);
          }
        } else if (chip.r7xx()) {
          if (!checker.patch_split(p + 2, p + 4, 0, bytes, a) || !checker.patch_split(p + 1, p + 3, 0, bytes, b)) [[unlikely]] {
            return fail(AmdR600DmaCheckStatus::OutOfBounds, header);
          }
        } else {
          if (!checker.patch_split(p + 2, p + 3, 0, bytes, a) || !checker.patch_split(p + 1, p + 3, 16, bytes, b)) [[unlikely]] {
            return fail(AmdR600DmaCheckStatus::OutOfBounds, header);
          }
        }
        break;
      case r6::kDmaPacketConstantFill:
        if (!checker.next(&a)) [[unlikely]] return fail(AmdR600DmaCheckStatus::NoRelocation, header);
        if (!checker.patch_split(p + 1, p + 3, 16, bytes, a)) [[unlikely]] return fail(AmdR600DmaCheckStatus::OutOfBounds, header);
        break;
      default:
        break;
    }
    at += words;
  }
  result.relocations = checker.used();
  return result;
}

}  // namespace hardware::amd_r600
