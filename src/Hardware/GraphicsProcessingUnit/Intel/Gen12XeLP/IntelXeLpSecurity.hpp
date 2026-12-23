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

// The security blocks of docs/Hardware/Intel/Gen12XeLP.md: protected content on the integrated parts (13.3) and the DG1 graphics security
// controller's HECI2 interface (13.4). Registers from IntelXeLpBlocks.hpp (generated from 13.3 and 13.4).
//
// PXP: the session protocol itself (the MEI "PXP" client messages, the arbitration session, the termination flow) is the GuCHuC unit's
// intel_uc::UcPxp (API 4.2), which this unit builds on; what is here is the part 13.3 gives for these parts: which parts have PXP, KCR_INIT
// and the session waits with 13.3's 250 ms, the termination batch exactly as 13.3 lists it, and the crypto interrupt bank (class "other",
// instance 4) with its three events.
//
// GSC (DG1): the graphics driver only describes the HECI2 interface to the separate MEI driver and forwards its interrupt (13.4); the host
// reset and ready handshake below is what that driver's first step is, kept here so the unit can check the interface answers (18 item 18).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpBlocks.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_xelp {

// ---------------------------------------------------------------- 13.3 PXP
namespace pxp {
inline constexpr uint32_t kKcrInitAllowDisplayMeWrites = 1u << 14;     // KCR_INIT, masked
inline constexpr uint32_t kArbSession = 0xf;
inline constexpr uint64_t kSessionTimeoutUs = 250'000;                  // 13.3: 250 ms for KCR_SIP to change
inline constexpr uint64_t kPollUs = 100;
inline constexpr uint32_t kMfxWait = 0x68000300;                         // MFX_WAIT with PXP and MFX sync
inline constexpr uint32_t kFlushProtectionOff = 0x13000001;              // MI_FLUSH_DW, address 0, data 0
inline constexpr uint32_t kSetAppId = 0x07000000;
inline constexpr uint32_t kFlushProtectedStore = 0x13604001;             // protected memory (22), store index (21), store dword
inline constexpr uint32_t kHwspScratchAddress = 0x184;                   // status page dword 0x60 | the GGTT bit (2)
inline constexpr uint32_t kCryptoKeyExchange = 0x76090000;
inline constexpr uint32_t kTerminationDwords = 16;                       // the 14 of 13.3, MI_BATCH_BUFFER_END and a MI_NOOP
// Interrupt events (bits 31:16 of the crypto bank's enable and mask registers).
inline constexpr uint32_t kEventStateTerminated = 1u << 1, kEventAppTerminated = 1u << 2, kEventResetComplete = 1u << 3;
inline constexpr uint32_t kEvents = kEventStateTerminated | kEventAppTerminated | kEventResetComplete;
inline constexpr uint32_t kInterruptInstance = 4;                        // class "other", instance 4 (KCR)
}  // namespace pxp

// The termination batch of 13.3 for `session` (0 to 127, the MI_SET_APPID field), on a video-decode context of the kernel's own.
// BadArgument for a session above 127, NoSpace (nothing written) without room for kTerminationDwords.
[[nodiscard]] intel_mem::MemStatus emit_pxp_termination(intel_mem::IntelMemCommandWriter& w, uint32_t session);

struct XeLpPxpEvents {
  bool terminated = false;       // bit 1 or bit 2: PXP inactive at once, protected objects invalid, run the termination
  bool reset_complete = false;   // bit 3: the termination is complete
};
XeLpPxpEvents decode_pxp_events(uint32_t vector);

class XeLpPxpHardware {
 public:
  XeLpPxpHardware(driver::IRegisterSpace& bar0, driver::ITimeSource& time) : bar0_(bar0), time_(time) {}
  // Start (13.3): KCR_INIT bit 14, masked. The session itself is created by the firmware (UcPxp).
  void allow_protected_writes();
  // KCR_SIP bit `session` set (`in_play`) or clear within 250 ms. Timeout otherwise, Dead for all-ones.
  [[nodiscard]] intel_mem::MemStatus wait_session(uint32_t session, bool in_play);
  // After the per-session termination: KCR_GLOBAL_TERMINATE = 1.
  void terminate_all();
  // The crypto bank: the three events enabled and unmasked, or everything disabled and masked.
  void enable_interrupts();
  void disable_interrupts();

 private:
  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
};

// ---------------------------------------------------------------- 13.4 DG1 GSC HECI2
namespace heci {
inline constexpr uint32_t kCsrInterruptEnable = 1u << 0, kCsrInterruptStatus = 1u << 1, kCsrInterruptGenerate = 1u << 2;
inline constexpr uint32_t kCsrReady = 1u << 3, kCsrReset = 1u << 4;
inline constexpr uint32_t kHeci2Interrupt = 1u << 14;     // bit 15 - n of the GUnit/CSME bank, n = 1
inline constexpr uint32_t kInterruptInstance = 6;         // class "other", instance 6
// 13.4 gives no time limits for the firmware's side of the reset; the unit allows 2 s for each of its two waits (status file).
inline constexpr uint64_t kResetTimeoutUs = 2'000'000, kPollUs = 1'000;
}  // namespace heci

// What the MEI driver is given for the interface (the "mei-gscfi" auxiliary device of 13.4).
struct XeLpHeciDevice {
  uint64_t physical = 0;     // BAR 0 + 0x259000
  uint32_t bytes = 0;        // 0xffc
  uint32_t interrupt_class_instance = heci::kInterruptInstance;
  uint32_t interrupt_bit = heci::kHeci2Interrupt;
};
// The HECI2 device of a part: false where the part has none (every part but DG1).
[[nodiscard]] bool heci2_device(const XeLpFeatures& features, uint64_t bar0_physical, XeLpHeciDevice* out);

// The MEI driver's side of the interrupt: called from the GT's interrupt thread when the HECI2 bit arrives.
class IXeLpHeciClient {
 public:
  virtual void heci_interrupt() = 0;

 protected:
  ~IXeLpHeciClient() = default;
};

class XeLpGscHeci {
 public:
  // `bar0` is the whole register BAR (the interface lies at 0x259000, the bank registers at 0x190044 / 0x1900f4).
  XeLpGscHeci(driver::IRegisterSpace& bar0, driver::ITimeSource& time) : bar0_(bar0), time_(time) {}
  // The interrupt bank: HECI2's bit enabled and unmasked (all else masked), or disabled and masked.
  void enable_interrupt();
  void disable_interrupt();
  void attach(IXeLpHeciClient* client) { client_ = client; }
  // The identity vector of class "other", instance 6: forwarded to the client when HECI2's bit is set. True if forwarded.
  bool forward(uint32_t vector);
  // The host reset and ready handshake: H_CSR reset with interrupt-generate, the firmware's ready bit (ME_CSR_HA bit 3) cleared, the
  // reset released, the ready bit set again, then H_CSR ready with interrupts enabled. Timeout at the step that ran out, Dead for an
  // all-ones interface.
  [[nodiscard]] intel_mem::MemStatus host_reset();
  // FWSTS1 to FWSTS6 (index 1 to 6); all-ones for another index.
  uint32_t firmware_status(uint32_t index);
  bool firmware_ready();

 private:
  uint32_t csr();
  void write_csr(uint32_t value);
  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  IXeLpHeciClient* client_ = nullptr;
};

}  // namespace hardware::intel_xelp
