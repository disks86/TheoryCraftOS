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

#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcMemirq.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcAbi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcMessage.hpp"

namespace hardware::intel_uc {

const char* uc_memirq_status_name(UcMemirqStatus status) {
  switch (status) {
    case UcMemirqStatus::Ok: return "ok";
    case UcMemirqStatus::NotReady: return "not ready";
    case UcMemirqStatus::BadArgument: return "bad argument";
    case UcMemirqStatus::OutOfMemory: return "out of memory";
    case UcMemirqStatus::Transport: return "transport";
    case UcMemirqStatus::Refused: return "refused";
  }
  return "?";
}

bool uc_memirq_program_lrc(ArrayView<uint32_t> regs, const UcMemirqLrc& lrc) {
  const uint32_t end = lrc.msix ? kMemirqLrcEnd : kMemirqLrcEndNoMsix;
  if (regs.size() < end) [[unlikely]] return false;
  // RING_INT_*_RPT_PTR are 32-bit registers loaded with an immediate: the pages must lie below 4 GiB of the GGTT (the GGTT is that size).
  if ((lrc.status_ggtt | lrc.source_ggtt) >> 32) [[unlikely]] return false;
  regs[kMemirqLrcMaskDword + 0] = kMiLoadRegisterMem | kMiLriLrmCsMmio | kMiLrmUseGgtt;
  regs[kMemirqLrcMaskDword + 1] = kRingImr;
  regs[kMemirqLrcMaskDword + 2] = static_cast<uint32_t>(lrc.enable_ggtt);
  regs[kMemirqLrcMaskDword + 3] = static_cast<uint32_t>(lrc.enable_ggtt >> 32);
  regs[kMemirqLrcReportDword + 0] = uc_mi_lri_header(lrc.msix ? 3 : 2) | kMiLriLrmCsMmio | kMiLriForcePosted;
  regs[kMemirqLrcReportDword + 1] = kRingIntStatusRptPtr;
  regs[kMemirqLrcReportDword + 2] = static_cast<uint32_t>(lrc.status_ggtt);
  regs[kMemirqLrcReportDword + 3] = kRingIntSrcRptPtr;
  regs[kMemirqLrcReportDword + 4] = static_cast<uint32_t>(lrc.source_ggtt);
  if (lrc.msix) {
    regs[kMemirqLrcVectorDword + 0] = kCsIntVec;
    regs[kMemirqLrcVectorDword + 1] = uint32_t{lrc.vector} << 16 | lrc.vector;
  }
  return true;
}

UcMemirqStatus UcMemirq::init(uint32_t pages, uint64_t floor, uint64_t top) {
  release();
  if (pages == 0 || pages > kMemirqMaxPages) [[unlikely]] return UcMemirqStatus::BadArgument;
  // System memory, uncached for the device (7.1): the GGTT owner maps System blocks that way for the GuC.
  if (!block_.allocate(ggtt_, uint64_t{pages} * kMemirqPageBytes, UcMemoryPlace::System, floor, top)) [[unlikely]] return UcMemirqStatus::OutOfMemory;
  words_ = UcSharedDwords(block_.cpu().first(uint64_t{pages} * kMemirqPageBytes));
  if (!words_.valid()) [[unlikely]] {
    block_.release();
    return UcMemirqStatus::OutOfMemory;
  }
  words_.fill(0, words_.count(), 0);   // (the GGTT owner zeroes blocks; the page must be zero whatever it gives)
  block_.cpu_wrote(words_.bytes());
  pages_ = pages;
  return UcMemirqStatus::Ok;
}

UcMemirqStatus UcMemirq::relocate(uint64_t floor, uint64_t top, bool* moved) {
  *moved = false;
  if (!block_.valid()) [[unlikely]] return UcMemirqStatus::NotReady;
  const uint64_t bytes = uint64_t{pages_} * kMemirqPageBytes;
  const bool inside = block_.ggtt() >= floor && block_.ggtt() < top && bytes <= top - block_.ggtt();
  if (inside) return UcMemirqStatus::Ok;
  const bool was_enabled = enabled();
  const UcMemirqStatus status = init(pages_, floor, top);
  if (status != UcMemirqStatus::Ok) [[unlikely]] return status;
  set_enabled(was_enabled);
  *moved = true;
  return UcMemirqStatus::Ok;
}

void UcMemirq::release() {
  words_ = UcSharedDwords();
  block_.release();
  pages_ = 0;
}

void UcMemirq::set_enabled(bool enabled) {
  if (!block_.valid()) [[unlikely]] return;
  const uint32_t index = kMemirqEnableOffset / 4;
  words_.store(index, enabled ? kMemirqEngineUserInterrupt : 0);
  UcSharedDwords::publish_fence();
  block_.cpu_wrote(words_.subview(index, 1).bytes());
}

bool UcMemirq::enabled() const { return block_.valid() && words_.load(kMemirqEnableOffset / 4) != 0; }

UcMemirqLrc UcMemirq::engine_lrc(uint32_t page, bool msix, uint16_t vector) const {
  UcMemirqLrc lrc;
  lrc.enable_ggtt = enable_ggtt();
  lrc.status_ggtt = status_ggtt(page);
  lrc.source_ggtt = source_ggtt(page);
  lrc.msix = msix;
  lrc.vector = vector;
  return lrc;
}

UcMemirqStatus UcMemirq::register_guc(UcMmioTransport& mmio, const UcPlatform& platform, UcMmioReply* reply) {
  if (!block_.valid()) [[unlikely]] return UcMemirqStatus::NotReady;
  const uint8_t unit = uc_memirq_guc_unit(platform);
  const struct {
    uint16_t key;
    uint64_t value;
  } keys[] = {{abi::kKlvSelfCfgMemirqSourceAddr, guc_source_ggtt(unit)}, {abi::kKlvSelfCfgMemirqStatusAddr, guc_status_ggtt(unit)}};
  for (const auto& klv : keys) {
    const uint32_t request[] = {hxg_request(HxgType::Request, abi::kActionHost2gucSelfCfg), klv_header(klv.key, 2),
                                static_cast<uint32_t>(klv.value), static_cast<uint32_t>(klv.value >> 32)};
    const UcMmioStatus sent = mmio.send(ArrayView<const uint32_t>(request, 4), reply);
    if (sent != UcMmioStatus::Ok) [[unlikely]] return UcMemirqStatus::Transport;
    if (reply->data0 != 1) [[unlikely]] return UcMemirqStatus::Refused;   // DATA0 = the number of keys taken
  }
  return UcMemirqStatus::Ok;
}

// --- 7.3

uint32_t UcMemirq::take_bytes(uint64_t index, uint32_t mask) { return words_.fetch_clear_bits(index, mask) & mask; }

void UcMemirq::count_unexpected(uint32_t bytes, uint32_t mask) {
  uint32_t odd = 0;
  for (uint32_t lane = 0; lane < 4; ++lane) {
    const uint32_t byte = bytes >> (8 * lane) & 0xFF;
    const bool in_mask = (mask >> (8 * lane) & 0xFF) != 0;
    odd += in_mask & (byte != 0) & (byte != kMemirqSet);
  }
  if (odd != 0) [[unlikely]] (void)__atomic_fetch_add(&unexpected_, odd, __ATOMIC_RELAXED);
}

bool UcMemirq::take_source(uint32_t page, uint8_t unit) {
  if (!slot_valid(page, unit)) [[unlikely]] return false;
  const uint64_t byte = uint64_t{page} * kMemirqPageBytes + kMemirqSourceOffset + unit;
  const uint32_t mask = 0xFFu << (8 * (byte & 3));
  const uint32_t taken = take_bytes(byte / 4, mask);
  if (taken == 0) return false;
  count_unexpected(taken, mask);
  UcSharedDwords::consume_fence();   // the status bytes were written before the source byte
  return true;
}

uint16_t UcMemirq::take_status(uint32_t page, uint8_t unit, uint16_t keep) {
  if (!slot_valid(page, unit)) [[unlikely]] return 0;
  const uint64_t first = (uint64_t{page} * kMemirqPageBytes + kMemirqStatusOffset + uint64_t{unit} * kMemirqStatusUnitBytes) / 4;
  block_.device_wrote(words_.subview(first, kMemirqStatusUnitBytes / 4).bytes());
  uint16_t vector = 0;
  for (uint32_t d = 0; d < kMemirqStatusUnitBytes / 4; ++d) {
    uint32_t clear = 0;
    for (uint32_t lane = 0; lane < 4; ++lane) clear |= (((keep >> (4 * d + lane)) & 1u) ^ 1u) * (0xFFu << (8 * lane));
    const uint32_t old = words_.fetch_clear_bits(first + d, clear);
    count_unexpected(old & clear, clear);
    for (uint32_t lane = 0; lane < 4; ++lane) vector = static_cast<uint16_t>(vector | uint32_t{(old >> (8 * lane) & 0xFF) != 0} << (4 * d + lane));
  }
  return vector;
}

void UcMemirq::clear_status(uint32_t page, uint8_t unit, uint16_t bits) {
  if (!slot_valid(page, unit)) [[unlikely]] return;
  const uint64_t first = (uint64_t{page} * kMemirqPageBytes + kMemirqStatusOffset + uint64_t{unit} * kMemirqStatusUnitBytes) / 4;
  for (uint32_t d = 0; d < kMemirqStatusUnitBytes / 4; ++d) {
    uint32_t clear = 0;
    for (uint32_t lane = 0; lane < 4; ++lane) clear |= ((bits >> (4 * d + lane)) & 1u) * (0xFFu << (8 * lane));
    if (clear == 0) continue;
    count_unexpected(take_bytes(first + d, clear), clear);
  }
}

bool UcMemirq::status_set(uint32_t page, uint8_t unit, uint8_t bit) const {
  if (!slot_valid(page, unit) || bit >= kMemirqStatusUnitBytes) [[unlikely]] return false;
  const uint64_t byte = uint64_t{page} * kMemirqPageBytes + kMemirqStatusOffset + uint64_t{unit} * kMemirqStatusUnitBytes + bit;
  return (words_.load(byte / 4) >> (8 * (byte & 3)) & 0xFF) != 0;
}

uint32_t UcMemirq::handle_engines(uint32_t page, uint64_t units, IUcMemirqEngines& sink) {
  if (!block_.valid() || page >= pages_) [[unlikely]] return 0;
  const uint64_t source_first = (uint64_t{page} * kMemirqPageBytes + kMemirqSourceOffset) / 4;
  block_.device_wrote(words_.subview(source_first, kMemirqUnits / 4).bytes());
  uint32_t fired = 0;
  while (units != 0) {
    const uint8_t unit = static_cast<uint8_t>(__builtin_ctzll(units));
    units &= units - 1;
    if (unit >= kMemirqUnits) [[unlikely]] break;
    if (!take_source(page, unit)) continue;
    ++fired;
    sink.on_engine_interrupt(page, unit, take_status(page, unit, 0));
  }
  return fired;
}

bool UcMemirq::take_guc(const UcPlatform& platform, uint16_t* vector) {
  const uint8_t unit = uc_memirq_guc_unit(platform);
  if (!take_source(0, unit)) return false;
  // Software interrupt 0 stays set until the handler consumed it (guc_handled), so that a pending migration is never lost.
  *vector = static_cast<uint16_t>(take_status(0, unit, kGucIntrVfMigrated) | kGucIntrGuc2Host);
  return true;
}

void UcMemirq::guc_handled(const UcPlatform& platform, uint16_t vector) {
  if (vector & kGucIntrVfMigrated) clear_status(0, uc_memirq_guc_unit(platform), kGucIntrVfMigrated);
}

bool UcMemirq::guc_migration_pending(const UcPlatform& platform) const {
  return status_set(0, uc_memirq_guc_unit(platform), 0);   // software interrupt 0 is status byte 0
}

}  // namespace hardware::intel_uc
