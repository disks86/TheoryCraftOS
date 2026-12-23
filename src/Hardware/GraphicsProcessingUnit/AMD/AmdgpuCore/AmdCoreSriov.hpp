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

// SR-IOV virtual functions (docs/Hardware/AMD/AmdgpuCore.md 6.7 and 7.1 step 2): the capability word and its detection, the choice of the
// path a register access takes on a VF (direct, through the RLC, or through the KIQ), the RLCG protocol of GC 9 to GC 12.0, the VFi
// protocol of GC 12.1, and the mailbox through which a VF asks the host for exclusive access, init data and resets.
//
// Locking: AmdCoreRlcg and AmdCoreVfi hold their own kernel::Mutex across a whole exchange (6.7: "one lock covers the whole exchange");
// AmdCoreVfMailbox holds one across a whole request (send, acknowledge and reply). All of them sleep between polls, so they are for
// thread context only.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_core {

// --- capability word (6.7) -------------------------------------------------------------------------------------------------------------
namespace sriov_cap {
inline constexpr uint32_t kVbios = 1u << 0;           // SR-IOV video BIOS
inline constexpr uint32_t kIovEnabled = 1u << 1;
inline constexpr uint32_t kIsVf = 1u << 2;
inline constexpr uint32_t kPassthrough = 1u << 3;
inline constexpr uint32_t kRuntime = 1u << 4;         // not in exclusive ("full") access
inline constexpr uint32_t kMmioProtection = 1u << 5;
}  // namespace sriov_cap

// RCC_IOV_FUNC_IDENTIFIER (7.1 step 2): bit 0 this function is a VF, bit 31 IOV enabled.
inline constexpr uint32_t kIovFuncIsVf = 1u << 0;
inline constexpr uint32_t kIovFuncIovEnabled = 1u << 31;

// 7.1 step 2: the capability word from RCC_IOV_FUNC_IDENTIFIER (its value as read; the register's word offset is per NBIO version and
// is not in the document, so the caller reads it). Neither bit set but a hypervisor present: passed through. A VF starts in runtime mode
// (it holds no exclusive access until it asks the host for it). A register that reads all-ones (no device) gives 0.
uint32_t detect_virtualization(uint32_t iov_func_identifier, bool hypervisor_present);
constexpr bool sriov_is_vf(uint32_t caps) { return (caps & sriov_cap::kIsVf) != 0; }
constexpr bool sriov_runtime(uint32_t caps) { return (caps & (sriov_cap::kIsVf | sriov_cap::kRuntime)) == (sriov_cap::kIsVf | sriov_cap::kRuntime); }
constexpr bool sriov_passthrough(uint32_t caps) { return (caps & sriov_cap::kPassthrough) != 0; }

// The register-access feature word the host gives in its init data (6.7).
namespace reg_access_feature {
inline constexpr uint32_t kIhRbCntlThroughPsp = 1u << 0;
inline constexpr uint32_t kMmhubThroughRlc = 1u << 1;
inline constexpr uint32_t kGcThroughRlc = 1u << 2;
inline constexpr uint32_t kL1TlbCntlThroughPsp = 1u << 3;
inline constexpr uint32_t kSqConfig1ThroughRlc = 1u << 4;
}  // namespace reg_access_feature

// --- the access path on a VF (6.7 "Access rules") ----------------------------------------------------------------------------------------
enum class RlcCommand : uint8_t { kGcWrite = 0x0, kGcRead = 0x1, kMmhubWrite = 0x2, kLegacyGcWrite = 0x8 };
enum class RegisterClass : uint8_t { kGc, kMmhub, kOther };
enum class VfPath : uint8_t { kDirect, kRlc, kKiq };
// Which RLC interface the part has: RLCG (GC 9 to GC 12.0, when the host supports it), VFi (GC 12.1 and later), or none.
enum class RlcInterface : uint8_t { kNone, kRlcg, kVfi };
RlcInterface rlc_interface(IpVersion gc, bool host_supports_rlcg);

