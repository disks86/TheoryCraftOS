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

#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdPsp13.hpp"
#include "Kernel/Interrupts.hpp"

namespace hardware {

namespace {
constexpr uint64_t kRegisterWaitUs = 500000;     // psp_wait_for: adev->usec_timeout (100 ms) in amdgpu; more here, the cost of a slow PSP is only time
constexpr uint64_t kCommandWaitUs = 5000000;     // psp_cmd_submit_buf: psp_timeout (20000) polls of 150 to 300 us
constexpr uint64_t kRingSettleUs = 20000;        // "there might be handshake issue with hardware which needs delay": mdelay(20)
constexpr uint64_t kTmrAlignment = 1u << 20;     // PSP_TMR_ALIGNMENT
constexpr uint32_t kRingTypeKm = 2;              // PSP_RING_TYPE__KM
constexpr uint32_t kTmrVirtualAndPhysical = 1u << 1;   // cmd_setup_tmr.bitfield.virt_phy_addr

uint32_t low(uint64_t v) { return static_cast<uint32_t>(v); }
uint32_t high(uint64_t v) { return static_cast<uint32_t>(v >> 32); }
}  // namespace

const char* amd_psp_error_name(AmdPspError error) {
  switch (error) {
    case AmdPspError::None: return "none";
    case AmdPspError::NotReady: return "the trusted OS is not ready";
    case AmdPspError::RingRefused: return "the ring was refused";
    case AmdPspError::NoMemory: return "no room in video memory";
    case AmdPspError::Timeout: return "no answer";
    case AmdPspError::Status: return "the PSP refused the command";
    case AmdPspError::BadFirmware: return "bad firmware image";
    case AmdPspError::BadState: return "wrong order";
  }
  return "?";
}

void AmdPsp13::delay(uint64_t us) {
  if (clock_) {
    const uint64_t start = clock_->now_us();
    while (clock_->now_us() - start < us) kernel::cpu_relax();
    return;
  }
  for (uint64_t i = 0; i < us; ++i) (void)reg(kC2pmsg81);   // (about a microsecond a read over PCI Express)
}

bool AmdPsp13::wait_register(uint32_t offset, uint32_t mask, uint32_t value, uint64_t us) {
  const uint64_t start = clock_ ? clock_->now_us() : 0;
  for (uint64_t polls = 0;; ++polls) {
    if ((reg(offset) & mask) == value) return true;
    const uint64_t spent = clock_ ? clock_->now_us() - start : polls;
    if (spent >= us) [[unlikely]] return false;
  }
}

bool AmdPsp13::trusted_os_alive() { return reg(kC2pmsg81) != 0; }

AmdPspError AmdPsp13::start() {
  if (running_) [[unlikely]] return AmdPspError::BadState;
  if (!trusted_os_alive()) [[unlikely]] return AmdPspError::NotReady;
  if (!ring_.valid()) {   // (kept across a stop and a start: the PSP is given the same memory again)
    ring_ = memory_.allocate(kRingBytes, 4096);
    command_ = memory_.allocate(4096, 4096);
    fence_ = memory_.allocate(4096, 4096);
    firmware_ = memory_.allocate(kFirmwareBufferBytes, kFirmwareBufferBytes);   // psp_sw_init: 1 MiB, aligned to 1 MiB
    if (!ring_.valid() || !command_.valid() || !fence_.valid() || !firmware_.valid()) [[unlikely]] return AmdPspError::NoMemory;
  }
  memory_.fill(ring_, 0, ring_.bytes, 0);
  memory_.fill(fence_, 0, fence_.bytes, 0);
  fence_value_ = 0;
  // psp_v13_0_ring_create: wait for the trusted OS (bit 31 with no status), give it the ring, the command, then wait for the answer.
  if (!wait_register(kC2pmsg64, kResponseFlag | kStatusMask, kResponseFlag, kRegisterWaitUs)) [[unlikely]] return AmdPspError::NotReady;
  set_reg(kC2pmsg69, low(ring_.mc));
  set_reg(kC2pmsg70, high(ring_.mc));
  set_reg(kC2pmsg71, kRingBytes);
  set_reg(kC2pmsg64, kRingTypeKm << 16);
  delay(kRingSettleUs);
  if (!wait_register(kC2pmsg64, kResponseFlag, kResponseFlag, kRegisterWaitUs)) [[unlikely]] return AmdPspError::RingRefused;
  last_status_ = reg(kC2pmsg64) & kStatusMask;
  if (last_status_ != 0) [[unlikely]] return AmdPspError::RingRefused;
  running_ = true;
  return AmdPspError::None;
}

void AmdPsp13::stop() {
  if (!running_) return;
  set_reg(kC2pmsg64, kDestroyRings);
  delay(kRingSettleUs);
  (void)wait_register(kC2pmsg64, kResponseFlag, kResponseFlag, kRegisterWaitUs);
  running_ = false;
}

void AmdPsp13::prepare(uint32_t command) {
  memory_.fill(command_, 0, command_.bytes, 0);
  // buf_size and buf_version stay zero: amdgpu (psp_cmd_submit_buf) never sets them.
  memory_.write32(command_, kCmdId, command);
}

AmdPspError AmdPsp13::submit(uint32_t command) {
  if (!running_) [[unlikely]] return AmdPspError::BadState;
  last_command_ = command;
  last_status_ = 0;
  // psp_ring_cmd_submit: the write pointer (C2PMSG_67) counts dwords; the frame goes where it points, wrapping at the ring's end.
  constexpr uint32_t kRingDwords = kRingBytes / 4, kFrameDwords = kFrameBytes / 4;
  const uint32_t wptr = reg(kC2pmsg67) % kRingDwords;
  const uint64_t frame = uint64_t{wptr} * 4;
  if (frame > kRingBytes - kFrameBytes) [[unlikely]] return AmdPspError::BadState;   // (a pointer that is not on a frame: the PSP's, not ours)
  const uint32_t index = ++fence_value_;
  memory_.fill(ring_, frame, kFrameBytes, 0);
  memory_.write32(ring_, frame + 0, low(command_.mc));
  memory_.write32(ring_, frame + 4, high(command_.mc));
  memory_.write32(ring_, frame + 12, low(fence_.mc));
  memory_.write32(ring_, frame + 16, high(fence_.mc));
  memory_.write32(ring_, frame + 20, index);
  set_reg(kC2pmsg67, (wptr + kFrameDwords) % kRingDwords);
  const uint64_t start = clock_ ? clock_->now_us() : 0;
  for (uint64_t polls = 0; memory_.read32(fence_, 0) != index; ++polls) {
    const uint64_t spent = clock_ ? clock_->now_us() - start : polls;
    if (spent >= kCommandWaitUs) [[unlikely]] return AmdPspError::Timeout;
  }
  last_status_ = memory_.read32(command_, kResponseStatus);
  return last_status_ == 0 ? AmdPspError::None : AmdPspError::Status;
}

AmdPspError AmdPsp13::load_toc(ConstByteView toc, uint32_t* tmr_bytes) {
  if (toc.empty() || toc.size() > kFirmwareBufferBytes) [[unlikely]] return AmdPspError::BadFirmware;
  if (!running_) [[unlikely]] return AmdPspError::BadState;
  memory_.fill(firmware_, 0, firmware_.bytes, 0);   // psp_copy_fw: the buffer is cleared, then the image copied in
  memory_.write_bytes(firmware_, 0, toc);
  prepare(kCmdLoadToc);
  memory_.write32(command_, kCmdBody + 0, low(firmware_.mc));
  memory_.write32(command_, kCmdBody + 4, high(firmware_.mc));
  memory_.write32(command_, kCmdBody + 8, static_cast<uint32_t>(toc.size()));
  const AmdPspError e = submit(kCmdLoadToc);
  if (e == AmdPspError::None) *tmr_bytes = memory_.read32(command_, kResponseTmrSize);
  return e;
}

AmdPspError AmdPsp13::setup_tmr(uint32_t bytes) {
  if (bytes == 0) [[unlikely]] return AmdPspError::BadFirmware;
  if (!running_ || tmr_.valid()) [[unlikely]] return AmdPspError::BadState;
  // PSP_TMR_ALIGNMENT, as psp_tmr_init allocates it (its comment speaks of natural alignment, but the code asks for 1 MiB; Strix Halo wants 140 MiB).
  tmr_ = memory_.allocate(bytes, kTmrAlignment);
  if (!tmr_.valid()) [[unlikely]] return AmdPspError::NoMemory;
  prepare(kCmdSetupTmr);
  memory_.write32(command_, kCmdBody + 0, low(tmr_.mc));
  memory_.write32(command_, kCmdBody + 4, high(tmr_.mc));
  memory_.write32(command_, kCmdBody + 8, static_cast<uint32_t>(tmr_.bytes));
  memory_.write32(command_, kCmdBody + 12, kTmrVirtualAndPhysical);
  memory_.write32(command_, kCmdBody + 16, low(tmr_.physical));
  memory_.write32(command_, kCmdBody + 20, high(tmr_.physical));
  return submit(kCmdSetupTmr);
}

AmdPspError AmdPsp13::load_firmware(AmdPspFirmwareType type, ConstByteView image) {
  if (image.empty() || image.size() > kFirmwareBufferBytes) [[unlikely]] return AmdPspError::BadFirmware;
  if (!running_ || !tmr_.valid()) [[unlikely]] return AmdPspError::BadState;
  memory_.fill(firmware_, 0, firmware_.bytes, 0);
  memory_.write_bytes(firmware_, 0, image);
  prepare(kCmdLoadIpFw);
  memory_.write32(command_, kCmdBody + 0, low(firmware_.mc));
  memory_.write32(command_, kCmdBody + 4, high(firmware_.mc));
  memory_.write32(command_, kCmdBody + 8, static_cast<uint32_t>(image.size()));
  memory_.write32(command_, kCmdBody + 12, static_cast<uint32_t>(type));
  return submit(kCmdLoadIpFw);
}

AmdPspError AmdPsp13::autoload_rlc() {
  if (!running_ || !tmr_.valid()) [[unlikely]] return AmdPspError::BadState;
  prepare(kCmdAutoloadRlc);
  return submit(kCmdAutoloadRlc);
}

}  // namespace hardware
