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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSriov.hpp"

namespace hardware::amd_core {

namespace {

// GC segment 1 words of 6.7 (the same on GC 9, 10, 11 and 12.0).
constexpr uint32_t kScratchReg0 = 0x2040;
constexpr uint32_t kGrbmGfxIndex = 0x2200;
// RLC_VFI_CMD .. RLC_VFI_DATA (GC 12.1, segment 1).
constexpr uint32_t kVfiCmd = 0x099A;

bool resolve(ArrayView<const uint32_t> bases, uint32_t segment, uint32_t offset, uint32_t* out) {
  if (segment >= bases.size()) [[unlikely]] return false;
  const uint32_t base = bases[segment];
  if (offset > 0xFFFFFFFFu - base) [[unlikely]] return false;
  *out = base + offset;
  return true;
}

bool is_write(RlcCommand command) { return command != RlcCommand::kGcRead; }

}  // namespace

uint32_t detect_virtualization(uint32_t iov_func_identifier, bool hypervisor_present) {
  if (iov_func_identifier == 0xFFFFFFFFu) [[unlikely]] {
    return hypervisor_present ? sriov_cap::kPassthrough : 0;   // no device answering: nothing can be read from it
  }
  uint32_t caps = 0;
  if (iov_func_identifier & kIovFuncIovEnabled) caps |= sriov_cap::kIovEnabled;
  if (iov_func_identifier & kIovFuncIsVf) caps |= sriov_cap::kIsVf | sriov_cap::kRuntime;
  if (caps == 0 && hypervisor_present) caps = sriov_cap::kPassthrough;
  return caps;
}

RlcInterface rlc_interface(IpVersion gc, bool host_supports_rlcg) {
  const uint32_t v = gc.base();
  if (v >= ip_version(12, 1, 0)) return RlcInterface::kVfi;
  if (v >= ip_version(9, 0, 0) && host_supports_rlcg) return RlcInterface::kRlcg;
  return RlcInterface::kNone;
}

VfRoute vf_route(uint32_t caps, uint32_t features, RlcInterface rlc, const VfAccess& access) {
  VfRoute route;
  if (!sriov_is_vf(caps)) return route;
  if (caps & sriov_cap::kRuntime) {
    route.path = VfPath::kKiq;
    return route;
  }
  if (rlc == RlcInterface::kNone) return route;
  const bool gc = access.register_class == RegisterClass::kGc;
  const bool mmhub = access.register_class == RegisterClass::kMmhub;
  if (gc && (features & reg_access_feature::kGcThroughRlc)) {
    route.path = VfPath::kRlc;
    route.command = access.write ? RlcCommand::kGcWrite : RlcCommand::kGcRead;
    return route;
  }
  if (rlc == RlcInterface::kVfi) return route;   // VFi has no MMHUB or legacy command
  if (mmhub && access.write && access.marked_for_rlc && (features & reg_access_feature::kMmhubThroughRlc)) {
    route.path = VfPath::kRlc;
    route.command = RlcCommand::kMmhubWrite;
  } else if (gc && access.write && access.marked_for_rlc) {
    route.path = VfPath::kRlc;
    route.command = RlcCommand::kLegacyGcWrite;
  }
  return route;
}

// --- RLCG --------------------------------------------------------------------------------------------------------------------------------

bool rlcg_registers(IpVersion gc, ArrayView<const uint32_t> gc_bases, RlcgRegisters* out) {
  const uint32_t v = gc.base();
  if (v < ip_version(9, 0, 0) || v >= ip_version(12, 1, 0)) [[unlikely]] return false;
  RlcgRegisters r;
  bool ok = resolve(gc_bases, 1, kScratchReg0, &r.scratch0) && resolve(gc_bases, 1, kScratchReg0 + 1, &r.scratch1) &&
            resolve(gc_bases, 1, kScratchReg0 + 2, &r.scratch2) && resolve(gc_bases, 1, kScratchReg0 + 3, &r.scratch3) &&
            resolve(gc_bases, 1, kGrbmGfxIndex, &r.grbm_gfx_index);
  // GRBM_GFX_CNTL: segment 0 word 0x0022 on GC 9, 0x0DC2 on GC 10; segment 1 word 0x0900 on GC 11 and 12.
  if (v < ip_version(10, 0, 0)) ok = ok && resolve(gc_bases, 0, 0x0022, &r.grbm_gfx_cntl);
  else if (v < ip_version(11, 0, 0)) ok = ok && resolve(gc_bases, 0, 0x0DC2, &r.grbm_gfx_cntl);
  else ok = ok && resolve(gc_bases, 1, 0x0900, &r.grbm_gfx_cntl);
  // The spare interrupt: RLC_SPARE_INT 0x4CCC on GC 9, 10.1 and 10.3 other than 10.3.0; RLC_SPARE_INT_0 0x4CA5 on 10.3.0, 0x098D on GC 11/12.
  uint32_t spare = 0x4CCC;
  if (v == ip_version(10, 3, 0)) spare = 0x4CA5;
  else if (v >= ip_version(11, 0, 0)) spare = 0x098D;
  ok = ok && resolve(gc_bases, 1, spare, &r.spare_int);
  if (!ok) [[unlikely]] return false;
  *out = r;
  return true;
}

RlcgStatus AmdCoreRlcg::write(uint32_t reg, uint32_t value, RlcCommand command) {
  if (!is_write(command)) [[unlikely]] return RlcgStatus::kBadRequest;
  return exchange(reg, value, command, nullptr);
}

RlcgStatus AmdCoreRlcg::read(uint32_t reg, uint32_t* value) { return exchange(reg, 0, RlcCommand::kGcRead, value); }

RlcgStatus AmdCoreRlcg::exchange(uint32_t reg, uint32_t value, RlcCommand command, uint32_t* result) {
  if (reg > kOffsetMask) [[unlikely]] return RlcgStatus::kBadRequest;
  kernel::ScopedMutex guard(lock_);
  // Step 1: the two GRBM selection registers are written into SCRATCH_REG2/3; no handshake.
  const bool gc_write = command == RlcCommand::kGcWrite || command == RlcCommand::kLegacyGcWrite;
  if (gc_write && (reg == regs_.grbm_gfx_cntl || reg == regs_.grbm_gfx_index)) {
    mmio_.write(reg == regs_.grbm_gfx_cntl ? regs_.scratch2 : regs_.scratch3, value);
    if (command == RlcCommand::kLegacyGcWrite) mmio_.write(reg, value);
    return RlcgStatus::kOk;
  }
  // Step 2: value, offset | command, then the spare interrupt.
  mmio_.write(regs_.scratch0, value);
  mmio_.write(regs_.scratch1, reg | uint32_t(command) << 28);
  mmio_.write(regs_.spare_int, 1);
  // Step 3: poll SCRATCH_REG1 until bits 19:0 read 0.
  uint32_t status = 0;
  bool done = false;
  for (uint32_t i = 0; i < kPolls; ++i) {
    status = mmio_.read(regs_.scratch1);
    if ((status & kOffsetMask) == 0) {
      done = true;
      break;
    }
    mmio_.time().delay_us(kPollUs);
  }
  // Step 4: time-out or an error bit.
  if (!done) [[unlikely]] return RlcgStatus::kTimeout;
  if (status & kErrorMask) [[unlikely]] {
    if (status & 0x04000000u) return RlcgStatus::kGateDisabled;
    if (status & 0x02000000u) return RlcgStatus::kWrongOperation;
    if (status & 0x01000000u) return RlcgStatus::kOutOfRange;
    return RlcgStatus::kFailed;
  }
  // Step 5: SCRATCH_REG0 holds a read's result.
  const uint32_t data = mmio_.read(regs_.scratch0);
  if (result) *result = data;
  return RlcgStatus::kOk;
}

// --- VFi ---------------------------------------------------------------------------------------------------------------------------------

bool vfi_registers(ArrayView<const uint32_t> xcc_gc_bases, uint32_t target_grbm_gfx_cntl, uint32_t target_grbm_gfx_index, VfiRegisters* out) {
  VfiRegisters r;
  const bool ok = resolve(xcc_gc_bases, 1, kVfiCmd, &r.cmd) && resolve(xcc_gc_bases, 1, kVfiCmd + 1, &r.stat) &&
                  resolve(xcc_gc_bases, 1, kVfiCmd + 2, &r.grbm_gfx_index) && resolve(xcc_gc_bases, 1, kVfiCmd + 3, &r.grbm_gfx_cntl) &&
                  resolve(xcc_gc_bases, 1, kVfiCmd + 4, &r.addr) && resolve(xcc_gc_bases, 1, kVfiCmd + 5, &r.data);
  if (!ok) [[unlikely]] return false;
  r.target_grbm_gfx_cntl = target_grbm_gfx_cntl;
  r.target_grbm_gfx_index = target_grbm_gfx_index;
  *out = r;
  return true;
}

VfiStatus AmdCoreVfi::write(uint32_t reg, uint32_t value) { return exchange(reg, value, false, nullptr); }

VfiStatus AmdCoreVfi::read(uint32_t reg, uint32_t* value) { return exchange(reg, 0, true, value); }

VfiStatus AmdCoreVfi::exchange(uint32_t reg, uint32_t value, bool read, uint32_t* result) {
  kernel::ScopedMutex guard(lock_);
  // Step 1: the GRBM selection registers are kept, not sent.
  uint32_t* kept = reg == regs_.target_grbm_gfx_cntl ? &grbm_gfx_cntl_ : reg == regs_.target_grbm_gfx_index ? &grbm_gfx_index_ : nullptr;
  if (kept) {
    if (read) *result = *kept;
    else *kept = value;
    return VfiStatus::kOk;
  }
  // Step 2.
  mmio_.write(regs_.addr, reg);
  mmio_.write(regs_.data, read ? 0 : value);
  mmio_.write(regs_.grbm_gfx_cntl, grbm_gfx_cntl_);
  mmio_.write(regs_.grbm_gfx_index, grbm_gfx_index_);
  mmio_.write(regs_.stat, 0);
  mmio_.write(regs_.cmd, read ? 1 : 0);
  // Step 3: poll while busy (0).
  uint32_t status = 0;
  for (uint32_t i = 0; i < kPolls; ++i) {
    status = mmio_.read(regs_.stat);
    if (status != 0) break;
    mmio_.time().delay_us(kPollUs);
  }
  // Step 4.
  switch (status) {
    case 1:
      if (read) *result = mmio_.read(regs_.data);
      return VfiStatus::kOk;
    case 0: return VfiStatus::kTimeout;
    case 2: return VfiStatus::kInvalidCommand;
    case 3: return VfiStatus::kInvalidAddress;
    default: return VfiStatus::kError;
  }
}

// --- mailbox ------------------------------------------------------------------------------------------------------------------------------

Optional<MailboxEvent> mailbox_expected_event(MailboxRequest request, uint32_t dw1) {
  switch (request) {
    case MailboxRequest::kReqGpuInitAccess:
    case MailboxRequest::kReqGpuFiniAccess:
    case MailboxRequest::kReqGpuResetAccess: return MailboxEvent::kReadyToAccessGpu;
    case MailboxRequest::kReqGpuInitData: return MailboxEvent::kReqGpuInitDataReady;
    case MailboxRequest::kRasPoison:
      if (dw1 != 0) return MailboxEvent::kRasPoisonReady;
      return {};
    case MailboxRequest::kReqRasErrorCount: return MailboxEvent::kRasErrorCountReady;
    case MailboxRequest::kReqRasCperDump: return MailboxEvent::kRasCperDumpReady;
    case MailboxRequest::kReqRasChkCriti: return MailboxEvent::kReqRasChkCritiReady;
    case MailboxRequest::kReqRasRemoteCmd: return MailboxEvent::kReqRasRemoteCmdReady;
    case MailboxRequest::kReqPtlUpdate: return MailboxEvent::kPtlUpdateReady;
    case MailboxRequest::kRelGpuInitAccess:
    case MailboxRequest::kRelGpuFiniAccess:
    case MailboxRequest::kLogVfError:
    case MailboxRequest::kReadyToReset:
    case MailboxRequest::kReqRasBadPages: return {};
  }
  return {};
}

bool mailbox_request_known(uint32_t code) { return (code >= 1 && code <= 6) || (code >= 200 && code <= 208); }

uint8_t AmdCoreVfMailbox::transmit_control() { return mmio_.space().read8(mailbox_reg::kTransmitControlByte); }

MailboxStatus AmdCoreVfMailbox::exchange(uint32_t request, uint32_t dw1, uint32_t dw2, uint32_t dw3, Optional<MailboxEvent> expected,
                                         MailboxReply* reply) {
  driver::IRegisterSpace& space = mmio_.space();
  driver::ITimeSource& time = mmio_.time();
  // Step 1: clear valid, and wait while the host still shows its acknowledge of the previous message.
  bool clear = false;
  for (uint32_t i = 0; i < kHostBusyPolls; ++i) {
    space.write8(mailbox_reg::kTransmitControlByte, 0);
    if ((transmit_control() & mailbox_reg::kTransmitAcknowledged) == 0) {
      clear = true;
      break;
    }
    time.delay_us(kHostBusyPollUs);
  }
  if (!clear) [[unlikely]] return MailboxStatus::kTimeout;
  // Step 2: the message, then valid.
  mmio_.write(mailbox_reg::kTransmitDw0, request);
  mmio_.write(mailbox_reg::kTransmitDw0 + 1, dw1);
  mmio_.write(mailbox_reg::kTransmitDw0 + 2, dw2);
  mmio_.write(mailbox_reg::kTransmitDw0 + 3, dw3);
  space.write8(mailbox_reg::kTransmitControlByte, mailbox_reg::kTransmitValid);
  // Step 3: the host's acknowledge (missing: noted, not fatal), then clear valid.
  bool acknowledged = false;
  for (uint32_t i = 0; i < kAckPolls; ++i) {
    if (transmit_control() & mailbox_reg::kTransmitAcknowledged) {
      acknowledged = true;
      break;
    }
    time.delay_us(kAckPollUs);
  }
  reply->acknowledge_missing = !acknowledged;
  space.write8(mailbox_reg::kTransmitControlByte, 0);
  if (!expected) return MailboxStatus::kOk;
  // Step 4: the reply.
  const uint32_t wanted = uint32_t(expected.value());
  for (uint32_t i = 0; i < kReplyPolls; ++i) {
    const uint32_t event = mmio_.read(mailbox_reg::kReceiveDw0);
    if (event == wanted) {
      for (uint32_t k = 0; k < 4; ++k) reply->dw[k] = mmio_.read(mailbox_reg::kReceiveDw0 + k);
      space.write8(mailbox_reg::kReceiveControlByte, mailbox_reg::kReceiveAcknowledge);
      return MailboxStatus::kOk;
    }
    if (event == uint32_t(MailboxEvent::kFail)) [[unlikely]] return MailboxStatus::kFailed;
    if (event == uint32_t(MailboxEvent::kUnrecovErrNotification)) [[unlikely]] return MailboxStatus::kUnrecoverable;
    time.delay_us(kReplyPollUs);
  }
  return MailboxStatus::kTimeout;
}

MailboxStatus AmdCoreVfMailbox::request(MailboxRequest request, uint32_t dw1, uint32_t dw2, uint32_t dw3, MailboxReply* reply) {
  if (!mailbox_request_known(uint32_t(request))) [[unlikely]] return MailboxStatus::kBadRequest;
  MailboxReply local;
  MailboxReply& r = reply ? *reply : local;
  r = MailboxReply{};
  const Optional<MailboxEvent> expected = mailbox_expected_event(request, dw1);
  kernel::ScopedMutex guard(lock_);
  MailboxStatus status = MailboxStatus::kTimeout;
  for (uint32_t attempt = 0; attempt < kAttempts; ++attempt) {
    ++r.attempts;
    status = exchange(uint32_t(request), dw1, dw2, dw3, expected, &r);
    if (status != MailboxStatus::kTimeout) break;
  }
  if (status == MailboxStatus::kTimeout && request == MailboxRequest::kReqGpuInitData) return MailboxStatus::kNotSupported;
  return status;
}

MailboxStatus AmdCoreVfMailbox::request_init_access(uint32_t* caps) {
  const MailboxStatus s = request(MailboxRequest::kReqGpuInitAccess, 0, 0, 0, nullptr);
  if (s == MailboxStatus::kOk) *caps &= ~sriov_cap::kRuntime;
  return s;
}

MailboxStatus AmdCoreVfMailbox::release_init_access(uint32_t* caps) {
  const MailboxStatus s = request(MailboxRequest::kRelGpuInitAccess, 0, 0, 0, nullptr);
  if (s == MailboxStatus::kOk) *caps |= sriov_cap::kRuntime;
  return s;
}

MailboxStatus AmdCoreVfMailbox::request_fini_access(uint32_t* caps) {
  const MailboxStatus s = request(MailboxRequest::kReqGpuFiniAccess, 0, 0, 0, nullptr);
  if (s == MailboxStatus::kOk) *caps &= ~sriov_cap::kRuntime;
  return s;
}

MailboxStatus AmdCoreVfMailbox::release_fini_access(uint32_t* caps) {
  const MailboxStatus s = request(MailboxRequest::kRelGpuFiniAccess, 0, 0, 0, nullptr);
  if (s == MailboxStatus::kOk) *caps |= sriov_cap::kRuntime;
  return s;
}

MailboxStatus AmdCoreVfMailbox::request_reset_access(uint32_t* caps) {
  MailboxStatus s = MailboxStatus::kTimeout;
  for (uint32_t i = 0; i < kResetAccessTries; ++i) {
    s = request(MailboxRequest::kReqGpuResetAccess, 0, 0, 0, nullptr);
    if (s == MailboxStatus::kOk) {
      *caps &= ~sriov_cap::kRuntime;
      break;
    }
    if (s == MailboxStatus::kUnrecoverable) [[unlikely]] break;
  }
  return s;
}

MailboxStatus AmdCoreVfMailbox::request_init_data(InitDataLocation* location) {
  MailboxReply reply;
  const MailboxStatus s = request(MailboxRequest::kReqGpuInitData, 0, kInitDataFormatV2, 0, &reply);
  if (s != MailboxStatus::kOk) return s;
  InitDataLocation out;
  if (reply.dw[1] == kInitDataFormatV2) {
    out.version = kInitDataFormatV2;
    out.vram_offset = reply.dw[2];
    // RCV_DW3 is the size in KiB; a size that does not fit 32 bits of bytes is refused.
    if (reply.dw[3] > 0xFFFFFFFFu / 1024) [[unlikely]] return MailboxStatus::kFailed;
    out.bytes = reply.dw[3] * 1024;
  }
  *location = out;
  return MailboxStatus::kOk;
}

MailboxStatus AmdCoreVfMailbox::handle_flr() {
  MailboxReply reply;
  const MailboxStatus s = request(MailboxRequest::kReadyToReset, 0, 0, 0, &reply);
  if (s != MailboxStatus::kOk) [[unlikely]] return s;
  kernel::ScopedMutex guard(lock_);
  for (uint32_t i = 0; i < kFlrPolls; ++i) {
    if (mmio_.read(mailbox_reg::kReceiveDw0) == uint32_t(MailboxEvent::kFlrNotificationCmpl)) {
      mmio_.space().write8(mailbox_reg::kReceiveControlByte, mailbox_reg::kReceiveAcknowledge);
      return MailboxStatus::kOk;
    }
    mmio_.time().delay_us(kReplyPollUs);
  }
  return MailboxStatus::kTimeout;
}

uint32_t AmdCoreVfMailbox::received_event() { return mmio_.read(mailbox_reg::kReceiveDw0); }

void AmdCoreVfMailbox::acknowledge_received() {
  mmio_.space().write8(mailbox_reg::kReceiveControlByte, mailbox_reg::kReceiveAcknowledge);
}

void AmdCoreVfMailbox::set_interrupts(bool on_received, bool on_acknowledge) {
  mmio_.write(mailbox_reg::kIntCntl, (on_received ? mailbox_reg::kIntOnValid : 0) | (on_acknowledge ? mailbox_reg::kIntOnAcknowledge : 0));
}

}  // namespace hardware::amd_core
