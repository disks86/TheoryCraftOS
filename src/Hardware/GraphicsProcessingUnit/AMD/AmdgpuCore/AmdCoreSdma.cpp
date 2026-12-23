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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSdma.hpp"

namespace hardware::amd_core {

namespace {
constexpr uint32_t kByteEnableAll = 0xF;
constexpr uint32_t kFillSizeDword = 2;
constexpr uint32_t lo32(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi32(uint64_t v) { return static_cast<uint32_t>(v >> 32); }
}  // namespace

Optional<SdmaVersion> sdma_version(IpVersion v) {
  switch (v.major) {
    case 2: return v.minor == 4 ? Optional<SdmaVersion>(SdmaVersion::k2_4) : Optional<SdmaVersion>();
    case 3: return SdmaVersion::k3_0;
    case 4: return SdmaVersion::k4;
    case 5: return SdmaVersion::k5;
    case 6: return SdmaVersion::k6;
    case 7: return v.minor == 0 ? SdmaVersion::k6 : (v.minor == 1 ? Optional<SdmaVersion>(SdmaVersion::k7_1) : Optional<SdmaVersion>());
    default: return {};
  }
}

const packet::SdmaLayout& sdma_layout(SdmaVersion version) {
  switch (version) {
    case SdmaVersion::k2_4: return packet::sdma_2_4::kLayout;
    case SdmaVersion::k3_0: return packet::sdma_3_0::kLayout;
    case SdmaVersion::k4: return packet::sdma_4::kLayout;
    case SdmaVersion::k5: return packet::sdma_5::kLayout;
    case SdmaVersion::k6: return packet::sdma_6::kLayout;
    case SdmaVersion::k7_1: break;
  }
  return packet::sdma_7_1::kLayout;
}

AmdCoreSdmaWriter::AmdCoreSdmaWriter(ArrayView<uint32_t> buffer, SdmaVersion version)
    : buffer_(buffer), layout_(&sdma_layout(version)),
      room_(buffer.size() > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<uint32_t>(buffer.size())), version_(version) {}

AmdCoreSdmaWriter::AmdCoreSdmaWriter(ArrayView<uint32_t> ring, uint32_t start, uint32_t room, SdmaVersion version)
    : buffer_(ring), layout_(&sdma_layout(version)), version_(version) {
  const uint64_t size = ring.size();
  if (size == 0 || size > 0x80000000ull || (size & (size - 1)) != 0 || room > size) [[unlikely]] {
    ok_ = false;
    return;
  }
  mask_ = static_cast<uint32_t>(size - 1);
  start_ = start & mask_;
  room_ = room;
}

uint64_t AmdCoreSdmaWriter::count_value(uint64_t n) const {
  const bool counts_units = version_ == SdmaVersion::k2_4 || version_ == SdmaVersion::k3_0;
  return counts_units ? n : n - 1;
}

bool AmdCoreSdmaWriter::reserve(uint32_t words) {
  if (!ok_ || words > room_ - count_) [[unlikely]] {
    ok_ = false;
    return false;
  }
  return true;
}

bool AmdCoreSdmaWriter::begin(uint32_t dwords) {
  if (dwords == 0 || !reserve(dwords)) [[unlikely]] {
    fail();
    return false;
  }
  packet_ = count_;
  packet_words_ = dwords;
  for (uint32_t i = 0; i < dwords; ++i) buffer_[wrap(start_ + count_ + i)] = 0;
  count_ += dwords;
  return true;
}

void AmdCoreSdmaWriter::set(const packet::SdmaField& field, uint32_t value) {
  if (!ok_ || !field.present() || field.dword >= packet_words_ || !field.fits(value)) [[unlikely]] {
    fail();
    return;
  }
  uint32_t& word = buffer_[wrap(start_ + packet_ + field.dword)];
  word = (word & ~field.mask()) | field.place(value);
}

void AmdCoreSdmaWriter::header(uint8_t opcode, uint8_t sub_opcode) {
  if (!ok_ || sub_opcode == 0xFF) [[unlikely]] {
    fail();
    return;
  }
  buffer_[wrap(start_ + packet_)] |= uint32_t{opcode} | uint32_t{sub_opcode} << 8;
}

void AmdCoreSdmaWriter::address(const packet::SdmaField& low, uint64_t value) {
  set(low, lo32(value));
  if (!ok_) [[unlikely]] return;
  if (low.dword + 1u >= packet_words_) [[unlikely]] {
    fail();
    return;
  }
  buffer_[wrap(start_ + packet_ + low.dword + 1)] = hi32(value);
}

void AmdCoreSdmaWriter::nop(uint32_t words) {
  if (words == 0) return;
  if (!layout_->nop_count.fits(words - 1) || !begin(words)) [[unlikely]] {
    fail();
    return;
  }
  header(layout_->op_nop, 0);
  set(layout_->nop_count, words - 1);
}

void AmdCoreSdmaWriter::indirect(uint64_t address_value, uint32_t size_words, uint32_t vmid, uint64_t csa_address, bool privileged) {
  const packet::SdmaLayout& l = *layout_;
  if ((address_value & 31) != 0 || size_words == 0 || !l.indirect_size.fits(size_words) || (privileged && !l.indirect_priv.present())) [[unlikely]] {
    fail();
    return;
  }
  nop((2u - position()) & 7u);
  if (!begin(kSdmaIndirectWords)) [[unlikely]] return;
  header(l.op_indirect, 0);
  set(l.indirect_vmid, vmid);
  if (privileged) set(l.indirect_priv, 1);
  address(l.indirect_base_lo, address_value);
  set(l.indirect_size, size_words);
  address(l.indirect_csa_lo, csa_address);
}

void AmdCoreSdmaWriter::fence32(uint64_t address_value, uint32_t value) {
  const packet::SdmaLayout& l = *layout_;
  if ((address_value & 3) != 0 || !begin(l.fence_data.dword + 1u)) [[unlikely]] {
    fail();
    return;
  }
  header(l.op_fence, 0);
  if (l.fence_mtype.present()) set(l.fence_mtype, kSdmaFenceMtypeUc);
  address(l.fence_addr_lo, address_value);
  set(l.fence_data, value);
}

void AmdCoreSdmaWriter::fence(uint64_t address_value, uint64_t sequence, bool wide, bool interrupt) {
  if ((!wide && sequence > 0xFFFFFFFFull) || (wide && (address_value & 7) != 0)) [[unlikely]] {
    fail();
    return;
  }
  fence32(address_value, lo32(sequence));
  if (wide) fence32(address_value + 4, hi32(sequence));
  if (interrupt) trap(0);
}

void AmdCoreSdmaWriter::trap(uint32_t context) {
  const packet::SdmaLayout& l = *layout_;
  if (!begin(l.trap_int_context.dword + 1u)) [[unlikely]] return;
  header(l.op_trap, 0);
  set(l.trap_int_context, context);
}

void AmdCoreSdmaWriter::poll_memory(uint64_t address_value, uint32_t reference, uint32_t mask, SdmaPollFunction function, uint32_t interval,
                                    uint32_t retry) {
  const packet::SdmaLayout& l = *layout_;
  if ((address_value & 3) != 0 || !begin(l.poll_interval.dword + 1u)) [[unlikely]] {
    fail();
    return;
  }
  header(l.op_poll_regmem, 0);
  set(l.poll_mem_poll, 1);
  set(l.poll_func, static_cast<uint32_t>(function));
  address(l.poll_addr_lo, address_value);
  set(l.poll_value, reference);
  set(l.poll_mask, mask);
  set(l.poll_interval, interval);
  set(l.poll_retry_count, retry);
}

void AmdCoreSdmaWriter::poll_register(uint32_t reg, uint32_t reference, uint32_t mask, SdmaPollFunction function, uint32_t interval,
                                      uint32_t retry) {
  const packet::SdmaLayout& l = *layout_;
  if (reg >= (1u << 30) || !begin(l.poll_interval.dword + 1u)) [[unlikely]] {
    fail();
    return;
  }
  header(l.op_poll_regmem, 0);
  set(l.poll_func, static_cast<uint32_t>(function));
  set(l.poll_addr_lo, reg << 2);
  set(l.poll_value, reference);
  set(l.poll_mask, mask);
  set(l.poll_interval, interval);
  set(l.poll_retry_count, retry);
}

void AmdCoreSdmaWriter::hdp_flush(uint32_t done_reg, uint32_t request_reg, uint32_t engine_bit) {
  const packet::SdmaLayout& l = *layout_;
  if (done_reg >= (1u << 30) || request_reg >= (1u << 30) || !begin(l.poll_interval.dword + 1u)) [[unlikely]] {
    fail();
    return;
  }
  header(l.op_poll_regmem, 0);
  set(l.poll_hdp_flush, 1);
  set(l.poll_func, static_cast<uint32_t>(SdmaPollFunction::kEqual));
  set(l.poll_addr_lo, done_reg << 2);
  if (!ok_) [[unlikely]] return;
  buffer_[wrap(start_ + packet_ + l.poll_addr_lo.dword + 1)] = request_reg << 2;
  set(l.poll_value, engine_bit);
  set(l.poll_mask, engine_bit);
  set(l.poll_interval, kSdmaHdpFlushInterval);
  set(l.poll_retry_count, kSdmaHdpFlushRetry);
}

void AmdCoreSdmaWriter::register_write(uint32_t reg, uint32_t value) {
  const packet::SdmaLayout& l = *layout_;
  if (!l.srbm_addr.fits(reg) || !begin(l.srbm_data.dword + 1u)) [[unlikely]] {
    fail();
    return;
  }
  header(l.op_srbm_write, 0);
  set(l.srbm_byte_en, kByteEnableAll);
  set(l.srbm_addr, reg);
  set(l.srbm_data, value);
}

void AmdCoreSdmaWriter::vm_invalidation(uint32_t engine, uint32_t request, uint32_t vmid) {
  const packet::SdmaLayout& l = *layout_;
  if (!l.vm_inv_req.present() || vmid > 15 || !begin(l.vm_inv_range_hi.dword + 1u)) [[unlikely]] {
    fail();
    return;
  }
  header(l.op_poll_regmem, l.sub_vm_invalidation);
  set(l.vm_inv_gfx_eng, engine);
  set(l.vm_inv_mm_eng, kSdmaNoMmEngine);
  set(l.vm_inv_req, request);
  set(l.vm_inv_range_lo, 0xFFFFFFFFu);
  set(l.vm_inv_ack, 1u << vmid);
  set(l.vm_inv_range_hi, 0x1F);
}

void AmdCoreSdmaWriter::write_linear(uint64_t address_value, ArrayView<const uint32_t> values) {
  const packet::SdmaLayout& l = *layout_;
  const uint64_t n = values.size();
  if (n == 0 || (address_value & 3) != 0 || !l.write_count.fits(count_value(n)) || n > 0xFFFF0000ull) [[unlikely]] {
    fail();
    return;
  }
  if (!begin(l.write_data0.dword + static_cast<uint32_t>(n))) [[unlikely]] return;
  header(l.op_write, l.sub_write_linear);
  address(l.write_dst_lo, address_value);
  set(l.write_count, static_cast<uint32_t>(count_value(n)));
  uint32_t at = l.write_data0.dword;
  for (uint32_t v : values) buffer_[wrap(start_ + packet_ + at++)] = v;
}

void AmdCoreSdmaWriter::fill(uint64_t address_value, uint32_t value, uint64_t bytes) {
  const packet::SdmaLayout& l = *layout_;
  if (bytes == 0 || (bytes & 3) != 0 || (address_value & 3) != 0 || !l.fill_count.fits(count_value(bytes)) ||
      !begin(l.fill_count.dword + 1u)) [[unlikely]] {
    fail();
    return;
  }
  header(l.op_const_fill, 0);
  set(l.fill_size, kFillSizeDword);
  address(l.fill_dst_lo, address_value);
  set(l.fill_data, value);
  set(l.fill_count, static_cast<uint32_t>(count_value(bytes)));
}

void AmdCoreSdmaWriter::copy(uint64_t source, uint64_t destination, uint64_t bytes, bool tmz) {
  const packet::SdmaLayout& l = *layout_;
  if (bytes == 0 || !l.copy_count.fits(count_value(bytes)) || (tmz && !l.copy_tmz.present()) || !begin(l.copy_dst_lo.dword + 2u)) [[unlikely]] {
    fail();
    return;
  }
  header(l.op_copy, l.sub_copy_linear);
  if (tmz) set(l.copy_tmz, 1);
  set(l.copy_count, static_cast<uint32_t>(count_value(bytes)));
  address(l.copy_src_lo, source);
  address(l.copy_dst_lo, destination);
}

void AmdCoreSdmaWriter::timestamp(uint64_t address_value) {
  const packet::SdmaLayout& l = *layout_;
  if ((address_value & 7) != 0 || !l.timestamp_addr_lo.present() || !begin(l.timestamp_addr_lo.dword + 2u)) [[unlikely]] {
    fail();
    return;
  }
  header(l.op_timestamp, l.sub_timestamp_get_global);
  set(l.timestamp_addr_lo, lo32(address_value) >> l.timestamp_addr_lo.shift);
  if (!ok_) [[unlikely]] return;
  buffer_[wrap(start_ + packet_ + l.timestamp_addr_lo.dword + 1)] = hi32(address_value);
}

}  // namespace hardware::amd_core
