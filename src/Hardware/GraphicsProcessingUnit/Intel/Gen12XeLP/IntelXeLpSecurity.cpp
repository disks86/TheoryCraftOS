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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpSecurity.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpRegisters.hpp"

namespace hardware::intel_xelp {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;

namespace {
constexpr uint32_t kBatchEnd = 0x05000000, kNoop = 0;
constexpr uint32_t kEventShift = 16;
}  // namespace

// ---------------------------------------------------------------- 13.3

MemStatus emit_pxp_termination(IntelMemCommandWriter& w, uint32_t session) {
  if (session > 0x7f) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(pxp::kTerminationDwords)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  const uint32_t batch[pxp::kTerminationDwords] = {
      pxp::kMfxWait,                                                     // 1
      pxp::kFlushProtectionOff, 0, 0,                                    // 2
      pxp::kSetAppId | session,                                          // 3
      pxp::kMfxWait,                                                     // 4
      pxp::kFlushProtectedStore, pxp::kHwspScratchAddress, 0,            // 5
      pxp::kMfxWait,                                                     // 6
      pxp::kCryptoKeyExchange, 0,                                        // 7
      pxp::kMfxWait, 0,                                                  // 8
      kBatchEnd, kNoop,                                                  // the end of the batch (not in 13.3's table)
  };
  return w.emit(ArrayView<const uint32_t>(batch, pxp::kTerminationDwords)) ? MemStatus::Ok : MemStatus::NoSpace;
}

XeLpPxpEvents decode_pxp_events(uint32_t vector) {
  XeLpPxpEvents e;
  e.terminated = (vector & (pxp::kEventStateTerminated | pxp::kEventAppTerminated)) != 0;
  e.reset_complete = (vector & pxp::kEventResetComplete) != 0;
  return e;
}

void XeLpPxpHardware::allow_protected_writes() {
  bar0_.write32(reg::kcr::kKcrInit, (pxp::kKcrInitAllowDisplayMeWrites << 16) | pxp::kKcrInitAllowDisplayMeWrites);
}

MemStatus XeLpPxpHardware::wait_session(uint32_t session, bool in_play) {
  if (session > 31) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t bit = 1u << session;
  uint32_t last = 0;
  bool dead = false;
  // An all-ones read is a device that stopped answering, not a session in play: the wait ends at once.
  const bool done = driver::IRegisterSpace::poll(time_, pxp::kSessionTimeoutUs, pxp::kPollUs, [&] {
    last = bar0_.read32(reg::kcr::kKcrSip);
    dead = last == 0xFFFFFFFFu;
    return dead || (last & bit) == (in_play ? bit : 0u);
  });
  if (dead) [[unlikely]] return MemStatus::Dead;
  return done ? MemStatus::Ok : MemStatus::Timeout;
}

void XeLpPxpHardware::terminate_all() { bar0_.write32(reg::kcr::kKcrGlobalTerminate, 1); }

void XeLpPxpHardware::enable_interrupts() {
  bar0_.write32(reg::kCryptoRsvdIntrEnable, pxp::kEvents << kEventShift);
  bar0_.write32(reg::kCryptoRsvdIntrMask, ~(pxp::kEvents << kEventShift));
}

void XeLpPxpHardware::disable_interrupts() {
  bar0_.write32(reg::kCryptoRsvdIntrEnable, 0);
  bar0_.write32(reg::kCryptoRsvdIntrMask, 0xFFFFFFFFu);
}

// ---------------------------------------------------------------- 13.4

bool heci2_device(const XeLpFeatures& features, uint64_t bar0_physical, XeLpHeciDevice* out) {
  if (!features.gsc_heci || !out || bar0_physical == 0) [[unlikely]] return false;
  XeLpHeciDevice d;
  d.physical = bar0_physical + reg::heci::kHeci2Base;
  d.bytes = reg::heci::kInterfaceLength;
  *out = d;
  return true;
}

void XeLpGscHeci::enable_interrupt() {
  bar0_.write32(reg::kGunitCsmeIntrEnable, heci::kHeci2Interrupt);
  bar0_.write32(reg::kGunitCsmeIntrMask, ~heci::kHeci2Interrupt);
}

void XeLpGscHeci::disable_interrupt() {
  bar0_.write32(reg::kGunitCsmeIntrEnable, 0);
  bar0_.write32(reg::kGunitCsmeIntrMask, 0xFFFFFFFFu);
}

bool XeLpGscHeci::forward(uint32_t vector) {
  if ((vector & heci::kHeci2Interrupt) == 0 || !client_) return false;
  client_->heci_interrupt();
  return true;
}

uint32_t XeLpGscHeci::csr() { return bar0_.read32(reg::heci::kHeci2Base + reg::heci::kHCsr); }

// Interrupt status is write-1-to-clear: it is never written back by accident.
void XeLpGscHeci::write_csr(uint32_t value) { bar0_.write32(reg::heci::kHeci2Base + reg::heci::kHCsr, value & ~heci::kCsrInterruptStatus); }

MemStatus XeLpGscHeci::host_reset() {
  const uint32_t me = reg::heci::kHeci2Base + reg::heci::kMeCsrHa;
  const uint32_t first = csr();
  if (first == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  // Reset with interrupt-generate, interrupts off and the host not ready.
  write_csr((first | heci::kCsrReset | heci::kCsrInterruptGenerate) & ~(heci::kCsrInterruptEnable | heci::kCsrReady));
  uint32_t last = 0;
  if (!bar0_.poll32(me, heci::kCsrReady, 0, time_, heci::kResetTimeoutUs, heci::kPollUs, &last)) [[unlikely]]
    return last == 0xFFFFFFFFu ? MemStatus::Dead : MemStatus::Timeout;
  // Out of reset; the firmware comes back ready.
  write_csr((csr() & ~heci::kCsrReset) | heci::kCsrInterruptGenerate);
  // All-ones would look ready: it ends the wait as a dead interface.
  const bool ready = driver::IRegisterSpace::poll(time_, heci::kResetTimeoutUs, heci::kPollUs, [&] {
    last = bar0_.read32(me);
    return last == 0xFFFFFFFFu || (last & heci::kCsrReady) != 0;
  });
  if (last == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  if (!ready) [[unlikely]] return MemStatus::Timeout;
  write_csr((csr() & ~heci::kCsrReset) | heci::kCsrReady | heci::kCsrInterruptEnable | heci::kCsrInterruptGenerate);
  return MemStatus::Ok;
}

uint32_t XeLpGscHeci::firmware_status(uint32_t index) {
  constexpr uint32_t kOffsets[] = {reg::heci::kFwsts1, reg::heci::kFwsts2, reg::heci::kFwsts3,
                                   reg::heci::kFwsts4, reg::heci::kFwsts5, reg::heci::kFwsts6};
  if (index < 1 || index > 6) [[unlikely]] return 0xFFFFFFFFu;
  return bar0_.read32(reg::heci::kHeci2Base + kOffsets[index - 1]);
}

bool XeLpGscHeci::firmware_ready() {
  const uint32_t v = bar0_.read32(reg::heci::kHeci2Base + reg::heci::kMeCsrHa);
  return v != 0xFFFFFFFFu && (v & heci::kCsrReady) != 0;
}

}  // namespace hardware::intel_xelp
