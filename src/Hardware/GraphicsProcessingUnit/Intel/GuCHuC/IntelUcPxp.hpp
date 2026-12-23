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

// PXP, the protected Xe path (docs/Hardware/Intel/GuCHuC.GscServices.md 1): the key manager ("KCR") registers and interrupts, the PXP
// firmware commands of API 4.2 (sent through the mei PXP client: Tiger Lake, Alder Lake, DG2) and 4.3 (sent to the GSC through the GSCCS:
// Meteor Lake and later), the readiness rules, the default ARB session (id 0xF) started on first use, and its termination (a video-engine
// batch, KCR_SIP, KCR_GLOBAL_TERMINATE, "invalidate stream key", the reset-complete interrupt), after a hardware or firmware termination
// interrupt and across suspend.
//
// Engines belong to the GT's submission code (integration request R7): the GSCCS kernel queue whose commands run from a private PPGTT
// (PXP commands to the GSC must come from PPGTT memory) with its input and output pages, and a video decode engine for the termination
// batch, in a context whose per-process HWSP the batch stores a scratch dword into. The mei PXP client (4.2) is integration request R8.
//
// The register space is the GT's BAR 0 view in which KCR (0x32000 on Gen12, 0x386000 on Meteor Lake and later) and the CRYPTO_RSVD
// interrupt registers are read at their absolute offsets, as the HECI blocks are (IntelUcGsc.hpp).
//
// Threads: start_session(), process_events(), suspend() and resume() take one mutex; handle_interrupt() only sets atomic bits and may run
// in the interrupt routine. A termination interrupt is acted on by process_events() (on a worker) or by the next start_session().
#pragma once
#include <stdint.h>
#include "Crypto/Random.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFirmwareImage.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcGsc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPlatform.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_uc {

// --- Registers (1.1)
inline constexpr uint32_t kKcrBaseGen12 = 0x32000, kKcrBaseMediaGt = 0x386000;
inline constexpr uint32_t kKcrInit = 0xF0, kKcrGlobalTerminate = 0xF8, kKcrSip = 0x260;
inline constexpr uint32_t kKcrInitAllowDisplayMeWrites = 1u << 14;   // masked register
inline constexpr uint32_t kCryptoRsvdIntrEnable = 0x190040, kCryptoRsvdIntrMask = 0x1900F0;
inline constexpr uint32_t kPxpIrqStateTerminated = 1u << 1, kPxpIrqFirmwareTerminate = 1u << 2, kPxpIrqResetComplete = 1u << 3;
inline constexpr uint32_t kPxpIrqAll = kPxpIrqStateTerminated | kPxpIrqFirmwareTerminate | kPxpIrqResetComplete;
inline constexpr uint32_t kPxpArbSession = 0xF;

// --- Firmware commands (1.2)
inline constexpr uint32_t kPxpApi42 = 0x00040002;   // kPxpApi43 is in IntelUcGsc.hpp
inline constexpr uint32_t kPxpCmdInitSession43 = 0x36, kPxpCmdInitSession42 = 0x1E, kPxpCmdInvalidateStreamKey = 0x07;
inline constexpr uint32_t kPxpProtectionModeArb = 2;
inline constexpr uint32_t kPxpInit43InputBytes = 60, kPxpInit43OutputBytes = 32;   // after the 16-byte PXP header
inline constexpr uint32_t kPxpInit42InputBytes = 8;
inline constexpr uint32_t kPxpInvalidateInputBytes = 12, kPxpInvalidateOutputBytes = 4;
inline constexpr uint32_t kPxpStatusWrongApi = 0x1002, kPxpStatusNotReady = 0x100E;
inline constexpr uint32_t kPxpStatusPlatformConfigA = 0x101A, kPxpStatusPlatformConfigB = 0x101F, kPxpStatusPlatformConfigC = 0x1037;
// kPxpStatusSuccess and kPxpStatusNotPermitted are in IntelUcGsc.hpp.

// Stream id: bit 0 session valid, bit 1 application type (0 = display protected), 17:2 session id.
constexpr uint32_t uc_pxp_stream_id(uint32_t session) { return 1u | ((session & 0xFFFF) << 2); }

enum class UcPxpFirmwareStatus : uint8_t {
  Success,
  WrongApi,          // 0x1002
  NotReady,          // 0x100E
  PlatformConfig,    // 0x101A, 0x101F, 0x1037: PXP cannot work on this system
  NotPermitted,      // 0x4013
  Failure,           // any other non-zero status
};
UcPxpFirmwareStatus uc_pxp_classify_status(uint32_t status);

