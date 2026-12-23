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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDmub.hpp"

namespace hardware::amd_display {

namespace {

using R = AmdDisplayReg;
using Fd = AmdDisplayField;

constexpr uint64_t kStopTimeoutUs = 100'000;
constexpr uint64_t kBootPollUs = 100;
constexpr uint64_t kLockTimeoutUs = 500'000;
constexpr uint64_t kBbWordTimeoutUs = 30'000;
constexpr uint64_t kBbCopyTimeoutUs = 200'000;
constexpr uint32_t kGpintStatusPending = 1;
constexpr uint32_t kPspVersionMask = 0x001100FF;
constexpr uint32_t kMemUnitId = 0x20;
constexpr uint32_t kHwPollUs = 1;

// Reads back every 64-bit word of a range the CPU just wrote (10.1): the loads drain write-combining buffers before the doorbell.
// `volatile` keeps the compiler from dropping them; the view is 8-byte aligned (ring slots are 64-byte aligned in a 256-byte aligned
// window) and alive for the call.
void read_back(ConstByteView written) {
  const volatile uint64_t* words = reinterpret_cast<const volatile uint64_t*>(written.data());
  const uint64_t count = written.size() / 8;
  for (uint64_t i = 0; i < count; ++i) (void)words[i];
}

// A list of whole-register writes: all of them are made; false if any register is missing.
struct RegisterWrite {
  R reg;
  uint32_t instance;
  uint32_t value;
};
template <uint64_t N>
bool write_all(AmdDisplayRegisterMap& registers, const RegisterWrite (&writes)[N]) {
  bool ok = true;
  for (const RegisterWrite& w : writes) {
    if (!registers.write(w.reg, w.instance, w.value)) [[unlikely]] ok = false;
  }
  return ok;
}

void put_le32(ByteView out, uint64_t offset, uint32_t value) {
  out[offset] = uint8_t(value);
  out[offset + 1] = uint8_t(value >> 8);
  out[offset + 2] = uint8_t(value >> 16);
  out[offset + 3] = uint8_t(value >> 24);
}

}  // namespace

void dmub_build_hw_lock_command(const DmubHwLock& lock, ByteView command64) {
  command64.fill(0);
  put_le32(command64, 0, dmub_command_header(kDmubCmdHwLock, 0, 12));
  put_le32(command64, 4, uint32_t(lock.client));
  command64[8] = lock.otg;
  command64[9] = lock.opp;
  command64[10] = lock.dig;
  command64[12] = uint8_t(uint32_t(lock.lock_pipe) | uint32_t(lock.lock_cursor) << 1 | uint32_t(lock.lock_dig) << 2 | uint32_t(lock.triple_buffer) << 3);
  command64[13] = lock.lock;
  command64[14] = lock.should_release;
}

uint32_t dmub_inbox0_lock_word(const DmubHwLock& lock) {
  constexpr uint32_t kInbox0HwLock = 1;   // DMUB_INBOX0_CMD__HW_LOCK
  return kInbox0HwLock | (uint32_t(lock.client) & 3) << 8 | (uint32_t(lock.otg) & 7) << 10 | (uint32_t(lock.opp) & 7) << 13 |
         (uint32_t(lock.dig) & 7) << 16 | uint32_t(lock.lock_pipe) << 19 | uint32_t(lock.lock_cursor) << 20 | uint32_t(lock.lock_dig) << 21 |
         uint32_t(lock.triple_buffer) << 22 | uint32_t(lock.lock) << 23 | uint32_t(lock.should_release) << 24;
}

DmubStatus AmdDisplayDmub::check_supported() {
  if (amd_display_register_table(version_) == AmdDisplayRegisterTable::Count || uint32_t(version_) < uint32_t(AmdDisplayVersion::Dcn21))
    [[unlikely]] return DmubStatus::NotSupported;
  if (!registers_.has(R::CcDcPipeDis) || !registers_.has_field(Fd::CcDcPipeDis_DcDmcubEnable)) {
    // DCN 4.2.1's companion lists no CC_DC_PIPE_DIS (status file, open gaps): nothing to check there.
    return DmubStatus::Ok;
  }
  uint32_t enabled = 0;
  if (!registers_.read_field(Fd::CcDcPipeDis_DcDmcubEnable, 0, &enabled)) [[unlikely]] return DmubStatus::MissingRegister;
  return enabled == 1 ? DmubStatus::Ok : DmubStatus::NotSupported;
}

bool AmdDisplayDmub::set_soft_reset(uint32_t value) {
  // DMCUB_CNTL2.DMCUB_SOFT_RESET from DCN 3.1; DMCUB_CNTL.DMCUB_SOFT_RESET before.
  if (registers_.has(R::DmcubCntl2)) return registers_.update_field(Fd::DmcubCntl2_DmcubSoftReset, 0, value);
  return registers_.update_field(Fd::DmcubCntl_DmcubSoftReset, 0, value);
}

bool AmdDisplayDmub::has_region6() const {
  switch (version_) {
    case AmdDisplayVersion::Dcn35: case AmdDisplayVersion::Dcn351: case AmdDisplayVersion::Dcn36: case AmdDisplayVersion::Dcn401:
    case AmdDisplayVersion::Dcn42: case AmdDisplayVersion::Dcn421: case AmdDisplayVersion::Dcn60:
      return true;
    default:
      return false;
  }
}

DmubStatus AmdDisplayDmub::gpint_locked(uint16_t command, uint16_t param, uint64_t timeout_us, uint32_t* response) {
  const uint32_t request = (uint32_t(command) & 0xFFF) << 16 | param;
  if (!write(R::DmcubGpintDatain, 1, kGpintStatusPending << 28 | request)) [[unlikely]] return DmubStatus::MissingRegister;
  uint64_t at = 0;
  if (!registers_.offset(R::DmcubGpintDatain, 1, &at)) [[unlikely]] return DmubStatus::MissingRegister;
  // Acknowledged when the register reads back the request with the status field cleared.
  if (!registers_.mmio().poll32(at, ~uint32_t{0}, request, time_, timeout_us, kHwPollUs)) [[unlikely]] return DmubStatus::Timeout;
  if (response != nullptr && !registers_.read(R::DmcubScratch, 7, response)) [[unlikely]] return DmubStatus::MissingRegister;
  return DmubStatus::Ok;
}

DmubStatus AmdDisplayDmub::gpint(uint16_t command, uint16_t param, uint64_t timeout_us, uint32_t* response) {
  kernel::ScopedMutex guard(mutex_);
  return gpint_locked(command, param, timeout_us, response);
}

DmubStatus AmdDisplayDmub::read_gpint_dataout(uint32_t* value) {
  kernel::ScopedMutex guard(mutex_);
  if (!registers_.read(R::DmcubGpintDataout, 0, value)) [[unlikely]] return DmubStatus::MissingRegister;
  const bool ok = registers_.update_field(Fd::DmcubInterruptEnable_DmcubGpintIhIntEn, 0, 0) && write(R::DmcubGpintDataout, 0, 0) &&
                  registers_.update_field(Fd::DmcubInterruptAck_DmcubGpintIhIntAck, 0, 1) &&
                  registers_.update_field(Fd::DmcubInterruptAck_DmcubGpintIhIntAck, 0, 0) &&
                  registers_.update_field(Fd::DmcubInterruptEnable_DmcubGpintIhIntEn, 0, 1);
  return ok ? DmubStatus::Ok : DmubStatus::MissingRegister;
}

DmubStatus AmdDisplayDmub::prove(uint32_t* firmware_version) {
  constexpr uint64_t kProveTimeoutUs = 100'000;
  const DmubStatus status = gpint(kDmubGpintGetFwVersion, 0, kProveTimeoutUs, firmware_version);
  if (status != DmubStatus::Ok) [[unlikely]] return status;
  uint8_t command[kDmubCommandBytes] = {};   // DMUB_CMD__NULL: type 0, no payload
  return execute(ConstByteView(command, sizeof(command)), {}, kProveTimeoutUs);
}

DmubStatus AmdDisplayDmub::copy_bounding_box(uint64_t buffer_gpu_address) {
  kernel::ScopedMutex guard(mutex_);
  for (uint32_t word = 0; word < 4; ++word) {
    const uint16_t command = uint16_t(kDmubGpintSetBbAddrWord0 - word);   // WORD0 = 100 down to WORD3 = 97
    const DmubStatus status = gpint_locked(command, uint16_t(buffer_gpu_address >> (16 * word)), kBbWordTimeoutUs, nullptr);
    if (status != DmubStatus::Ok) [[unlikely]] return status;
  }
  return gpint_locked(kDmubGpintBbCopy, 1, kBbCopyTimeoutUs, nullptr);
}

DmubStatus AmdDisplayDmub::reset_locked() {
  started_ = false;
  // A firmware that may be running is asked to stop first. Each wait is best effort: the soft reset below stops it either way.
  uint32_t in_reset = 0;
  const Fd reset_field = registers_.has(R::DmcubCntl2) ? Fd::DmcubCntl2_DmcubSoftReset : Fd::DmcubCntl_DmcubSoftReset;
  if (!registers_.read_field(reset_field, 0, &in_reset)) [[unlikely]] return DmubStatus::MissingRegister;
  if (in_reset == 0) {
    if (gpint_locked(kDmubGpintStopFw, 0, kStopTimeoutUs, nullptr) == DmubStatus::Ok) {
      uint64_t scratch7 = 0;
      if (registers_.offset(R::DmcubScratch, 7, &scratch7) &&
          registers_.mmio().poll32(scratch7, ~uint32_t{0}, kDmubStopFwResponse, time_, kStopTimeoutUs, kHwPollUs) &&
          registers_.has_field(Fd::DmcubCntl_DmcubPwaitModeStatus)) {
        (void)registers_.poll_field(Fd::DmcubCntl_DmcubPwaitModeStatus, 0, 1, time_, kStopTimeoutUs, kHwPollUs);
      }
    }
  }
  uint32_t enabled = 0;
  if (!registers_.read_field(Fd::DmcubCntl_DmcubEnable, 0, &enabled)) [[unlikely]] return DmubStatus::MissingRegister;
  if (enabled == 1) {
    if (!set_soft_reset(1)) [[unlikely]] return DmubStatus::MissingRegister;
    if (registers_.has(R::MmhubbubSoftReset) && !registers_.update_field(Fd::MmhubbubSoftReset_DmuifSoftReset, 0, 1)) [[unlikely]]
      return DmubStatus::MissingRegister;
    if (!registers_.update_field(Fd::DmcubCntl_DmcubEnable, 0, 0)) [[unlikely]] return DmubStatus::MissingRegister;
  }
  const RegisterWrite zero[] = {
      {R::DmcubInboxRptr, 1, 0},  {R::DmcubInboxWptr, 1, 0},  {R::DmcubOutboxRptr, 1, 0}, {R::DmcubOutboxWptr, 1, 0},
      {R::DmcubOutboxRptr, 0, 0}, {R::DmcubOutboxWptr, 0, 0}, {R::DmcubScratch, 0, 0},    {R::DmcubGpintDatain, 1, 0},
  };
  if (!write_all(registers_, zero)) [[unlikely]] return DmubStatus::MissingRegister;
  inbox_wptr_ = 0;
  outbox_rptr_ = 0;
  return DmubStatus::Ok;
}

DmubStatus AmdDisplayDmub::reset() {
  kernel::ScopedMutex guard(mutex_);
  return reset_locked();
}

DmubStatus AmdDisplayDmub::program_window(uint32_t window, uint64_t memory_address, uint32_t dmcub_base, uint32_t size, bool minus_one) {
  const uint32_t top = dmcub_base + size - (minus_one ? 1 : 0);
  const AmdDisplayRegisterMap::FieldValue top_fields[] = {
      {Fd::DmcubRegion3CwTopAddress_DmcubRegion3CwNTopAddress, top},
      {Fd::DmcubRegion3CwTopAddress_DmcubRegion3CwNEnable, 1},
  };
  // OFFSET and BASE_ADDRESS are written whole (the companions give OFFSET as bits 31:8 of the address and BASE as 29 bits that the
  // 0x6xxxxxxx bases overflow: the register takes the value as the reference programs it).
  uint32_t top_value = 0;
  if (!registers_.compose(R::DmcubRegion3CwTopAddress, top_fields, 2, &top_value)) [[unlikely]] return DmubStatus::MissingRegister;
  const RegisterWrite writes[] = {
      {R::DmcubRegion3CwOffset, window, uint32_t(memory_address)},
      {R::DmcubRegion3CwOffsetHigh, window, uint32_t(memory_address >> 32)},
      {R::DmcubRegion3CwBaseAddress, window, dmcub_base},
      {R::DmcubRegion3CwTopAddress, window, top_value},
  };
  return write_all(registers_, writes) ? DmubStatus::Ok : DmubStatus::MissingRegister;
}

DmubStatus AmdDisplayDmub::program_region(uint32_t region, uint64_t memory_address, uint32_t size) {
  const AmdDisplayRegisterMap::FieldValue top_fields[] = {
      {Fd::DmcubRegionTopAddress_DmcubRegionNTopAddress, size - 1},
      {Fd::DmcubRegionTopAddress_DmcubRegionNEnable, 1},
  };
  uint32_t top_value = 0;
  if (!registers_.compose(R::DmcubRegionTopAddress, top_fields, 2, &top_value)) [[unlikely]] return DmubStatus::MissingRegister;
  const RegisterWrite writes[] = {
      {R::DmcubRegionOffset, region, uint32_t(memory_address)},
      {R::DmcubRegionOffsetHigh, region, uint32_t(memory_address >> 32)},
      {R::DmcubRegionTopAddress, region, top_value},
  };
  return write_all(registers_, writes) ? DmubStatus::Ok : DmubStatus::MissingRegister;
}

DmubStatus AmdDisplayDmub::start(const DmubStartParams& p) {
  if (p.image == nullptr || p.layout == nullptr) [[unlikely]] return DmubStatus::BadArgument;
  const AmdDisplayDmubLayout& layout = *p.layout;
  if (p.memory.size() < layout.total_bytes || (p.gpu_address & 0xFF) != 0) [[unlikely]] return DmubStatus::BadArgument;
  if (p.vbios.size() != layout.vbios_bytes || p.image->inst_const.size() != layout.inst_const_bytes ||
      p.image->bss_data.size() != layout.bss_bytes) [[unlikely]]
    return DmubStatus::BadArgument;
  if (!p.psp_loaded && p.gpu_address < p.fb_base) [[unlikely]] return DmubStatus::BadArgument;
  const DmubStatus supported = check_supported();
  if (supported != DmubStatus::Ok) [[unlikely]] return supported;

  kernel::ScopedMutex guard(mutex_);
  auto window_view = [&](DmubWindow w) {
    const DmubWindowPlace& place = layout.window[uint32_t(w)];
    return p.memory.subview(place.offset, place.size);
  };
  auto window_address = [&](DmubWindow w) { return p.gpu_address + layout.window[uint32_t(w)].offset; };

  // Fill the buffer: inst_const (backdoor only), bss_data and the VBIOS; zero the mailbox, trace, firmware-state and shared-state windows.
  if (!p.psp_loaded && !window_view(DmubWindow::InstConst).copy_from(p.image->inst_const)) [[unlikely]] return DmubStatus::BadArgument;
  if (!window_view(DmubWindow::BssData).copy_from(p.image->bss_data)) [[unlikely]] return DmubStatus::BadArgument;
  if (!window_view(DmubWindow::Vbios).copy_from(p.vbios)) [[unlikely]] return DmubStatus::BadArgument;
  window_view(DmubWindow::Mailbox).fill(0);
  window_view(DmubWindow::TraceBuffer).fill(0);
  window_view(DmubWindow::FirmwareState).fill(0);
  window_view(DmubWindow::SharedState).fill(0);

  // Step 2.
  DmubStatus status = reset_locked();
  if (status != DmubStatus::Ok) [[unlikely]] return status;

  // Step 3: backdoor load, CW0 and CW1 as framebuffer offsets.
  if (!p.psp_loaded) {
    if (!registers_.update_field(Fd::DmcubSecCntl_DmcubSecReset, 0, 1)) [[unlikely]] return DmubStatus::MissingRegister;
    const uint64_t translate = p.fb_offset - p.fb_base;   // address - fb_base + fb_offset, modulo 2^64
    status = program_window(0, window_address(DmubWindow::InstConst) + translate, kDmubCw0Base, layout.inst_const_bytes, true);
    if (status != DmubStatus::Ok) [[unlikely]] return status;
    status = program_window(1, window_address(DmubWindow::Stack) + translate, kDmubCw1Base, kDmubStackBytes, true);
    if (status != DmubStatus::Ok) [[unlikely]] return status;
    const AmdDisplayRegisterMap::FieldValue release[] = {{Fd::DmcubSecCntl_DmcubSecReset, 0}, {Fd::DmcubSecCntl_DmcubMemUnitId, kMemUnitId}};
    if (!registers_.update(R::DmcubSecCntl, 0, release, 2)) [[unlikely]] return DmubStatus::MissingRegister;
  }

  // Step 4: CW3..CW6 with their GPU addresses (top = base + size), REGION5 for the trace buffer, REGION6 for the shared state.
  struct Window {
    uint32_t index;
    DmubWindow window;
    uint32_t base;
    uint32_t size;
  };
  const Window windows[] = {
      {3, DmubWindow::Vbios, kDmubCw3Base, layout.vbios_bytes},
      {4, DmubWindow::Mailbox, kDmubCw4Base, kDmubMailboxBytes},
      {5, DmubWindow::TraceBuffer, kDmubCw5Base, layout.trace_bytes},
      {6, DmubWindow::FirmwareState, kDmubCw6Base, layout.fw_state_bytes},
  };
  for (const Window& w : windows) {
    status = program_window(w.index, window_address(w.window), w.base, w.size, false);
    if (status != DmubStatus::Ok) [[unlikely]] return status;
  }
  status = program_region(5, window_address(DmubWindow::TraceBuffer), layout.trace_bytes);
  if (status != DmubStatus::Ok) [[unlikely]] return status;
  if (has_region6()) {
    status = program_region(6, window_address(DmubWindow::SharedState), layout.shared_state_bytes);
    if (status != DmubStatus::Ok) [[unlikely]] return status;
  }

  // Step 5: mailboxes.
  // Step 6: boot options.
  const RegisterWrite mailboxes[] = {
      {R::DmcubInboxBaseAddress, 1, kDmubInbox1Base},         {R::DmcubInboxSize, 1, kDmubRingBytes},
      {R::DmcubOutboxBaseAddress, 1, kDmubOutbox1Base},       {R::DmcubOutboxSize, 1, kDmubRingBytes},
      {R::DmcubOutboxBaseAddress, 0, kDmubRegion5Base + 16},  {R::DmcubOutboxSize, 0, layout.trace_bytes - 16},
      {R::DmcubScratch, 14, p.boot_options},
  };
  if (!write_all(registers_, mailboxes)) [[unlikely]] return DmubStatus::MissingRegister;
  // Step 7: release.
  if (registers_.has(R::MmhubbubSoftReset) && !registers_.update_field(Fd::MmhubbubSoftReset_DmuifSoftReset, 0, 0)) [[unlikely]]
    return DmubStatus::MissingRegister;
  if (!write(R::DmcubScratch, 15, p.psp_version & kPspVersionMask)) [[unlikely]] return DmubStatus::MissingRegister;
  const AmdDisplayRegisterMap::FieldValue enable[] = {{Fd::DmcubCntl_DmcubEnable, 1}, {Fd::DmcubCntl_DmcubTraceportEn, 1}};
  if (!registers_.update(R::DmcubCntl, 0, enable, 2)) [[unlikely]] return DmubStatus::MissingRegister;
  if (!set_soft_reset(0)) [[unlikely]] return DmubStatus::MissingRegister;

  // Step 8: the firmware reports DAL firmware and mailbox ready (and on DCN 3.5+ the hardware powered up).
  const uint32_t wanted = kDmubBootDalFirmware | kDmubBootMailboxReady | (has_region6() ? kDmubBootHwPowerInitDone : 0);
  uint64_t scratch0 = 0;
  if (!registers_.offset(R::DmcubScratch, 0, &scratch0)) [[unlikely]] return DmubStatus::MissingRegister;
  uint32_t boot = 0;
  const bool booted = registers_.mmio().poll32(scratch0, wanted, wanted, time_, p.boot_timeout_us, kBootPollUs, &boot);
  boot_status_ = boot;
  if (!booted) [[unlikely]] {
    // A firmware that never reported ready is not left running: hold the DMCUB (and the DMUIF) in reset and disable it again, as
    // step 2 does. This is best effort; the boot failure is what the caller gets.
    (void)set_soft_reset(1);
    if (registers_.has(R::MmhubbubSoftReset)) (void)registers_.update_field(Fd::MmhubbubSoftReset_DmuifSoftReset, 0, 1);
    (void)registers_.update_field(Fd::DmcubCntl_DmcubEnable, 0, 0);
    return DmubStatus::Timeout;
  }

  inbox_ = window_view(DmubWindow::Mailbox).subview(0, kDmubRingBytes);
  shared_state_ = window_view(DmubWindow::SharedState);
  outbox_ = window_view(DmubWindow::Mailbox).subview(kDmubRingBytes, kDmubRingBytes);
  feature_bits_ = p.image->meta.found ? p.image->meta.feature_bits : 0;
  started_ = true;
  return DmubStatus::Ok;
}

DmubStatus AmdDisplayDmub::queue_locked(ConstByteView commands, uint32_t* wptr_out) {
  if (!started_) [[unlikely]] return DmubStatus::NotStarted;
  uint32_t rptr = 0;
  if (!registers_.read(R::DmcubInboxRptr, 1, &rptr)) [[unlikely]] return DmubStatus::MissingRegister;
  if (rptr > kDmubRingBytes) [[unlikely]] return DmubStatus::Hung;
  // Room: the ring is full at 8192 - 64 bytes in use.
  const uint32_t used = (inbox_wptr_ - rptr) & (kDmubRingBytes - 1);
  if (commands.size() > uint64_t(kDmubRingBytes - kDmubCommandBytes - used)) [[unlikely]] return DmubStatus::Full;
  const uint32_t first = inbox_wptr_;
  uint32_t wptr = inbox_wptr_;
  for (uint64_t at = 0; at < commands.size(); at += kDmubCommandBytes) {
    (void)inbox_.subview(wptr, kDmubCommandBytes).copy_from(commands.subview(at, kDmubCommandBytes));
    wptr = (wptr + kDmubCommandBytes) & (kDmubRingBytes - 1);
  }
  // Flush the new entries (they may wrap), then ring the doorbell.
  for (uint32_t slot = first; slot != wptr; slot = (slot + kDmubCommandBytes) & (kDmubRingBytes - 1)) {
    read_back(inbox_.subview(slot, kDmubCommandBytes));
  }
  if (!write(R::DmcubInboxWptr, 1, wptr)) [[unlikely]] return DmubStatus::MissingRegister;
  inbox_wptr_ = wptr;
  *wptr_out = wptr;
  return DmubStatus::Ok;
}

DmubStatus AmdDisplayDmub::wait_rptr_locked(uint32_t wptr, uint64_t timeout_us) {
  // Completion: rptr catches up with wptr; a pointer beyond the ring means the firmware hung.
  bool hung = false;
  const bool done = driver::IRegisterSpace::poll(time_, timeout_us, kHwPollUs, [&] {
    uint32_t now = 0;
    if (!registers_.read(R::DmcubInboxRptr, 1, &now)) return true;
    hung = now > kDmubRingBytes;
    return hung || now == wptr;
  });
  if (hung) [[unlikely]] return DmubStatus::Hung;
  if (!done) [[unlikely]] return DmubStatus::Timeout;
  return DmubStatus::Ok;
}

DmubStatus AmdDisplayDmub::execute(ConstByteView commands, ByteView reply, uint64_t timeout_us) {
  if (commands.size() == 0 || commands.size() % kDmubCommandBytes != 0) [[unlikely]] return DmubStatus::BadArgument;
  if (reply.size() != 0 && reply.size() < kDmubCommandBytes) [[unlikely]] return DmubStatus::BadArgument;
  kernel::ScopedMutex guard(mutex_);
  uint32_t wptr = 0;
  DmubStatus status = queue_locked(commands, &wptr);
  if (status != DmubStatus::Ok) [[unlikely]] return status;
  status = wait_rptr_locked(wptr, timeout_us);
  if (status != DmubStatus::Ok) [[unlikely]] return status;
  if (reply.size() != 0) {
    const uint32_t last = (wptr + kDmubRingBytes - kDmubCommandBytes) & (kDmubRingBytes - 1);
    (void)reply.copy_from(ConstByteView(inbox_.subview(last, kDmubCommandBytes)));
  }
  return DmubStatus::Ok;
}

DmubStatus AmdDisplayDmub::post(ConstByteView commands) {
  if (commands.size() == 0 || commands.size() % kDmubCommandBytes != 0) [[unlikely]] return DmubStatus::BadArgument;
  kernel::ScopedMutex guard(mutex_);
  uint32_t wptr = 0;
  return queue_locked(commands, &wptr);
}

DmubStatus AmdDisplayDmub::wait_idle(uint64_t timeout_us) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return DmubStatus::NotStarted;
  return wait_rptr_locked(inbox_wptr_, timeout_us);
}