struct VfAccess {
  RegisterClass register_class = RegisterClass::kOther;
  bool write = false;
  bool marked_for_rlc = false;   // the caller's code marks this access as one the RLC must make (6.7, "marked for the RLC")
};
struct VfRoute {
  VfPath path = VfPath::kDirect;
  RlcCommand command = RlcCommand::kGcWrite;   // when path is kRlc
};
// The table of 6.7: bare metal and passed-through functions are direct; a VF in runtime mode goes through the KIQ (or MES, 6.8); a VF
// holding exclusive access goes through the RLC for what the host's feature word marks, directly otherwise. VFi accepts only "GC read"
// and "GC write", so MMHUB writes and legacy GC writes stay direct there.
VfRoute vf_route(uint32_t caps, uint32_t features, RlcInterface rlc, const VfAccess& access);

// --- RLCG (GC 9 to GC 12.0) -------------------------------------------------------------------------------------------------------------
enum class RlcgStatus : uint8_t {
  kOk,
  kBadRequest,      // an offset beyond bits 19:0, or a register that is not resolvable
  kTimeout,         // SCRATCH_REG1 bits 19:0 never read 0 (50000 polls, 10 us apart)
  kGateDisabled,    // status 0x04000000
  kWrongOperation,  // status 0x02000000
  kOutOfRange,      // status 0x01000000
  kFailed,          // another status bit of 27:24
};
// The registers of the exchange as absolute dword indices.
struct RlcgRegisters {
  uint32_t scratch0 = 0, scratch1 = 0, scratch2 = 0, scratch3 = 0;
  uint32_t grbm_gfx_index = 0, grbm_gfx_cntl = 0;
  uint32_t spare_int = 0;
};
// Resolves the registers of 6.7 for a GC version from the GC instance's segment bases. False for a GC version without RLCG (before GC 9,
// GC 12.1 and later) or bases that do not cover the segment.
[[nodiscard]] bool rlcg_registers(IpVersion gc, ArrayView<const uint32_t> gc_bases, RlcgRegisters* out);

class AmdCoreRlcg {
 public:
  static constexpr uint32_t kPolls = 50'000;
  static constexpr uint32_t kPollUs = 10;
  static constexpr uint32_t kOffsetMask = 0xFFFFF;
  static constexpr uint32_t kErrorMask = 0x0F000000;

  AmdCoreRlcg(AmdCoreMmio& mmio, const RlcgRegisters& registers) : mmio_(mmio), regs_(registers) {}
  AmdCoreRlcg(const AmdCoreRlcg&) = delete;
  AmdCoreRlcg& operator=(const AmdCoreRlcg&) = delete;

  // A write with "GC write", "MMHUB write" or "legacy GC write" (a write to GRBM_GFX_CNTL or GRBM_GFX_INDEX goes to SCRATCH_REG2/3 with no
  // handshake, and, for the legacy command, to the register itself too).
  [[nodiscard]] RlcgStatus write(uint32_t reg, uint32_t value, RlcCommand command);
  // A read with "GC read".
  [[nodiscard]] RlcgStatus read(uint32_t reg, uint32_t* value);

 private:
  RlcgStatus exchange(uint32_t reg, uint32_t value, RlcCommand command, uint32_t* result);

  AmdCoreMmio& mmio_;
  RlcgRegisters regs_;
  kernel::Mutex lock_;
};

// --- VFi (GC 12.1 and later) ------------------------------------------------------------------------------------------------------------
enum class VfiStatus : uint8_t { kOk, kTimeout, kInvalidCommand, kInvalidAddress, kError };
struct VfiRegisters {
  uint32_t cmd = 0, stat = 0, grbm_gfx_index = 0, grbm_gfx_cntl = 0, addr = 0, data = 0;   // the RLC_VFI_* set of one XCC
  // The dword indices of the GRBM_GFX_CNTL and GRBM_GFX_INDEX registers whose values the driver keeps instead of sending.
  uint32_t target_grbm_gfx_cntl = kNoRegisterWord, target_grbm_gfx_index = kNoRegisterWord;
  static constexpr uint32_t kNoRegisterWord = 0xFFFFFFFFu;
};
// RLC_VFI_CMD 0x099A to RLC_VFI_DATA 0x099F in GC segment 1 of the XCC whose bases are given. False when segment 1 is missing.
[[nodiscard]] bool vfi_registers(ArrayView<const uint32_t> xcc_gc_bases, uint32_t target_grbm_gfx_cntl, uint32_t target_grbm_gfx_index,
                                 VfiRegisters* out);

