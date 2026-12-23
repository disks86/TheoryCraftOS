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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklCrc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklTranscoder.hpp"

namespace hardware::intel_display_skl {

namespace {
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint8_t kSourceCodes[] = {0, 2, 6, 7, 5, 3, 1, 4};   // plane 1..7, pipe output
// VGA (12.16.9).
constexpr uint32_t kSnbGmchCtrl = 0x50, kVgaDisable = 1u << 1;
constexpr uint32_t kPciCommand = 0x04, kPciCommandIo = 1u;
constexpr uint32_t kSeqIndex = 0x3C4, kSeqData = 0x3C5, kSrClockingMode = 0x01, kScreenOff = 1u << 5;
constexpr uint32_t kMiscOutRead = 0x3CC, kMiscOutWrite = 0x3C2, kMiscMemoryEnable = 1u << 1, kMiscColorAddressing = 1u;
constexpr uint64_t kVgaSettleUs = 300;
}  // namespace

uint32_t crc_source_code(CrcSource source) { return uint32_t(source) < 8 ? kSourceCodes[uint32_t(source)] : 4u; }

const char* crc_status_name(CrcStatus status) {
  switch (status) {
    case CrcStatus::Ok: return "ok";
    case CrcStatus::NoSuchPipe: return "no such pipe";
    case CrcStatus::NoSuchPlane: return "no such plane on the pipe";
    case CrcStatus::DeviceNotAnswering: return "device not answering";
  }
  return "?";
}

const char* vga_status_name(VgaStatus status) {
  switch (status) {
    case VgaStatus::Ok: return "ok";
    case VgaStatus::DecodeOff: return "legacy VGA decode off";
    case VgaStatus::NoLegacyIo: return "legacy VGA I/O not reachable";
    case VgaStatus::DeviceNotAnswering: return "device not answering";
  }
  return "?";
}

CrcStatus IntelDisplaySklCrc::start(uint8_t pipe, CrcSource source) {
  if (!info_.has_pipe(pipe)) [[unlikely]] return CrcStatus::NoSuchPipe;
  if (source != CrcSource::PipeOutput && uint32_t(source) >= info_.planes_per_pipe[pipe]) [[unlikely]] return CrcStatus::NoSuchPlane;
  const uint32_t ctl = trans_reg(kCtl, pipe);
  if (r_.read32(ctl) == kAllOnes) [[unlikely]] return CrcStatus::DeviceNotAnswering;
  __atomic_store_n(&skip_[pipe], kSkipResults, __ATOMIC_RELAXED);
  __atomic_store_n(&running_[pipe], true, __ATOMIC_RELEASE);
  r_.write32(ctl, kCtlEnable | (crc_source_code(source) << 28));
  return CrcStatus::Ok;
}

void IntelDisplaySklCrc::stop(uint8_t pipe) {
  if (!info_.has_pipe(pipe)) [[unlikely]] return;
  r_.write32(trans_reg(kCtl, pipe), 0);
  (void)r_.read32(trans_reg(kCtl, pipe));   // post the write before results are dropped
  __atomic_store_n(&running_[pipe], false, __ATOMIC_RELEASE);
}

void IntelDisplaySklCrc::set_expected(uint8_t pipe, uint32_t value) {
  if (!info_.has_pipe(pipe)) [[unlikely]] return;
  r_.write32(trans_reg(kExpected, pipe), value);
}

bool IntelDisplaySklCrc::done(uint8_t pipe, uint32_t* crc) {
  if (pipe >= 4 || !__atomic_load_n(&running_[pipe], __ATOMIC_ACQUIRE)) return false;
  const uint32_t value = r_.read32(trans_reg(kResult, pipe));
  // Count down the invalid results; a CAS so that a start() in between (which resets the count) is not undone.
  uint32_t left = __atomic_load_n(&skip_[pipe], __ATOMIC_RELAXED);
  while (left != 0) {
    if (__atomic_compare_exchange_n(&skip_[pipe], &left, left - 1u, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) return false;
  }
  *crc = value;
  return true;
}

VgaStatus disable_vga_plane(driver::IRegisterSpace& mmio, driver::ITimeSource& time, const DisplayInfo& info, const VgaAccess& a) {
  VgaStatus status = VgaStatus::Ok;
  const bool decode_off = a.host_bridge_config != nullptr && (a.host_bridge_config->read16(kSnbGmchCtrl) & kVgaDisable) != 0;
  const bool reachable = a.io != nullptr && (!info.discrete || a.legacy_io_owned);
  if (decode_off) {
    status = VgaStatus::DecodeOff;
  } else if (!reachable) {
    status = VgaStatus::NoLegacyIo;
  } else {
    // 2. I/O decode on for the sequence (integrated parts).
    uint16_t command = 0;
    const bool toggle = !info.discrete && a.gpu_config != nullptr;
    if (toggle) {
      command = a.gpu_config->read16(kPciCommand);
      if ((command & kPciCommandIo) == 0) a.gpu_config->write16(kPciCommand, uint16_t(command | kPciCommandIo));
    }
    // 3. Screen off through the sequencer clocking mode register.
    a.io->write8(kSeqIndex, kSrClockingMode);
    a.io->write8(kSeqData, uint8_t(a.io->read8(kSeqData) | kScreenOff));
    // 4. Memory access and colour addressing off in the miscellaneous output register.
    a.io->write8(kMiscOutWrite, uint8_t(a.io->read8(kMiscOutRead) & ~(kMiscMemoryEnable | kMiscColorAddressing)));
    if (toggle && (command & kPciCommandIo) == 0) a.gpu_config->write16(kPciCommand, command);
    time.delay_us(kVgaSettleUs);
  }
  // 5.
  mmio.write32(kCpuVgaCntrl, kVgaDispDisable);
  if (mmio.read32(kCpuVgaCntrl) == kAllOnes) [[unlikely]] return VgaStatus::DeviceNotAnswering;
  return status;
}

}  // namespace hardware::intel_display_skl
