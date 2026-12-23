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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDmaPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiPm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisterAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSdmaPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiVm.hpp"

namespace hardware::amd_si {
namespace {

namespace g6 = reg::gfx6;
namespace g7 = reg::gfx7;

// 10.8 header: command 31:28, b 26, t 23, s 22, count 19:0.
constexpr uint32_t kDmaCountMask = 0xFFFFF;
constexpr uint32_t kDmaFlagB = 1u << 26;
constexpr uint32_t kDmaFlagS = 1u << 22;
constexpr uint32_t dma_header(uint32_t command, uint32_t count, uint32_t flags = 0) {
  return command << 28 | flags | (count & kDmaCountMask);
}
// 9.3: the page-table generate packet: WRITE with bit 26 and bit 21 set.
constexpr uint32_t kDmaPteGenerateFlags = 1u << 26 | 1u << 21;
constexpr uint32_t kDmaIbVmidShift = 20;
constexpr uint32_t kDmaIbLengthShift = 12;
constexpr uint32_t kDmaSrbmByteEnables = 0xFu << 16;
constexpr uint32_t kDmaFillHighShift = 16;

// 10.9 header from the generated companion fields.
constexpr uint32_t sdma_header(uint32_t opcode, uint32_t sub_opcode = 0) {
  return sdma::nop::kOp.place(opcode) | sdma::nop::kSubOp.place(sub_opcode);
}
constexpr uint32_t kSdmaFillDword = 2;   // 10.9: fill element size 2 = dword fill
constexpr uint32_t kSdmaPollWriteWaitWrite = 1;

static_assert(g6::kDmaPacketWrite == 2 && g6::kDmaPacketCopy == 3 && g6::kDmaPacketIndirectBuffer == 4 && g6::kDmaPacketSemaphore == 5);
static_assert(g6::kDmaPacketFence == 6 && g6::kDmaPacketTrap == 7 && g6::kDmaPacketSrbmWrite == 9 && g6::kDmaPacketConstantFill == 0xD);
static_assert(g6::kDmaPacketNop == 0xF && kDmaNopGfx6 == g6::kDmaPacketNop << 28);
static_assert(g7::kSdmaOpcodeNop == 0 && g7::kSdmaOpcodeGeneratePtePde == 12 && g7::kSdmaOpcodeSrbmWrite == 14);
static_assert(sdma::copy_linear::kWords == 7 && sdma::write_untiled::kWords == 5 && sdma::indirect::kWords == 4);
static_assert(sdma::fence::kWords == 4 && sdma::trap::kWords == 1 && sdma::semaphore::kWords == 3 && sdma::srbm_write::kWords == 3);
static_assert(sdma::poll_regmem::kWords == 6 && sdma::constant_fill::kWords == 5 && sdma::cond_exe::kWords == 4);
static_assert(g6::kVmInvalidateRequest == g7::kVmInvalidateRequest && g6::kHdpMemCoherencyFlushCntl == g7::kHdpMemCoherencyFlushCntl);
static_assert(g6::kVmContext0PageTableBaseAddr == g7::kVmContext0PageTableBaseAddr);
static_assert(g6::kVmContext8PageTableBaseAddr == g7::kVmContext8PageTableBaseAddr);

constexpr uint32_t kRegisterLimit = 0x40000;   // a 16-bit dword index
constexpr uint32_t kPteBytes = 8;

uint32_t lo(uint64_t v) { return static_cast<uint32_t>(v); }
uint32_t hi(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

uint64_t pieces(uint64_t total, uint64_t per) { return (total + per - 1) / per; }

uint64_t copy_limit(Generation g) { return g == Generation::Gfx6 ? kDmaGfx6CopyMaxBytes : kSdmaCopyMaxBytes; }
uint64_t fill_limit(Generation g) { return g == Generation::Gfx6 ? kDmaGfx6FillMaxBytes : kSdmaFillMaxBytes; }
uint32_t pte_limit(Generation g) { return g == Generation::Gfx6 ? kDmaGfx6PteMaxEntries : kSdmaPteMaxEntries; }
uint32_t write_limit(Generation g) { return g == Generation::Gfx6 ? kDmaGfx6WriteMaxWords : kSdmaWriteMaxWords; }

}  // namespace

AmdSiDmaWriter::AmdSiDmaWriter(Generation generation, ArrayView<uint32_t> buffer)
    : generation_(generation), buffer_(buffer.size() > 0xFFFFFFFFu ? buffer.first(0xFFFFFFFFu) : buffer) {}

void AmdSiDmaWriter::reset() {
  position_ = 0;
  ok_ = true;
}

uint64_t AmdSiDmaWriter::address_limit() const { return gfx6() ? kGfx6PacketAddressLimit : kGfx7PacketAddressLimit; }

bool AmdSiDmaWriter::room(uint64_t words) {
  if (!ok_) [[unlikely]] return false;
  if (words > remaining()) [[unlikely]] {
    ok_ = false;
    return false;
  }
  return true;
}

// `span` bytes from `address` must stay below the limit (span >= 1).
bool AmdSiDmaWriter::address_ok(uint64_t address, uint64_t alignment, uint64_t span) const {
  const uint64_t limit = address_limit();
  return (address & (alignment - 1)) == 0 && address < limit && span <= limit - address;
}

void AmdSiDmaWriter::raw(ArrayView<const uint32_t> words) {
  if (!room(words.size())) [[unlikely]] return;
  for (const uint32_t w : words) put(w);
}

void AmdSiDmaWriter::nop() {
  if (!room(1)) [[unlikely]] return;
  put(gfx6() ? kDmaNopGfx6 : kDmaNopGfx7);
}

void AmdSiDmaWriter::pad(uint32_t alignment) {
  if (alignment == 0 || (alignment & (alignment - 1)) != 0) [[unlikely]] {
    fail();
    return;
  }
  const uint32_t pad_words = (alignment - (position_ & (alignment - 1))) & (alignment - 1);
  if (!room(pad_words)) [[unlikely]] return;
  const uint32_t filler = gfx6() ? kDmaNopGfx6 : kDmaNopGfx7;
  for (uint32_t i = 0; i < pad_words; ++i) put(filler);
}

void AmdSiDmaWriter::write(uint64_t destination, ArrayView<const uint32_t> data) {
  const uint64_t count = data.size();
  if (count == 0 || count > write_limit(generation_) || !address_ok(destination, 4, count * 4)) [[unlikely]] {
    fail();
    return;
  }
  if (gfx6()) {
    if (!room(3 + count)) [[unlikely]] return;
    put(dma_header(g6::kDmaPacketWrite, static_cast<uint32_t>(count)));
    put(lo(destination) & 0xFFFFFFFCu);
    put(hi(destination) & 0xFF);
  } else {
    namespace w = sdma::write_untiled;
    if (!room(4 + count)) [[unlikely]] return;
    put(sdma_header(g7::kSdmaOpcodeWrite, g7::kSdmaOpcodeWrite_SdmaWriteSubOpcodeLinear));
    put(lo(destination));
    put(hi(destination));
    put(w::kCount.place(count));
  }
  for (const uint32_t v : data) put(v);
}

void AmdSiDmaWriter::copy_packet(uint64_t destination, uint64_t source, uint32_t bytes) {
  if (bytes == 0 || bytes > copy_limit(generation_) || !address_ok(destination, 1, bytes) || !address_ok(source, 1, bytes)) [[unlikely]] {
    fail();
    return;
  }
  if (gfx6()) {
    if (!room(5)) [[unlikely]] return;
    const bool words = ((destination | source | bytes) & 3) == 0;
    if (words) {
      put(dma_header(g6::kDmaPacketCopy, bytes / 4));
      put(lo(destination) & 0xFFFFFFFCu);
      put(lo(source) & 0xFFFFFFFCu);
    } else {
      put(dma_header(g6::kDmaPacketCopy, bytes, kDmaFlagB));
      put(lo(destination));
      put(lo(source));
    }
    put(hi(destination) & 0xFF);
    put(hi(source) & 0xFF);
    return;
  }
  namespace c = sdma::copy_linear;
  if (!room(c::kWords)) [[unlikely]] return;
  put(sdma_header(g7::kSdmaOpcodeCopy, g7::kSdmaOpcodeCopy_SdmaCopySubOpcodeLinear));
  put(c::kCount.place(bytes));
  put(0);   // word 2: no endian swap (10.9)
  put(lo(source));
  put(hi(source));
  put(lo(destination));
  put(hi(destination));
}

void AmdSiDmaWriter::fill_packet(uint64_t destination, uint32_t value, uint32_t bytes) {
  if (bytes == 0 || (bytes & 3) != 0 || bytes > fill_limit(generation_) || !address_ok(destination, 4, bytes)) [[unlikely]] {
    fail();
    return;
  }
  if (gfx6()) {
    if (!room(4)) [[unlikely]] return;
    put(dma_header(g6::kDmaPacketConstantFill, bytes / 4));
    put(lo(destination) & 0xFFFFFFFCu);
    put(value);
    put((hi(destination) & 0xFF) << kDmaFillHighShift);
    return;
  }
  namespace f = sdma::constant_fill;
  if (!room(f::kWords)) [[unlikely]] return;
  put(sdma_header(g7::kSdmaOpcodeConstantFill) | f::kFillsize.place(kSdmaFillDword));
  put(lo(destination));
  put(hi(destination));
  put(value);
  put(f::kCount.place(bytes));
}

void AmdSiDmaWriter::indirect_buffer(uint64_t address, uint32_t words, uint32_t vmid) {
  if (words == 0 || words > kDmaIbMaxWords || vmid > 15 || !address_ok(address, 32, uint64_t{words} * 4)) [[unlikely]] {
    fail();
    return;
  }
  // The packet must end on an 8-word boundary: GFX6's is 3 words long, so it starts at 5 mod 8; GFX7's 4 words start at 4 mod 8.
  const uint32_t start = gfx6() ? 5 : 4;
  const uint32_t pad_words = (start - (position_ & 7)) & 7;
  if (!room(uint64_t{pad_words} + (gfx6() ? 3 : 4))) [[unlikely]] return;
  const uint32_t filler = gfx6() ? kDmaNopGfx6 : kDmaNopGfx7;
  for (uint32_t i = 0; i < pad_words; ++i) put(filler);
  if (gfx6()) {
    put(g6::kDmaPacketIndirectBuffer << 28 | vmid << kDmaIbVmidShift);
    put(lo(address) & 0xFFFFFFE0u);
    put(words << kDmaIbLengthShift | (hi(address) & 0xFF));
    return;
  }
  namespace ib = sdma::indirect;
  put(sdma_header(g7::kSdmaOpcodeIndirectBuffer) | ib::kVmid.place(vmid));
  put(lo(address) & 0xFFFFFFE0u);
  put(hi(address));
  put(ib::kIbSize.place(words));
}

void AmdSiDmaWriter::fence(uint64_t address, uint32_t sequence) {
  if (!address_ok(address, 4, 4) || !room(4)) [[unlikely]] {
    fail();
    return;
  }
  if (gfx6()) {
    put(dma_header(g6::kDmaPacketFence, 0));
    put(lo(address) & 0xFFFFFFFCu);
    put(hi(address) & 0xFF);
  } else {
    put(sdma_header(g7::kSdmaOpcodeFence));
    put(lo(address));
    put(hi(address));
  }
  put(sequence);
}

void AmdSiDmaWriter::trap() {
  if (!room(1)) [[unlikely]] return;
  put(gfx6() ? dma_header(g6::kDmaPacketTrap, 0) : sdma_header(g7::kSdmaOpcodeTrap));
}

void AmdSiDmaWriter::semaphore(uint64_t address, bool signal, bool write_one, bool mailbox) {
  const bool extras = write_one || mailbox;
  if ((gfx6() && extras) || !address_ok(address, gfx6() ? 4 : 8, 8) || !room(3)) [[unlikely]] {
    fail();
    return;
  }
  if (gfx6()) {
    put(dma_header(g6::kDmaPacketSemaphore, 0, signal ? kDmaFlagS : 0));
    put(lo(address) & 0xFFFFFFFCu);
    put(hi(address) & 0xFF);
    return;
  }
  namespace s = sdma::semaphore;
  put(sdma_header(g7::kSdmaOpcodeSemaphore) | s::kWriteOne.place(write_one) | s::kSignal.place(signal) | s::kMailbox.place(mailbox));
  put(lo(address) & 0xFFFFFFF8u);
  put(hi(address));
}

void AmdSiDmaWriter::srbm_write(uint32_t offset, uint32_t value) {
  if ((offset & 3) != 0 || offset >= kRegisterLimit || !room(3)) [[unlikely]] {
    fail();
    return;
  }
  if (gfx6()) {
    put(dma_header(g6::kDmaPacketSrbmWrite, 0));
    put(kDmaSrbmByteEnables | offset >> 2);
  } else {
    namespace s = sdma::srbm_write;
    put(sdma_header(g7::kSdmaOpcodeSrbmWrite) | s::kByteEn.place(0xF));
    put(s::kAddr.place(offset >> 2));
  }
  put(value);
}

void AmdSiDmaWriter::poll_reg_mem(const SdmaPollRegMem& poll) {
  namespace p = sdma::poll_regmem;
  const bool bad_register = !poll.memory && ((poll.address & 3) != 0 || poll.address >= kRegisterLimit);
  const bool bad_memory = poll.memory && (!address_ok(poll.address, 4, 4) || poll.write_wait_write);
  const bool bad_second = (poll.second_register & 3) != 0 || poll.second_register >= kRegisterLimit ||
                          (!poll.write_wait_write && poll.second_register != 0);
  const bool bad_fields = static_cast<uint32_t>(poll.function) > 6 || !p::kRetryCount.fits(poll.retry_count) || !p::kInterval.fits(poll.interval);
  if (gfx6() || bad_register || bad_memory || bad_second || bad_fields || !room(p::kWords)) [[unlikely]] {
    fail();
    return;
  }
  put(sdma_header(g7::kSdmaOpcodePollRegMem) | p::kHdpFlush.place(poll.write_wait_write ? kSdmaPollWriteWaitWrite : 0) |
      p::kFunc.place(static_cast<uint32_t>(poll.function)) | p::kMemPoll.place(poll.memory));
  if (poll.memory) {
    put(lo(poll.address));
    put(hi(poll.address));
  } else {
    put(static_cast<uint32_t>(poll.address) >> 2);
    put(poll.second_register >> 2);
  }
  put(poll.reference);
  put(poll.mask);
  put(p::kRetryCount.place(poll.retry_count) | p::kInterval.place(poll.interval));
}

void AmdSiDmaWriter::cond_exec(uint64_t address, uint32_t count) {
  namespace c = sdma::cond_exe;
  if (gfx6() || count == 0 || !c::kExecCount.fits(count) || !address_ok(address, 4, 4) || !room(c::kWords)) [[unlikely]] {
    fail();
    return;
  }
  put(sdma_header(g7::kSdmaOpcodeCondExec));
  put(lo(address));
  put(hi(address));
  put(c::kExecCount.place(count));
}

void AmdSiDmaWriter::timestamp(SdmaTimestamp kind, uint64_t address_or_value) {
  const bool get = kind != SdmaTimestamp::SetLocal;
  if (gfx6() || static_cast<uint32_t>(kind) > 2 || (get && !address_ok(address_or_value, 8, 8)) || !room(3)) [[unlikely]] {
    fail();
    return;
  }
  put(sdma_header(g7::kSdmaOpcodeTimestamp, static_cast<uint32_t>(kind)));
  if (get) {
    put(sdma::timestamp_get::kWriteAddr313.place(address_or_value >> 3));
  } else {
    put(lo(address_or_value));
  }
  put(hi(address_or_value));
}

void AmdSiDmaWriter::generate_ptes_packet(uint64_t destination, uint32_t count, uint64_t value, uint64_t increment, uint64_t flags) {
  if (count == 0 || count > pte_limit(generation_) || !address_ok(destination, kPteBytes, uint64_t{count} * kPteBytes) ||
      hi(increment) != 0 || hi(flags) != 0 || !room(gfx6() ? 9 : 10)) [[unlikely]] {
    fail();
    return;
  }
  if (gfx6()) {
    put(dma_header(g6::kDmaPacketWrite, count * 2, kDmaPteGenerateFlags));
    put(lo(destination));
    put(hi(destination) & 0xFF);
  } else {
    put(sdma_header(g7::kSdmaOpcodeGeneratePtePde));
    put(lo(destination));
    put(hi(destination));
  }
  put(lo(flags));
  put(0);
  put(lo(value));
  put(hi(value));
  put(lo(increment));
  put(0);
  if (!gfx6()) put(count);
}

void AmdSiDmaWriter::copy(uint64_t destination, uint64_t source, uint64_t bytes) {
  if (bytes == 0) return;
  if (!address_ok(destination, 1, bytes) || !address_ok(source, 1, bytes)) [[unlikely]] {
    fail();
    return;
  }
  const uint64_t limit = copy_limit(generation_);
  const uint64_t words = copy_packets(generation_, bytes) * (gfx6() ? uint64_t{5} : uint64_t{7});
  if (!room(words)) [[unlikely]] return;
  for (uint64_t done = 0; done < bytes;) {
    const uint64_t left = bytes - done;
    const uint32_t chunk = static_cast<uint32_t>(left < limit ? left : limit);
    copy_packet(destination + done, source + done, chunk);
    done += chunk;
  }
}

void AmdSiDmaWriter::fill(uint64_t destination, uint32_t value, uint64_t bytes) {
  if (bytes == 0) return;
  if ((bytes & 3) != 0 || !address_ok(destination, 4, bytes)) [[unlikely]] {
    fail();
    return;
  }
  const uint64_t limit = fill_limit(generation_);
  if (!room(fill_packets(generation_, bytes) * (gfx6() ? uint64_t{4} : uint64_t{5}))) [[unlikely]] return;
  for (uint64_t done = 0; done < bytes;) {
    const uint64_t left = bytes - done;
    const uint32_t chunk = static_cast<uint32_t>(left < limit ? left : limit);
    fill_packet(destination + done, value, chunk);
    done += chunk;
  }
}

void AmdSiDmaWriter::write_words(uint64_t destination, ArrayView<const uint32_t> data) {
  if (data.empty()) return;
  const uint64_t count = data.size();
  if (!address_ok(destination, 4, count * 4)) [[unlikely]] {
    fail();
    return;
  }
  const uint32_t limit = write_limit(generation_);
  const uint64_t packets = pieces(count, limit);
  if (!room(count + packets * (gfx6() ? 3 : 4))) [[unlikely]] return;
  for (uint64_t done = 0; done < count;) {
    const uint64_t left = count - done;
    const uint64_t chunk = left < limit ? left : limit;
    write(destination + done * 4, data.subview(done, chunk));
    done += chunk;
  }
}

void AmdSiDmaWriter::hdp_flush(uint32_t engine) {
  if (engine > 1) [[unlikely]] {
    fail();
    return;
  }
  if (gfx6()) {
    srbm_write(g6::kHdpMemCoherencyFlushCntl, 1);
    return;
  }
  const uint32_t bit = 1u << hdp_flush_sdma_bit(engine);
  SdmaPollRegMem poll;
  poll.function = DmaPollFunction::Equal;
  poll.write_wait_write = true;
  poll.address = g7::kGpuHdpFlushDone;
  poll.second_register = g7::kGpuHdpFlushReq;
  poll.reference = bit;
  poll.mask = bit;
  poll.retry_count = 0xFFF;
  poll.interval = 10;
  poll_reg_mem(poll);
}

void AmdSiDmaWriter::fence_sequence(uint32_t engine, uint64_t address, uint32_t sequence, bool interrupt) {
  // FENCE 4, TRAP 1, HDP flush 3 (GFX6) or 6 (GFX7).
  if (engine > 1 || !address_ok(address, 4, 4)) [[unlikely]] {
    fail();
    return;
  }
  if (!room(4 + (interrupt ? 1 : 0) + (gfx6() ? 3 : 6))) [[unlikely]] return;
  fence(address, sequence);
  if (interrupt) trap();
  hdp_flush(engine);
}

void AmdSiDmaWriter::generate_ptes(uint64_t destination, uint64_t count, uint64_t address, uint64_t flags) {
  if (count == 0) return;
  // Every entry's address must fit the MC space and the destination range must be addressable.
  if ((address & 0xFFF) != 0 || count > kMcAddressLimit / kPageBytes || address > kMcAddressLimit - count * kPageBytes ||
      count > address_limit() / kPteBytes || !address_ok(destination, kPteBytes, count * kPteBytes) || hi(flags) != 0) [[unlikely]] {
    fail();
    return;
  }
  const uint32_t limit = pte_limit(generation_);
  if (!room(pte_packets(generation_, count) * (gfx6() ? uint64_t{9} : uint64_t{10}))) [[unlikely]] return;
  for (uint64_t done = 0; done < count;) {
    const uint64_t left = count - done;
    const uint32_t chunk = static_cast<uint32_t>(left < limit ? left : limit);
    generate_ptes_packet(destination + done * kPteBytes, chunk, address + done * kPageBytes, kPageBytes, flags);
    done += chunk;
  }
}

void AmdSiDmaWriter::write_ptes(uint64_t destination, ArrayView<const uint64_t> entries) {
  if (entries.empty()) return;
  const uint64_t count = entries.size();
  if ((destination & (kPteBytes - 1)) != 0 || count > address_limit() / kPteBytes || !address_ok(destination, kPteBytes, count * kPteBytes))
      [[unlikely]] {
    fail();
    return;
  }
  // Whole entries per packet: the word limit rounded down to an even number.
  const uint64_t per_packet = (write_limit(generation_) & ~1u) / 2;
  const uint64_t packets = pieces(count, per_packet);
  if (!room(count * 2 + packets * (gfx6() ? 3 : 4))) [[unlikely]] return;
  for (uint64_t done = 0; done < count;) {
    const uint64_t left = count - done;
    const uint64_t chunk = left < per_packet ? left : per_packet;
    const uint64_t dst = destination + done * kPteBytes;
    if (gfx6()) {
      put(dma_header(g6::kDmaPacketWrite, static_cast<uint32_t>(chunk * 2)));
      put(lo(dst) & 0xFFFFFFFCu);
      put(hi(dst) & 0xFF);
    } else {
      put(sdma_header(g7::kSdmaOpcodeWrite, g7::kSdmaOpcodeWrite_SdmaWriteSubOpcodeLinear));
      put(lo(dst));
      put(hi(dst));
      put(sdma::write_untiled::kCount.place(chunk * 2));
    }
    for (const uint64_t entry : entries.subview(done, chunk)) {
      put(lo(entry));
      put(hi(entry));
    }
    done += chunk;
  }
}

void AmdSiDmaWriter::copy_ptes(uint64_t destination, uint64_t source, uint64_t count) {
  if (count == 0) return;
  if (((destination | source) & (kPteBytes - 1)) != 0 || count > address_limit() / kPteBytes) [[unlikely]] {
    fail();
    return;
  }
  copy(destination, source, count * kPteBytes);
}

void AmdSiDmaWriter::vm_flush(uint32_t engine, uint32_t vmid, uint64_t directory, bool program_sh_mem) {
  if (engine > 1 || vmid == 0 || vmid > 15 || (directory & 0xFFF) != 0 || directory >= kMcAddressLimit) [[unlikely]] {
    fail();
    return;
  }
  const bool sh_mem = !gfx6() && program_sh_mem;
  // Base 3, SH_MEM 6 * 3, HDP flush 3 / 6, invalidate 3, GFX7 poll 6.
  const uint64_t words = 3 + (sh_mem ? 18 : 0) + (gfx6() ? 3 : 6) + 3 + (gfx6() ? 0 : 6);
  if (!room(words)) [[unlikely]] return;
  const uint32_t base_register = vmid < 8 ? g6::kVmContext0PageTableBaseAddr + 4 * vmid : g6::kVmContext8PageTableBaseAddr + 4 * (vmid - 8);
  srbm_write(base_register, static_cast<uint32_t>(directory >> 12));
  if (sh_mem) {
    srbm_write(g7::kSrbmGfxCntl, AmdSiRegisterAccess::srbm_value(0, 0, 0, vmid));
    srbm_write(g7::kShMemBases, 0);
    srbm_write(g7::kShMemConfig, 0);
    srbm_write(g7::kShMemApe1Base, 1);
    srbm_write(g7::kShMemApe1Limit, 0);
    srbm_write(g7::kSrbmGfxCntl, 0);
  }
  hdp_flush(engine);
  srbm_write(g6::kVmInvalidateRequest, 1u << vmid);
  if (!gfx6()) {
    SdmaPollRegMem poll;
    poll.function = DmaPollFunction::Always;
    poll.address = g7::kVmInvalidateRequest;
    poll.reference = 0;
    poll.mask = 0;
    poll.retry_count = 0xFFF;
    poll.interval = 10;
    poll_reg_mem(poll);
  }
}

uint32_t AmdSiDmaWriter::copy_packets(Generation generation, uint64_t bytes) {
  return static_cast<uint32_t>(pieces(bytes, copy_limit(generation)));
}
uint32_t AmdSiDmaWriter::fill_packets(Generation generation, uint64_t bytes) {
  return static_cast<uint32_t>(pieces(bytes, fill_limit(generation)));
}
uint32_t AmdSiDmaWriter::pte_packets(Generation generation, uint64_t count) {
  return static_cast<uint32_t>(pieces(count, pte_limit(generation)));
}

}  // namespace hardware::amd_si