// Writes a whole PXP command (16-byte header and input) into `out`. False if it does not fit.
[[nodiscard]] bool uc_pxp_write_init43(ByteWriter& out, uint32_t session);
[[nodiscard]] bool uc_pxp_write_init42(ByteWriter& out, uint32_t session);
[[nodiscard]] bool uc_pxp_write_invalidate(ByteWriter& out, uint32_t api, uint32_t session);

struct UcPxpReplyHeader {
  uint32_t api = 0, command = 0, status = 0, length = 0;
};
// The 16-byte PXP header at the start of `reply`; false if it is shorter or `length` runs past it.
[[nodiscard]] bool uc_pxp_read_header(ConstByteView reply, UcPxpReplyHeader* out);

// --- The termination batch (1.5 step 1), for a video decode engine.
inline constexpr uint32_t kPxpTerminationBatchDwords = 22;
inline constexpr uint32_t kPxpHwspScratchByte = 0x100;
void uc_pxp_termination_batch(uint32_t session, uint32_t (&out)[kPxpTerminationBatchDwords]);

// --- Platform
// The KCR base of this GT, 0 when it has none (1.1): Gen12 integrated and DG2 at 0x32000 (API 4.2), the media GT of Meteor Lake and later
// integrated parts at 0x386000 (API 4.3).
uint32_t uc_pxp_kcr_base(const UcPlatform& platform);
// The PXP API the platform speaks, 0 when it has no PXP.
uint32_t uc_pxp_api(const UcPlatform& platform);

// What the GT owner knows about the device (1.3).
struct UcPxpEnvironment {
  uint8_t tiles = 1;
  bool has_gsccs = false;          // the media GT has its GSCCS engine
  bool has_mei_gsc_proxy = false;  // the mei GSC proxy driver exists on this system
};

// DRM_XE_DEVICE_QUERY_PXP_STATUS's values: -1 never, 0 not ready yet, 1 ready.
enum class UcPxpReadiness : int8_t { Never = -1, NotReady = 0, Ready = 1 };
// Panther Lake: GSC builds before this crash during invalidation (1.3).
inline constexpr uint16_t kPxpPantherLakeMinGscBuild = 1396;

// --- Timing (1.4)
inline constexpr uint64_t kPxpGscSubmitTimeoutUs = 250'000;
inline constexpr uint32_t kPxpPendingAttempts = 40;
inline constexpr uint64_t kPxpPendingDelayUs = 50'000;
inline constexpr uint64_t kPxpSessionStateTimeoutUs = 250;
inline constexpr uint64_t kPxpTerminationTimeoutUs = 500'000;
inline constexpr uint64_t kPxpPollUs = 10;
inline constexpr uint64_t kPxpResetCompletePollUs = 1'000;

// The engines the GT's submission code gives PXP (integration request R7).
class IUcPxpEngines {
 public:
  // GSCCS on the private-PPGTT kernel queue; the batch's addresses are the PPGTT addresses of UcPxpBuffers.
  [[nodiscard]] virtual UcGscEngineResult run_gsc(ArrayView<const uint32_t> batch, uint64_t timeout_us) = 0;
  // A video decode engine; the batch stores into the context's per-process HWSP (kPxpHwspScratchByte).
  [[nodiscard]] virtual UcGscEngineResult run_video(ArrayView<const uint32_t> batch, uint64_t timeout_us) = 0;

 protected:
  ~IUcPxpEngines() = default;
};

// The GSCCS queue's input and output pages (1.4 step 1): at least 4 KiB each, mapped uncached for the CPU, at `*_address` in the queue's
// private PPGTT.
struct UcPxpBuffers {
  ByteView input;
  uint64_t input_address = 0;
  ByteView output;
  uint64_t output_address = 0;
};

// The mei PXP client of API 4.2 (integration request R8): the CSME on integrated parts, the GSC's HECI on DG2.
class IUcPxpMeiClient {
 public:
  virtual bool bound() = 0;
  // Sends `request` and receives the reply into `reply`; `received` gets its length.
  [[nodiscard]] virtual bool exchange(ConstByteView request, ByteView reply, uint32_t* received) = 0;

 protected:
  ~IUcPxpMeiClient() = default;
};