class AmdCoreVfi {
 public:
  static constexpr uint32_t kPolls = 100;
  static constexpr uint32_t kPollUs = 10;

  AmdCoreVfi(AmdCoreMmio& mmio, const VfiRegisters& registers) : mmio_(mmio), regs_(registers) {}
  AmdCoreVfi(const AmdCoreVfi&) = delete;
  AmdCoreVfi& operator=(const AmdCoreVfi&) = delete;

  [[nodiscard]] VfiStatus write(uint32_t reg, uint32_t value);
  [[nodiscard]] VfiStatus read(uint32_t reg, uint32_t* value);

 private:
  VfiStatus exchange(uint32_t reg, uint32_t value, bool read, uint32_t* result);

  AmdCoreMmio& mmio_;
  VfiRegisters regs_;
  uint32_t grbm_gfx_cntl_ = 0, grbm_gfx_index_ = 0;   // kept values (6.7 VFi step 1), under lock_
  kernel::Mutex lock_;
};

// --- the VF mailbox (6.7) -----------------------------------------------------------------------------------------------------------------
namespace mailbox_reg {
inline constexpr uint32_t kTransmitDw0 = 0xE56;   // .. 0xE59
inline constexpr uint32_t kReceiveDw0 = 0xE5A;    // .. 0xE5D
inline constexpr uint32_t kControl = 0xE5E;
inline constexpr uint32_t kIntCntl = 0xE5F;
inline constexpr uint32_t kTransmitControlByte = kControl * 4;       // 0x3978
inline constexpr uint32_t kReceiveControlByte = kControl * 4 + 1;    // 0x3979
inline constexpr uint8_t kTransmitValid = 1u << 0;
inline constexpr uint8_t kTransmitAcknowledged = 1u << 1;
inline constexpr uint8_t kReceiveAcknowledge = 2;
inline constexpr uint32_t kIntOnValid = 1u << 0;
inline constexpr uint32_t kIntOnAcknowledge = 1u << 1;
}  // namespace mailbox_reg

enum class MailboxRequest : uint8_t {
  kReqGpuInitAccess = 1,
  kRelGpuInitAccess = 2,
  kReqGpuFiniAccess = 3,
  kRelGpuFiniAccess = 4,
  kReqGpuResetAccess = 5,
  kReqGpuInitData = 6,
  kLogVfError = 200,
  kReadyToReset = 201,
  kRasPoison = 202,
  kReqRasErrorCount = 203,
  kReqRasCperDump = 204,
  kReqRasBadPages = 205,
  kReqRasChkCriti = 206,
  kReqRasRemoteCmd = 207,
  kReqPtlUpdate = 208,
};
enum class MailboxEvent : uint8_t {
  kClrMsgBuf = 0,
  kReadyToAccessGpu = 1,
  kFlrNotification = 2,
  kFlrNotificationCmpl = 3,
  kSuccess = 4,
  kFail = 5,
  kQueryAlive = 6,
  kReqGpuInitDataReady = 7,
  kRasPoisonReady = 8,
  kPfSoftFlrNotification = 9,
  kRasErrorDetected = 10,
  kRasErrorCountReady = 11,
  kRasCperDumpReady = 14,
  kRasBadPagesReady = 15,
  kRasBadPagesNotification = 16,
  kUnrecovErrNotification = 17,
  kReqRasChkCritiReady = 18,
  kReqRasRemoteCmdReady = 19,
  kPtlUpdateReady = 20,
  kTextMessage = 255,
};
// The event a request waits for (6.7 table); empty when no reply is expected. RAS_POISON waits only when its DW1 is non-zero.
[[nodiscard]] Optional<MailboxEvent> mailbox_expected_event(MailboxRequest request, uint32_t dw1);
// A request code the table lists.
bool mailbox_request_known(uint32_t code);