DmubStatus AmdDisplayDmub::resync_inbox() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return DmubStatus::NotStarted;
  // Every command queued before the power-down was consumed: both pointers are the driver's write pointer.
  if (!write(R::DmcubInboxRptr, 1, inbox_wptr_) || !write(R::DmcubInboxWptr, 1, inbox_wptr_)) [[unlikely]] return DmubStatus::MissingRegister;
  return DmubStatus::Ok;
}

DmubStatus AmdDisplayDmub::wait_powered(uint64_t timeout_us, uint64_t interval_us) {
  uint64_t scratch0 = 0;
  if (!registers_.offset(R::DmcubScratch, 0, &scratch0)) [[unlikely]] return DmubStatus::MissingRegister;
  bool missing = false;
  const bool done = driver::IRegisterSpace::poll(time_, timeout_us, interval_us, [&] {
    uint32_t enabled = 0;
    if (!registers_.read_field(Fd::DmcubCntl_DmcubEnable, 0, &enabled)) {
      missing = true;
      return true;
    }
    const uint32_t boot = registers_.mmio().read32(scratch0);
    const bool dal = (boot & kDmubBootDalFirmware) != 0;
    const uint32_t wanted = dal ? kDmubBootHwPowerInitDone | kDmubBootMailboxReady : kDmubBootMailboxReady;
    return enabled == 1 && (boot & wanted) == wanted;
  });
  if (missing) [[unlikely]] return DmubStatus::MissingRegister;
  if (!done) [[unlikely]] return DmubStatus::Timeout;
  return DmubStatus::Ok;
}

