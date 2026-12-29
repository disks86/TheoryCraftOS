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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xLsdma.hpp"

namespace hardware::amd_navi3x {

namespace ls = reg::lsdma_6_0_0;

const char* lsdma_status_name(LsdmaStatus status) {
  switch (status) {
    case LsdmaStatus::kOk: return "ok";
    case LsdmaStatus::kBadConfig: return "bad configuration";
    case LsdmaStatus::kBadArgument: return "bad argument";
    case LsdmaStatus::kTimeout: return "timeout";
    case LsdmaStatus::kFault: return "fault";
    case LsdmaStatus::kNotApplicable: return "not applicable";
  }
  return "?";
}

AmdNavi3xLsdma::AmdNavi3xLsdma(driver::IRegisterSpace& mmio, ArrayView<const uint32_t> bases, amd_core::IpVersion version,
                               driver::ITimeSource& time)
    : mmio_(mmio), bases_(bases), version_(version), time_(time) {
  if (version.major != 6 || version.minor != 0 || version.revision > 3) [[unlikely]] return;
  const bool resolved = byte_of(ls::LsdmaPioStatus::kRegister, &status_) && byte_of(ls::LsdmaPioSrcAddrLo::kRegister, &src_lo_) &&
                        byte_of(ls::LsdmaPioSrcAddrHi::kRegister, &src_hi_) && byte_of(ls::LsdmaPioDstAddrLo::kRegister, &dst_lo_) &&
                        byte_of(ls::LsdmaPioDstAddrHi::kRegister, &dst_hi_) && byte_of(ls::LsdmaPioCommand::kRegister, &command_) &&
                        byte_of(ls::LsdmaPioConstfillData::kRegister, &fill_data_) && byte_of(ls::LsdmaPioControl::kRegister, &control_) &&
                        byte_of(ls::LsdmaMemPowerCtrl::kRegister, &power_);
  if (!resolved) [[unlikely]] return;
  config_ = LsdmaStatus::kOk;
}

bool AmdNavi3xLsdma::byte_of(reg::Reg r, uint64_t* out) const {
  uint32_t base = 0;
  if (!bases_.try_get(r.segment, &base)) [[unlikely]] return false;
  const uint64_t byte = (uint64_t{base} + r.index) * 4;
  if (byte > mmio_.length() || mmio_.length() - byte < 4) [[unlikely]] return false;
  *out = byte;
  return true;
}

bool AmdNavi3xLsdma::has_memory_power_gating() const {
  return version_.major == 6 && version_.minor == 0 && (version_.revision == 0 || version_.revision == 2);
}

LsdmaStatus AmdNavi3xLsdma::wait_done(uint32_t* status) {
  // 1 us steps up to the usec timeout; a device that fell off the bus reads all ones, which also has both done bits: the error bits catch it.
  uint32_t last = 0;
  const bool done = driver::IRegisterSpace::poll(time_, kLsdmaUsecTimeout, 1, [&] {
    last = mmio_.read32(status_);
    return (last & kLsdmaDone) == kLsdmaDone;
  });
  *status = last;
  if (!done) [[unlikely]] return LsdmaStatus::kTimeout;
  if ((last & kLsdmaErrors) != 0) [[unlikely]] return LsdmaStatus::kFault;
  return LsdmaStatus::kOk;
}

LsdmaStatus AmdNavi3xLsdma::run(uint64_t source, uint64_t destination, uint64_t bytes, bool fill, uint32_t pattern, LsdmaReport* report) {
  LsdmaReport local;
  LsdmaReport& out = report ? *report : local;
  out = LsdmaReport();
  if (config_ != LsdmaStatus::kOk) [[unlikely]] return config_;
  if (bytes == 0) return LsdmaStatus::kOk;
  // The last byte of each range must be addressable: end = start + bytes - 1 without wrapping.
  if ((!fill && bytes - 1 > ~source) || bytes - 1 > ~destination) [[unlikely]] return LsdmaStatus::kBadArgument;

  kernel::ScopedMutex hold(mutex_);
  if (fill) mmio_.write32(fill_data_, pattern);
  uint64_t done = 0;
  while (done < bytes) {
    const uint64_t left = bytes - done;
    const uint32_t piece = static_cast<uint32_t>(left < kLsdmaMaxPieceBytes ? left : kLsdmaMaxPieceBytes);
    if (!fill) {
      mmio_.write32(src_lo_, static_cast<uint32_t>(source + done));
      mmio_.write32(src_hi_, static_cast<uint32_t>((source + done) >> 32));
    }
    mmio_.write32(dst_lo_, static_cast<uint32_t>(destination + done));
    mmio_.write32(dst_hi_, static_cast<uint32_t>((destination + done) >> 32));
    mmio_.write32(control_, 0);
    using C = ls::LsdmaPioCommand;
    // Copy: every location, increment, overlap and fill bit 0 (13.2). Fill: CONSTANT_FILL only.
    const uint32_t command = static_cast<uint32_t>(C::kByteCount.place(piece)) | (fill ? static_cast<uint32_t>(C::kConstantFill.place(1)) : 0u);
    mmio_.write32(command_, command);
    ++out.pieces;
    const LsdmaStatus status = wait_done(&out.last_status);
    if (status != LsdmaStatus::kOk) [[unlikely]] return status;
    done += piece;
    out.bytes_done = done;
  }
  return LsdmaStatus::kOk;
}

LsdmaStatus AmdNavi3xLsdma::copy(uint64_t source, uint64_t destination, uint64_t bytes, LsdmaReport* report) {
  return run(source, destination, bytes, false, 0, report);
}

LsdmaStatus AmdNavi3xLsdma::fill(uint64_t destination, uint32_t pattern, uint64_t bytes, LsdmaReport* report) {
  return run(0, destination, bytes, true, pattern, report);
}

LsdmaStatus AmdNavi3xLsdma::set_memory_power_gating(bool enable) {
  if (config_ != LsdmaStatus::kOk) [[unlikely]] return config_;
  if (!has_memory_power_gating()) [[unlikely]] return LsdmaStatus::kNotApplicable;
  kernel::ScopedMutex hold(mutex_);
  using P = ls::LsdmaMemPowerCtrl;
  const uint32_t mask = static_cast<uint32_t>(P::kMemPowerCtrlEn.mask());
  const uint32_t cleared = mmio_.read32(power_) & ~mask;
  mmio_.write32(power_, cleared);
  mmio_.write32(power_, cleared | (enable ? mask : 0u));
  return LsdmaStatus::kOk;
}

}  // namespace hardware::amd_navi3x