enum class MailboxStatus : uint8_t {
  kOk,
  kTimeout,          // no expected event within 15 s on every attempt (or the host never cleared its acknowledge)
  kFailed,           // the host answered FAIL
  kUnrecoverable,    // the host answered UNRECOV_ERR_NOTIFICATION: the VF is unusable
  kNotSupported,     // REQ_GPU_INIT_DATA never answered: the host does not support it
  kBadRequest,
};
struct MailboxReply {
  uint32_t dw[4] = {};          // RCV_DW0..3 when the expected event arrived
  bool acknowledge_missing = false;   // the host did not set the acknowledge bit within 500 ms on the last attempt (logged, not fatal)
  uint32_t attempts = 0;        // exchanges made
};
// REQ_GPU_INIT_DATA's reply: the granted format, and for version 2 where the init data lies in VRAM.
struct InitDataLocation {
  uint32_t version = 1;
  uint64_t vram_offset = 0;
  uint32_t bytes = 0;
};
inline constexpr uint32_t kInitDataFormatV2 = 2;

class AmdCoreVfMailbox {
 public:
  static constexpr uint32_t kHostBusyPollUs = 1000;   // step 1
  static constexpr uint32_t kHostBusyPolls = 500;     // (bound of step 1: see the status file)
  static constexpr uint32_t kAckPollUs = 5000;        // step 3: every 5 ms for up to 500 ms
  static constexpr uint32_t kAckPolls = 100;
  static constexpr uint32_t kReplyPollUs = 10'000;    // step 4: every 10 ms for up to 15 s
  static constexpr uint32_t kReplyPolls = 1500;
  static constexpr uint32_t kAttempts = 5;
  static constexpr uint32_t kResetAccessTries = 11;
  static constexpr uint32_t kFlrPolls = 1000;         // 10 ms apart: 10 s for FLR_NOTIFICATION_CMPL

  explicit AmdCoreVfMailbox(AmdCoreMmio& mmio) : mmio_(mmio) {}
  AmdCoreVfMailbox(const AmdCoreVfMailbox&) = delete;
  AmdCoreVfMailbox& operator=(const AmdCoreVfMailbox&) = delete;

  // One request with its retries (steps 1 to 4): the expected event is the table's.
  [[nodiscard]] MailboxStatus request(MailboxRequest request, uint32_t dw1, uint32_t dw2, uint32_t dw3, MailboxReply* reply);

  // Exclusive access. On success `caps` loses (request) or gains (release) the runtime bit.
  [[nodiscard]] MailboxStatus request_init_access(uint32_t* caps);
  [[nodiscard]] MailboxStatus release_init_access(uint32_t* caps);
  [[nodiscard]] MailboxStatus request_fini_access(uint32_t* caps);
  [[nodiscard]] MailboxStatus release_fini_access(uint32_t* caps);
  // REQ_GPU_RESET_ACCESS, up to 11 requests until one succeeds.
  [[nodiscard]] MailboxStatus request_reset_access(uint32_t* caps);
  // REQ_GPU_INIT_DATA with format 2. kNotSupported when the host never answers (carry on without init data).
  [[nodiscard]] MailboxStatus request_init_data(InitDataLocation* location);

  // A host-initiated FLR (after FLR_NOTIFICATION arrived): send READY_TO_RESET and wait up to 10 s for FLR_NOTIFICATION_CMPL.
  [[nodiscard]] MailboxStatus handle_flr();

  // The event in RCV_DW0, and its acknowledgement (2 written to the receive control byte).
  uint32_t received_event();
  void acknowledge_received();
  // MAILBOX_INT_CNTL: interrupt on a received message and/or on the host's acknowledge.
  void set_interrupts(bool on_received, bool on_acknowledge);

 private:
  MailboxStatus exchange(uint32_t request, uint32_t dw1, uint32_t dw2, uint32_t dw3, Optional<MailboxEvent> expected, MailboxReply* reply);
  uint8_t transmit_control();

  AmdCoreMmio& mmio_;
  kernel::Mutex lock_;
};

}  // namespace hardware::amd_core