DmubStatus AmdDisplayDmub::read_outbox1(ByteView out, uint32_t* count) {
  *count = 0;
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return DmubStatus::NotStarted;
  uint32_t wptr = 0;
  if (!registers_.read(R::DmcubOutboxWptr, 1, &wptr)) [[unlikely]] return DmubStatus::MissingRegister;
  if (wptr >= kDmubRingBytes || (wptr % kDmubCommandBytes) != 0) [[unlikely]] return DmubStatus::Hung;
  uint32_t copied = 0;
  const uint64_t capacity = out.size() / kDmubCommandBytes;
  while (outbox_rptr_ != wptr && copied < capacity) {
    (void)out.subview(uint64_t(copied) * kDmubCommandBytes, kDmubCommandBytes).copy_from(ConstByteView(outbox_.subview(outbox_rptr_, kDmubCommandBytes)));
    outbox_rptr_ = (outbox_rptr_ + kDmubCommandBytes) & (kDmubRingBytes - 1);
    ++copied;
  }
  if (copied != 0 && !write(R::DmcubOutboxRptr, 1, outbox_rptr_)) [[unlikely]] return DmubStatus::MissingRegister;
  *count = copied;
  return DmubStatus::Ok;
}

DmubStatus AmdDisplayDmub::hw_lock(const DmubHwLock& lock) {
  if ((feature_bits_ & kDmubFeatureInbox0LockSplit) != 0) {
    kernel::ScopedMutex guard(mutex_);
    if (!started_) [[unlikely]] return DmubStatus::NotStarted;
    if (!write(R::DmcubScratch, 17, 0) || !write(R::DmcubInboxWptr, 0, dmub_inbox0_lock_word(lock))) [[unlikely]]
      return DmubStatus::MissingRegister;
    uint64_t ack = 0;
    if (!registers_.offset(R::DmcubScratch, 17, &ack)) [[unlikely]] return DmubStatus::MissingRegister;
    const bool done = driver::IRegisterSpace::poll(time_, kLockTimeoutUs, kHwPollUs, [&] { return registers_.mmio().read32(ack) != 0; });
    return done ? DmubStatus::Ok : DmubStatus::Timeout;
  }
  uint8_t command[kDmubCommandBytes];
  const ByteView view(command, sizeof(command));
  dmub_build_hw_lock_command(lock, view);
  return execute(ConstByteView(view));
}