enum class UcPxpStatus : uint8_t {
  Ok,
  NotSupported,      // no PXP on this GT, or the environment rules it out for good (readiness Never)
  NotReady,          // GSC, proxy or HuC not there yet; the firmware said "not ready"
  BadConfig,         // buffers smaller than 4 KiB, or no engine/client for the platform's API
  EngineTimeout,
  EngineError,
  BadReply,          // GSC header or PXP header wrong, reply too short
  Pending,           // still "pending" after kPxpPendingAttempts submissions
  FirmwareError,     // the firmware reported a failure status
  PlatformConfig,    // the firmware reported a key configuration problem: PXP is off for good
  SessionTimeout,    // KCR_SIP bit 15 did not change within 250 us
  TerminationTimeout,// no reset-complete interrupt within 500 ms
  Suspended,         // between suspend() and resume()
  Broken,            // an earlier termination failed; only resume() (a fresh KCR_INIT) tries again
  RandomFailed,      // no random host session handle
};
const char* uc_pxp_status_name(UcPxpStatus status);

enum class UcPxpState : uint8_t { Off, Ready, Active, Suspended, Broken, Disabled };

class UcPxp {
 public:
  // API 4.3 (Meteor Lake and later). `gsc` gives the readiness of 1.3.
  UcPxp(driver::IRegisterSpace& gt, driver::ITimeSource& time, const UcPlatform& platform, const UcPxpEnvironment& environment, UcGsc& gsc,
        IUcPxpEngines& engines, const UcPxpBuffers& buffers, crypto::IRandom& random);
  // API 4.2 (Tiger Lake, Alder Lake, DG2).
  UcPxp(driver::IRegisterSpace& gt, driver::ITimeSource& time, const UcPlatform& platform, IUcPxpMeiClient& client, IUcPxpEngines& engines);
  UcPxp(const UcPxp&) = delete;
  UcPxp& operator=(const UcPxp&) = delete;

  uint32_t api() const { return api_; }
  uint32_t kcr_base() const { return kcr_; }
  UcPxpReadiness readiness();

  // 1.4 step 1: KCR_INIT, the interrupt enables and the host session handle. Ready afterwards.
  [[nodiscard]] UcPxpStatus init();
  // Interrupt enables off, KCR state left as it is.
  void fini();
  // 1.4 steps 2 and 3, first running a termination an interrupt asked for. Active afterwards.
  [[nodiscard]] UcPxpStatus start_session();
  // 1.5 for the ARB session, on request (the owner's "end protected content").
  [[nodiscard]] UcPxpStatus terminate();
  // The KCR interrupt (class "other", instance 4) with its vector. True when process_events() must run (bits 1 or 2).
  bool handle_interrupt(uint32_t vector);
  // Runs the termination a hardware or firmware termination interrupt asked for.
  [[nodiscard]] UcPxpStatus process_events();
  // 1.5, last paragraph: keys are lost; an active session's objects become invalid now.
  void suspend();
  // KCR_INIT again, then the termination flow if a session was active before suspend().
  [[nodiscard]] UcPxpStatus resume();

  UcPxpState state();
  // Bumped whenever the ARB session's key is lost: protected objects created under an older instance must fail.
  uint32_t key_instance() const { return __atomic_load_n(&key_instance_, __ATOMIC_ACQUIRE); }
  uint64_t host_session() const { return host_session_; }

 private:
  [[nodiscard]] UcPxpStatus check_ready_locked();
  [[nodiscard]] UcPxpStatus send_locked(ConstByteView request, uint32_t command, uint32_t min_reply, UcPxpReplyHeader* reply);
  [[nodiscard]] UcPxpStatus send_gsc_locked(ConstByteView request, ByteView reply, uint32_t* reply_bytes);
  [[nodiscard]] UcPxpStatus terminate_locked();
  [[nodiscard]] bool wait_session(bool in_play);
  void lose_key_locked();
  void enable_hardware();

  driver::IRegisterSpace& gt_;
  driver::ITimeSource& time_;
  const UcPlatform platform_;
  const UcPxpEnvironment environment_;
  UcGsc* const gsc_;
  IUcPxpMeiClient* const mei_;
  IUcPxpEngines& engines_;
  const UcPxpBuffers buffers_;
  crypto::IRandom* const random_;
  const uint32_t api_, kcr_;
  kernel::Mutex mutex_;
  UcPxpState state_ = UcPxpState::Off;
  bool terminate_on_resume_ = false;
  uint64_t host_session_ = 0;
  uint32_t pending_events_ = 0;    // atomic: interrupt bits 1 and 2 not yet acted on
  uint32_t reset_complete_ = 0;    // atomic: interrupt bit 3 seen
  uint32_t key_instance_ = 1;      // atomic
  uint8_t request_[256] = {};
  uint8_t reply_[256] = {};
};

}  // namespace hardware::intel_uc
