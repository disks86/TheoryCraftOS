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

// The PXP arbitration session of docs/Hardware/Intel/Gen12XeLP.md 13.3 on the integrated Xe-LP parts.
//
//   start      KCR_INIT bit 14 (masked), the CSME's "initialise session" (0x1e: protection mode 2, session 0xf) through the MEI "PXP"
//              client, then KCR_SIP bit 15 within 250 ms
//   terminate  the termination batch of 13.3 on a video decode context of the kernel's own (IntelXeLpGt::run_kernel_batch), KCR_SIP
//              bit 15 clear within 250 ms, KCR_GLOBAL_TERMINATE = 1, "invalidate stream key" (0x7, reply of one dword); the
//              state-reset-complete event (bit 3) completes it
//   events     bits 1 and 2 of the crypto bank: PXP inactive at once (every protected object of the older key instance is invalid), then
//              the termination; bit 3: the termination is complete
//
// The messages are the GuCHuC unit's API 4.2 encoders (uc_pxp_write_init42, uc_pxp_write_invalidate, uc_pxp_read_header) and its
// transport interface (IUcPxpMeiClient); the timeouts and the batch are this unit's (13.3), not UcPxp's (status file, R8).
//
// Choices where 13.3 is silent (status file, open gaps): the batch is given the video class's preemption timeout of 10.7; a start after a
// termination waits up to the session timeout (250 ms) for the reset-complete event; a resume after a suspend that lost an active session
// runs the termination before the next start, so the firmware forgets the session too.
//
// Threads: start_session(), terminate(), process_events(), suspend(), resume(), init() and fini() take one mutex; handle_interrupt() only
// touches atomics and may run in the interrupt routine; key_instance() and active() are lock-free reads.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpSecurity.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPxp.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_xelp {

// Where the termination batch runs: a video decode engine of the GT.
class IXeLpPxpEngine {
 public:
  [[nodiscard]] virtual intel_mem::MemStatus run_video_batch(ArrayView<const uint32_t> batch, uint64_t timeout_us) = 0;

 protected:
  ~IXeLpPxpEngine() = default;
};

// The GT's kernel batches (IntelXeLpGt::run_kernel_batch on the first video decode engine).
class XeLpGtPxpEngine final : public IXeLpPxpEngine {
 public:
  explicit XeLpGtPxpEngine(IntelXeLpGt& gt) : gt_(gt) {}
  [[nodiscard]] intel_mem::MemStatus run_video_batch(ArrayView<const uint32_t> batch, uint64_t timeout_us) override {
    return gt_.run_kernel_batch(intel_mem::EngineClass::Video, batch, timeout_us);
  }

 private:
  IntelXeLpGt& gt_;
};

enum class XeLpPxpStatus : uint8_t {
  Ok,
  NotSupported,     // the part has no PXP (DG1)
  NotReady,         // init() not run, the MEI client not bound, the firmware not ready, a termination not complete yet
  Suspended,        // between suspend() and resume()
  Disabled,         // the firmware reported a platform configuration (KF1) problem: PXP is off for good
  Broken,           // a termination did not finish; only resume() or init() tries again
  TransportError,   // the MEI exchange failed
  BadReply,         // a reply shorter than its header or length, for another command, or without the dword "invalidate" returns
  WrongApi,         // 0x1002
  NotPermitted,     // 0x4013
  FirmwareError,    // any other non-zero status
  SessionTimeout,   // KCR_SIP bit 15 did not change within 250 ms
  EngineTimeout,    // the termination batch did not finish
  EngineError,      // the termination batch could not run
  Dead,             // KCR_SIP read all-ones
};
const char* xelp_pxp_status_name(XeLpPxpStatus status);

enum class XeLpPxpState : uint8_t { Off, Ready, Active, Terminating, Suspended, Broken, Disabled };

class XeLpPxpSession {
  // Room for one request or reply: the 16-byte header and the largest payload of 13.3 (8 bytes for "initialise", 12 for "invalidate").
  static constexpr uint32_t kMessageBytes = 64;

 public:
  // `bar0`: the register BAR (KCR at 0x32000, the crypto bank at 0x190040 / 0x1900f0), with the forcewake its owner needs.
  XeLpPxpSession(const XeLpFeatures& features, driver::IRegisterSpace& bar0, driver::ITimeSource& time, intel_uc::IUcPxpMeiClient& client,
                 IXeLpPxpEngine& engine);
  XeLpPxpSession(const XeLpPxpSession&) = delete;
  XeLpPxpSession& operator=(const XeLpPxpSession&) = delete;

  bool supported() const { return supported_; }
  // The crypto bank's three events enabled and unmasked; Ready afterwards (a Disabled session stays so).
  [[nodiscard]] XeLpPxpStatus init();
  // The events disabled and masked; Off (the key state is left as it is).
  void fini();
  // The arbitration session started (Active), first running a termination an event asked for. Ok at once when already active.
  [[nodiscard]] XeLpPxpStatus start_session();
  // The session ended on request (13.3's termination).
  [[nodiscard]] XeLpPxpStatus terminate();
  // The identity vector of class "other", instance 4. True when process_events() must run (bit 1 or 2).
  bool handle_interrupt(uint32_t vector);
  // The termination events 1 and 2 asked for.
  [[nodiscard]] XeLpPxpStatus process_events();
  // Keys are lost across the power transition: an active session's objects become invalid now.
  void suspend();
  // The events enabled again; a session that was active before suspend() is terminated.
  [[nodiscard]] XeLpPxpStatus resume();

  XeLpPxpState state();
  bool active() const { return __atomic_load_n(&active_, __ATOMIC_ACQUIRE) != 0; }
  // Bumped whenever the session's key is lost: protected objects created under an older instance must fail.
  uint32_t key_instance() const { return __atomic_load_n(&key_instance_, __ATOMIC_ACQUIRE); }
  // How long the termination batch may run (10.7: the video class's preemption timeout).
  static uint64_t batch_timeout_us();

 private:
  [[nodiscard]] XeLpPxpStatus check_usable_locked() const;
  [[nodiscard]] XeLpPxpStatus exchange_locked(uint32_t request_bytes, uint32_t command, uint32_t min_payload);
  [[nodiscard]] XeLpPxpStatus terminate_locked();
  [[nodiscard]] XeLpPxpStatus await_reset_complete_locked();
  void lose_key();

  XeLpPxpHardware hardware_;
  driver::ITimeSource& time_;
  intel_uc::IUcPxpMeiClient& client_;
  IXeLpPxpEngine& engine_;
  const bool supported_;
  kernel::Mutex mutex_;
  XeLpPxpState state_ = XeLpPxpState::Off;
  bool terminate_on_resume_ = false;
  uint32_t active_ = 0;            // atomic: the session is in play
  uint32_t pending_ = 0;           // atomic: event 1 or 2 not yet acted on
  uint32_t reset_complete_ = 0;    // atomic: event 3 seen since the last termination started
  uint32_t key_instance_ = 1;      // atomic
  uint8_t request_[kMessageBytes] = {};
  uint8_t reply_[kMessageBytes] = {};
};

}  // namespace hardware::intel_xelp