DmubStatus AmdDisplayDmub::check_reset(bool* lost) {
  *lost = false;
  uint32_t boot = 0;
  if (!registers_.read(R::DmcubScratch, 0, &boot)) [[unlikely]] return DmubStatus::MissingRegister;
  if (boot != 0) return DmubStatus::Ok;
  kernel::ScopedMutex guard(mutex_);
  *lost = true;
  started_ = false;
  inbox_wptr_ = 0;
  outbox_rptr_ = 0;
  boot_status_ = 0;
  return DmubStatus::Ok;
}

DmubStatus AmdDisplayDmub::check_inbox_progress(uint64_t window_us, bool* stalled) {
  *stalled = false;
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return DmubStatus::NotStarted;
  uint32_t before = 0, after = 0;
  if (!registers_.read(R::DmcubInboxRptr, 1, &before)) [[unlikely]] return DmubStatus::MissingRegister;
  if (before > kDmubRingBytes) [[unlikely]] return DmubStatus::Hung;
  if (before == inbox_wptr_) return DmubStatus::Ok;   // nothing pending
  time_.delay_us(window_us);
  if (!registers_.read(R::DmcubInboxRptr, 1, &after)) [[unlikely]] return DmubStatus::MissingRegister;
  if (after > kDmubRingBytes) [[unlikely]] return DmubStatus::Hung;
  *stalled = after == before && after != inbox_wptr_;
  return DmubStatus::Ok;
}

}  // namespace hardware::amd_display
