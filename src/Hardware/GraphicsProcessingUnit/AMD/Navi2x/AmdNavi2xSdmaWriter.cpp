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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xSdmaWriter.hpp"

namespace hardware::amd_navi2x {

namespace sp = sdma_packet;

namespace {
constexpr uint32_t lo32(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi32(uint64_t v) { return static_cast<uint32_t>(v >> 32); }
constexpr uint64_t kAddress48 = 1ull << 48;
constexpr uint32_t kByteEnableAll = 0xF;
}  // namespace

AmdNavi2xSdmaWriter::AmdNavi2xSdmaWriter(ArrayView<uint32_t> buffer, SdmaCachePolicy policy)
    : buffer_(buffer), room_(buffer.size() > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<uint32_t>(buffer.size())), policy_(policy) {}

AmdNavi2xSdmaWriter::AmdNavi2xSdmaWriter(ArrayView<uint32_t> ring, uint32_t start, uint32_t room, SdmaCachePolicy policy)
    : buffer_(ring), policy_(policy) {
  const uint64_t size = ring.size();
  if (size == 0 || size > 0x80000000ull || (size & (size - 1)) != 0 || room > size) [[unlikely]] {
    ok_ = false;
    return;
  }
  mask_ = static_cast<uint32_t>(size - 1);
  start_ = start & mask_;
  room_ = room;
}

bool AmdNavi2xSdmaWriter::begin(uint32_t words) {
  if (!ok_ || words == 0 || words > room_ - count_) [[unlikely]] {
    ok_ = false;
    return false;
  }
  packet_ = count_;
  packet_words_ = words;
  for (uint32_t i = 0; i < words; ++i) buffer_[wrap(start_ + count_ + i)] = 0;
  count_ += words;
  return true;
}

void AmdNavi2xSdmaWriter::set(const sp::PacketField& field, uint64_t value) {
  if (!ok_ || field.dword >= packet_words_ || !field.fits(value)) [[unlikely]] {
    ok_ = false;
    return;
  }
  uint32_t& word = buffer_[wrap(start_ + packet_ + field.dword)];
  word = (word & ~field.mask()) | field.place(static_cast<uint32_t>(value));
}

void AmdNavi2xSdmaWriter::set_word(uint32_t word, uint32_t value) {
  if (!ok_ || word >= packet_words_) [[unlikely]] {
    ok_ = false;
    return;
  }
  buffer_[wrap(start_ + packet_ + word)] = value;
}

void AmdNavi2xSdmaWriter::header(uint8_t opcode, uint8_t sub_opcode) {
  if (!ok_) [[unlikely]] return;
  buffer_[wrap(start_ + packet_)] |= uint32_t{opcode} | uint32_t{sub_opcode} << 8;
}

void AmdNavi2xSdmaWriter::address(const sp::PacketField& low, uint64_t value) {
  set(low, lo32(value));
  set_word(low.dword + 1u, hi32(value));
}

void AmdNavi2xSdmaWriter::nop(uint32_t words) {
  if (words == 0) return;
  if (!sp::nop::kHeaderCount.fits(words - 1u) || !begin(words)) [[unlikely]] {
    fail();
    return;
  }
  header(sp::kSdmaOpNop, 0);
  set(sp::nop::kHeaderCount, words - 1u);
}

void AmdNavi2xSdmaWriter::pad_ib() {
  const uint32_t pad = (kSdmaIbAlignWords - (count_ % kSdmaIbAlignWords)) % kSdmaIbAlignWords;
  nop(pad);
}

void AmdNavi2xSdmaWriter::pad_ring() {
  while (ok_ && (position() % kSdmaRingAlignWords) != 0) nop(1);
}

void AmdNavi2xSdmaWriter::indirect(uint64_t address_value, uint32_t size_words, uint32_t vmid, uint64_t csa_address, bool privileged) {
  namespace p = sp::indirect;
  if ((address_value & 31) != 0 || size_words == 0 || !p::kIbSizeIbSize.fits(size_words) || !p::kHeaderVmid.fits(vmid)) [[unlikely]] {
    fail();
    return;
  }
  nop((2u - position()) & 7u);
  if (!begin(p::kWords)) [[unlikely]] return;
  header(sp::kSdmaOpIndirect, 0);
  set(p::kHeaderVmid, vmid);
  set(p::kHeaderPriv, privileged ? 1 : 0);
  address(p::kBaseLoIbBase310, address_value);
  set(p::kIbSizeIbSize, size_words);
  address(p::kCsaAddrLoCsaAddr310, csa_address);
}

void AmdNavi2xSdmaWriter::gcr(uint64_t base, uint64_t limit, uint32_t control, uint32_t vmid) {
  namespace p = sp::gcr_req;
  if ((base & 127) != 0 || (limit & 127) != 0 || base >= kAddress48 || limit >= kAddress48 || control >= (1u << 19) ||
      !p::kPayload4Vmid.fits(vmid)) [[unlikely]] {
    fail();
    return;
  }
  if (!begin(p::kWords)) [[unlikely]] return;
  header(sp::kSdmaOpGcrReq, 0);
  set(p::kPayload1BaseVa317, lo32(base) >> 7);
  set(p::kPayload2BaseVa4732, hi32(base));
  set(p::kPayload2GcrControl150, control & 0xFFFFu);
  set(p::kPayload3GcrControl1816, control >> 16);
  set(p::kPayload3LimitVa317, lo32(limit) >> 7);
  set(p::kPayload4LimitVa4732, hi32(limit));
  set(p::kPayload4Vmid, vmid);
}

void AmdNavi2xSdmaWriter::hdp_flush(uint32_t instance, uint32_t done_word, uint32_t request_word, uint32_t sdma0_bit,
                                    uint32_t remap_flush_word) {
  if (instance > 3) [[unlikely]] {
    fail();
    return;
  }
  if (instance >= 2) {
    // 10.3: no bit in the NBIO flush registers for instances 2 and 3; the reference's generic HDP flush writes the remapped register.
    register_write(remap_flush_word, 0);
    return;
  }
  namespace p = sp::poll_regmem;
  const uint32_t bit = sdma0_bit << instance;
  if (done_word >= (1u << 30) || request_word >= (1u << 30) || sdma0_bit == 0 || bit == 0 || !begin(p::kWords)) [[unlikely]] {
    fail();
    return;
  }
  header(sp::kSdmaOpPollRegmem, 0);
  set(p::kHeaderHdpFlush, 1);
  set(p::kHeaderFunc, static_cast<uint32_t>(SdmaPollFunction::kEqual));
  set(p::kAddrLoAddr310, done_word << 2);
  set(p::kAddrHiAddr6332, request_word << 2);
  set(p::kValueValue, bit);
  set(p::kMaskMask, bit);
  set(p::kDw5Interval, kSdmaHdpPollInterval);
  set(p::kDw5RetryCount, kSdmaPollRetry);
}

void AmdNavi2xSdmaWriter::fence32(uint64_t address_value, uint32_t value) {
  namespace p = sp::fence;
  if ((address_value & 3) != 0 || !begin(p::kWords)) [[unlikely]] {
    fail();
    return;
  }
  header(sp::kSdmaOpFence, 0);
  set(p::kHeaderMtype, kSdmaFenceMtypeUc);
  if (policy_.valid) {
    set(sdma52::kFenceCpv, 1);
    set(sdma52::kFenceCp, policy_.write);
  }
  address(p::kAddrLoAddr310, address_value);
  set(p::kDataData, value);
}

void AmdNavi2xSdmaWriter::fence(uint64_t address_value, uint64_t sequence, bool wide, bool interrupt) {
  if ((!wide && sequence > 0xFFFFFFFFull) || (wide && (address_value & 7) != 0)) [[unlikely]] {
    fail();
    return;
  }
  fence32(address_value, lo32(sequence));
  if (wide) fence32(address_value + 4, hi32(sequence));
  if (interrupt) trap(0);
}

void AmdNavi2xSdmaWriter::trap(uint32_t context) {
  namespace p = sp::trap;
  if (!p::kIntContextIntContext.fits(context) || !begin(p::kWords)) [[unlikely]] {
    fail();
    return;
  }
  header(sp::kSdmaOpTrap, 0);
  set(p::kIntContextIntContext, context);
}

void AmdNavi2xSdmaWriter::poll_memory(uint64_t address_value, uint32_t reference, uint32_t mask, SdmaPollFunction function,
                                      uint32_t interval, uint32_t retry) {
  namespace p = sp::poll_regmem;
  if ((address_value & 3) != 0 || !p::kDw5Interval.fits(interval) || !p::kDw5RetryCount.fits(retry) || !begin(p::kWords)) [[unlikely]] {
    fail();
    return;
  }
  header(sp::kSdmaOpPollRegmem, 0);
  set(p::kHeaderMemPoll, 1);
  set(p::kHeaderFunc, static_cast<uint32_t>(function));
  if (policy_.valid) {
    set(sdma52::kPollCpv, 1);
    set(sdma52::kPollCp, policy_.read);
  }
  address(p::kAddrLoAddr310, address_value);
  set(p::kValueValue, reference);
  set(p::kMaskMask, mask);
  set(p::kDw5Interval, interval);
  set(p::kDw5RetryCount, retry);
}

void AmdNavi2xSdmaWriter::poll_register(uint32_t word, uint32_t reference, uint32_t mask, SdmaPollFunction function, uint32_t interval,
                                        uint32_t retry) {
  namespace p = sp::poll_regmem;
  if (word >= (1u << 30) || !p::kDw5Interval.fits(interval) || !p::kDw5RetryCount.fits(retry) || !begin(p::kWords)) [[unlikely]] {
    fail();
    return;
  }
  header(sp::kSdmaOpPollRegmem, 0);
  set(p::kHeaderFunc, static_cast<uint32_t>(function));
  set(p::kAddrLoAddr310, word << 2);
  set(p::kValueValue, reference);
  set(p::kMaskMask, mask);
  set(p::kDw5Interval, interval);
  set(p::kDw5RetryCount, retry);
}

void AmdNavi2xSdmaWriter::register_write(uint32_t word, uint32_t value) {
  namespace p = sp::srbm_write;
  if (!p::kAddrAddr.fits(word) || !begin(p::kWords)) [[unlikely]] {
    fail();
    return;
  }
  header(sp::kSdmaOpSrbmWrite, 0);
  set(p::kHeaderByteEn, kByteEnableAll);
  set(p::kAddrAddr, word);
  set(p::kDataData, value);
}

void AmdNavi2xSdmaWriter::vm_invalidation(uint32_t engine, uint32_t request, uint32_t vmid) {
  namespace p = sp::vm_invalidation;
  if (vmid > 15 || !p::kHeaderGfxEngId.fits(engine) || !begin(p::kWords)) [[unlikely]] {
    fail();
    return;
  }
  header(sp::kSdmaOpPollRegmem, sp::kSdmaSubopVmInvalidation);
  set(p::kHeaderGfxEngId, engine);
  set(p::kHeaderMmEngId, kSdmaNoMmEngine);
  set(p::kInvalidatereqInvalidatereq, request);
  set(p::kAddressrangeloAddressrangelo, 0xFFFFFFFFu);
  set(p::kAddressrangehiInvalidateack, 1u << vmid);
  set(p::kAddressrangehiAddressrangehi, 0x1F);
}

void AmdNavi2xSdmaWriter::vm_flush(uint32_t base_lo_word, uint32_t base_hi_word, uint64_t page_directory, uint32_t engine,
                                   uint32_t request, uint32_t vmid) {
  if (vmid > 15 || !sp::vm_invalidation::kHeaderGfxEngId.fits(engine)) [[unlikely]] {
    fail();
    return;
  }
  register_write(base_lo_word, lo32(page_directory));
  register_write(base_hi_word, hi32(page_directory));
  vm_invalidation(engine, request, vmid);
}

void AmdNavi2xSdmaWriter::write_linear(uint64_t address_value, ArrayView<const uint32_t> values) {
  namespace p = sp::write_untiled;
  const uint64_t n = values.size();
  if (n == 0 || (address_value & 3) != 0 || !p::kDw3Count.fits(n - 1) || n > 0xFFFFFFFFull - p::kData0Data0.dword) [[unlikely]] {
    fail();
    return;
  }
  if (!begin(p::kData0Data0.dword + static_cast<uint32_t>(n))) [[unlikely]] return;
  header(sp::kSdmaOpWrite, sp::kSdmaSubopWriteLinear);
  address(p::kDstAddrLoDstAddr310, address_value);
  set(p::kDw3Count, n - 1);
  if (policy_.valid) {
    set(sdma52::kWriteCpv, 1);
    set(sdma52::kWriteCp, policy_.write);
  }
  uint32_t at = p::kData0Data0.dword;
  for (uint32_t v : values) set_word(at++, v);
}

void AmdNavi2xSdmaWriter::fill(uint64_t address_value, uint32_t value, uint64_t bytes, SdmaFillLimit limit) {
  namespace p = sp::constant_fill;
  const uint64_t max = limit == SdmaFillLimit::kKernel ? kSdmaFillMaxBytesKernel : kSdmaFillMaxBytesLegacy;
  if (bytes == 0 || (bytes & 3) != 0 || bytes > max || (address_value & 3) != 0 || !begin(p::kWords)) [[unlikely]] {
    fail();
    return;
  }
  header(sp::kSdmaOpConstFill, 0);
  set(p::kHeaderFillsize, kSdmaFillSizeDword);
  if (policy_.valid) {
    set(sdma52::kFillCpv, 1);
    set(sdma52::kFillCp, policy_.write);
  }
  address(p::kDstAddrLoDstAddr310, address_value);
  set(p::kDataSrcData310, value);
  set(sdma52::kFillCount, bytes - 1);
}

void AmdNavi2xSdmaWriter::copy(uint64_t source, uint64_t destination, uint64_t bytes, bool tmz) {
  namespace p = sp::copy_linear;
  if (bytes == 0 || bytes > kSdmaCopyMaxBytes || !begin(p::kWords)) [[unlikely]] {
    fail();
    return;
  }
  header(sp::kSdmaOpCopy, sp::kSdmaSubopCopyLinear);
  set(p::kHeaderTmz, tmz ? 1 : 0);
  set(sdma52::kCopyLinearCount, bytes - 1);
  if (policy_.valid) {
    set(sdma52::kCopyLinearCpv, 1);
    set(sdma52::kCopyLinearSrcCp, policy_.read);
    set(sdma52::kCopyLinearDstCp, policy_.write);
  }
  address(p::kSrcAddrLoSrcAddr310, source);
  address(p::kDstAddrLoDstAddr310, destination);
}

uint64_t AmdNavi2xSdmaWriter::copy_range_packets(uint64_t source, uint64_t destination, uint64_t bytes) {
  if (bytes == 0) return 0;
  const bool aligned = ((source | destination) & 3) == 0;
  const uint64_t tail = aligned ? (bytes & 3) : 0;
  const uint64_t body = bytes - tail;
  return (body + kSdmaCopyMaxBytes - 1) / kSdmaCopyMaxBytes + (tail != 0 ? 1 : 0);
}

void AmdNavi2xSdmaWriter::copy_range(uint64_t source, uint64_t destination, uint64_t bytes, bool tmz) {
  if (bytes == 0 || source > ~uint64_t{0} - bytes || destination > ~uint64_t{0} - bytes) [[unlikely]] {
    fail();
    return;
  }
  const bool aligned = ((source | destination) & 3) == 0;
  const uint64_t tail = aligned ? (bytes & 3) : 0;
  uint64_t done = 0;
  const uint64_t body = bytes - tail;
  while (ok_ && done < body) {
    const uint64_t left = body - done;
    const uint64_t chunk = left < kSdmaCopyMaxBytes ? left : kSdmaCopyMaxBytes;
    copy(source + done, destination + done, chunk, tmz);
    done += chunk;
  }
  if (tail != 0) copy(source + body, destination + body, tail, tmz);
}

void AmdNavi2xSdmaWriter::timestamp(uint64_t address_value) {
  namespace p = sp::timestamp_get_global;
  if ((address_value & 7) != 0 || !begin(p::kWords)) [[unlikely]] {
    fail();
    return;
  }
  header(sp::kSdmaOpTimestamp, sp::kSdmaSubopTimestampGetGlobal);
  if (policy_.valid) {
    set(sdma52::kTimestampCpv, 1);
    set(sdma52::kTimestampCp, policy_.write);
  }
  set(p::kWriteAddrLoWriteAddr313, lo32(address_value) >> 3);
  set_word(p::kWriteAddrHiWriteAddr6332.dword, hi32(address_value));
}

void AmdNavi2xSdmaWriter::ptepde_generate(uint64_t table, uint64_t flags, uint64_t value, uint64_t increment, uint32_t count) {
  if ((table & 7) != 0 || count == 0 || !sdma52::kPtepdeGenCount.fits(count - 1u) || !begin(sdma52::kPtepdeGenWords)) [[unlikely]] {
    fail();
    return;
  }
  header(sp::kSdmaOpPtepde, sp::kSdmaSubopPtepdeGen);
  set_word(1, lo32(table));
  set_word(2, hi32(table));
  set_word(3, lo32(flags));
  set_word(4, hi32(flags));
  set_word(5, lo32(value));
  set_word(6, hi32(value));
  set_word(7, lo32(increment));
  set_word(8, hi32(increment));
  set(sdma52::kPtepdeGenCount, count - 1u);
}

}  // namespace hardware::amd_navi2x
