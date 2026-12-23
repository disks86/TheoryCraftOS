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

// The GSC (graphics security controller) of Meteor Lake and later integrated GTs (docs/Hardware/Intel/GuCHuC.md 5.3, 7.6, 8.12, 8.13, 14):
//   - the 36-byte GSC message header and the two GSCCS batches (GSC_HECI_CMD_PKT, GSC_FW_LOAD) as pure functions;
//   - UcGsc: the firmware load (copy into a 4 MiB stolen-memory buffer, Wa_14018094691, GSC_FW_LOAD, HECI_FWSTS1 bit 9), the MKHI
//     compatibility query, message submission with a poisoned reply header and the "pending" resubmission, the second HuC authentication
//     (7.5, PXP NEW_HUC_AUTH), the proxy between the GSC and the platform's CSME (8.13), the GSC and HECI2 interrupt enables (14) and the
//     Wa_14015076503 engine-reset handshake.
//
// The GSCCS belongs to the GT's submission code, so batches run through IUcGscEngine (integration request R3: a kernel context on the GSCCS,
// GGTT addressing, run one batch and wait). The CSME side of the proxy is the platform's mei component, reached through IUcCsmeProxy
// (integration request R4). The caller holds the GSC forcewake domain while it calls load() and the proxy.
//
// Register spaces: `gt` is the GT that owns the GSC (the media GT; the HECI blocks, GSCI_TIMER_STATUS and the GUNIT/HECI2 interrupt registers
// are at offsets above the media GT's remapped range, so they read the same through either GT), `primary` the primary GT (Wa_14018094691).
//
// Threads: load(), the HuC authentication and the MKHI query share one message buffer and take its mutex; the proxy has its own buffers and
// mutex (8.13 "hold a mutex"). The interrupt enables and the reset handshake are for the GT's reset and interrupt code.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPlatform.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::intel_uc {

// --- Message header (8.12)
inline constexpr uint32_t kGscHeaderBytes = 36;
inline constexpr uint32_t kGscValidityMarker = 0xA578875A;
inline constexpr uint8_t kGscClientMkhi = 7, kGscClientProxy = 10, kGscClientPxp = 17;
inline constexpr uint16_t kGscHeaderVersion = 1;
inline constexpr uint32_t kGscFlagPending = 1u << 0, kGscFlagSessionCleanup = 1u << 1;
inline constexpr uint32_t kGscHeaderHandleOffset = 16;   // gsc_message_handle

struct UcGscHeader {
  uint8_t client = 0;
  uint16_t version = 0;
  uint64_t host_session = 0, gsc_handle = 0;
  uint32_t size = 0, flags = 0, status = 0;
};
void uc_gsc_write_header(ByteWriter& out, uint8_t client, uint64_t host_session, uint64_t gsc_handle, uint32_t message_size);
// False when `bytes` is shorter than a header or the validity marker is wrong.
[[nodiscard]] bool uc_gsc_read_header(ConstByteView bytes, UcGscHeader* out);

// --- GSCCS batches (8.12, 7.6)
inline constexpr uint32_t kGscHeciCmdPkt = 0x40000006;
inline constexpr uint32_t kGscFwLoad = 0x40400002;
inline constexpr uint32_t kGscFwLoadLimitValid = 1u << 31;
inline constexpr uint32_t kGscHeciPacketDwords = 8, kGscFwLoadDwords = 4;
void uc_gsc_heci_packet(uint64_t input_ggtt, uint32_t input_bytes, uint64_t output_ggtt, uint32_t output_bytes, uint32_t (&out)[kGscHeciPacketDwords]);
void uc_gsc_fw_load_packet(uint64_t buffer_ggtt, uint32_t buffer_bytes, uint32_t (&out)[kGscFwLoadDwords]);

// --- MKHI compatibility query (7.6 step 6)
inline constexpr uint8_t kMkhiGroupGfx = 0x30, kMkhiCommandCompatVersion = 0x42;
inline constexpr uint32_t kMkhiHeaderBytes = 4, kMkhiCompatReplyBytes = kMkhiHeaderBytes + 16;

// --- PXP 4.3 HuC authentication (7.5)
inline constexpr uint32_t kPxpApi43 = 0x00040003;
inline constexpr uint32_t kPxpCommandNewHucAuth = 0x3F;
inline constexpr uint32_t kPxpHeaderBytes = 16;
inline constexpr uint32_t kPxpStatusSuccess = 0, kPxpStatusNotPermitted = 0x4013;

// --- Proxy (8.13)
inline constexpr uint32_t kProxyHeaderBytes = 16;
inline constexpr uint8_t kProxyInvalid = 0, kProxyQuery = 1, kProxyPayload = 2, kProxyEnd = 3, kProxyNotification = 4;
inline constexpr uint32_t kProxyAddressDriver = 0x10000, kProxyAddressGsc = 0x20000, kProxyAddressCsme = 0x30000;
inline constexpr uint32_t kProxyBufferBytes = 32 * 1024;   // each direction
constexpr uint32_t proxy_hdr(uint8_t type, uint32_t length) { return uint32_t{type} | (length & 0xFFFF) << 16; }

// --- Sizes, registers and timing
inline constexpr uint32_t kGscFwBufferBytes = 4u << 20;
inline constexpr uint32_t kGscMessageBufferBytes = 8192;   // input in the first 4 KiB, output in the second (7.5)
inline constexpr uint32_t kGscMaxPxpPacket = 64 * 1024;
inline constexpr uint32_t kHeciFwsts1StateNormal = 5;
inline constexpr uint32_t kEuSystolicLicThrottleCtlWithLock = 0xE534;
inline constexpr uint32_t kEuSystolicLicThrottleLock = 1u << 31;
inline constexpr uint32_t kGscErComplete = 1u << 5;          // GSCCS engine interrupt vector bit 5
inline constexpr uint32_t kGscIrqHeci2 = 1u << 14;           // HECI2 in GUNIT_GSC_INTR_ENABLE
inline constexpr uint32_t kGsciTimerExpired = 1;             // GSCI_TIMER_STATUS 1:0
inline constexpr uint64_t kGscRequestTimeoutUs = 1'000'000;
inline constexpr uint64_t kGscInitTimeoutUs = 500'000;
inline constexpr uint64_t kGscProxyStateTimeoutUs = 1'000'000;
inline constexpr uint64_t kGscPollUs = 1'000;
inline constexpr uint64_t kGscPendingDelayUs = 50'000;
inline constexpr uint32_t kGscHucAuthAttempts = 5;
inline constexpr uint64_t kGscHucAuthTimeoutUs = 100'000;
inline constexpr uint64_t kGscErPrepWaitUs = 200'000;
inline constexpr uint64_t kCsmeBindTimeoutUs = 20'000'000;
inline constexpr uint64_t kCsmeBindPollUs = 10'000;
// The document gives no bound on the rounds of one proxy exchange; the unit stops after this many (status file).
inline constexpr uint32_t kGscProxyMaxRounds = 64;

// The GSC kind of a GT (1.1, 5.3, 14).
enum class UcGscKind : uint8_t {
  None,          // no GSC on this GT
  DriverLoaded,  // Meteor Lake and later integrated parts, media GT: loaded and proxied by this unit
  HeciGscfi,     // DG1, DG2, PVC: pre-loaded from flash; the HECI interface belongs to a separate MEI driver; only the HECI2 interrupt is enabled
};
UcGscKind uc_gsc_kind(const UcPlatform& platform);
struct UcHeciBases {
  uint32_t heci1 = 0, heci2 = 0;   // 0: not present
};
UcHeciBases uc_heci_bases(const UcPlatform& platform);

// The GSC command streamer as the GT's submission code provides it (integration request R3).
enum class UcGscEngineResult : uint8_t { Done, Timeout, Error };
class IUcGscEngine {
 public:
  // Runs `batch` (GSCCS commands, GGTT addresses) on a kernel context and waits up to `timeout_us` for it to finish.
  [[nodiscard]] virtual UcGscEngineResult run(ArrayView<const uint32_t> batch, uint64_t timeout_us) = 0;

 protected:
  ~IUcGscEngine() = default;
};

// The platform's CSME as the mei GSC-proxy component provides it (integration request R4).
class IUcCsmeProxy {
 public:
  // Whether the component is bound (the proxy waits up to 20 s for it, 8.13).
  virtual bool bound() = 0;
  [[nodiscard]] virtual bool send(ConstByteView message) = 0;
  // Receives one message into `buffer`; `received` gets its length.
  [[nodiscard]] virtual bool receive(ByteView buffer, uint32_t* received) = 0;

 protected:
  ~IUcCsmeProxy() = default;
};

enum class UcGscStatus : uint8_t {
  Ok,
  NotSupported,     // no driver-loaded GSC on this GT
  NoImage,          // the firmware has no GGTT copy (not Available or later)
  TooLarge,         // the file does not fit the 4 MiB buffer
  OutOfMemory,
  EngineTimeout,    // the GSCCS batch did not finish within 1 s
  EngineError,
  BadReply,         // marker wrong (stale or no reply), size too small, or payload not what was asked for
  ReplyStatus,      // the GSC (or PXP, MKHI) reported a failure status
  Pending,          // still "pending" after the allowed resubmissions
  InitTimeout,      // HECI_FWSTS1 bit 9 not set within 500 ms
  WrongVersion,     // the MKHI compatibility version is not the one the file name promises
  NotLoaded,        // the operation needs the GSC firmware running
  ProxyProtocol,    // a proxy message from the GSC or CSME failed the checks of 8.13
  ProxyTimeout,     // HECI_FWSTS1 state did not reach 5 within 1 s
  CsmeUnavailable,  // the mei component was not bound within 20 s
  CsmeError,        // sending to or receiving from CSME failed
  AuthTimeout,      // HECI_FWSTS5 bit 19 not set within 100 ms
  MessageTooLarge,  // a request or reply does not fit 4 KiB with its GSC header
};
const char* uc_gsc_status_name(UcGscStatus status);

enum class UcGscState : uint8_t { NotLoaded, Transferred, Running };

struct UcGscCompatibility {
  uint16_t project_major = 0, compat_major = 0, compat_minor = 0;
};

class UcGsc {
 public:
  UcGsc(driver::IRegisterSpace& gt, driver::IRegisterSpace& primary, driver::ITimeSource& time, IUcGgtt& ggtt, IUcGscEngine& engine,
        allocators::IAllocator& allocator, const UcPlatform& platform, uint64_t ggtt_floor, uint64_t ggtt_top);
  UcGsc(const UcGsc&) = delete;
  UcGsc& operator=(const UcGsc&) = delete;

  UcGscKind kind() const { return kind_; }
  const UcHeciBases& bases() const { return bases_; }

  // 7.6 steps 1 to 6. `firmware` is the GSC file in its GGTT copy (UcFirmware::fetch). On success the state is Transferred (or Running
  // when the firmware was already loaded and the proxy had finished before) and the firmware is marked Transferred/Running.
  [[nodiscard]] UcGscStatus load(UcFirmware& firmware);
  // The MKHI query alone (7.6 step 6).
  [[nodiscard]] UcGscStatus query_compatibility(UcGscCompatibility* out);
  // 7.5, GSC part: NEW_HUC_AUTH for the HuC image at `huc_ggtt` (the whole file buffer) of `huc_bytes`, with the pending resubmissions,
  // then the wait for HECI_FWSTS5 bit 19. `pxp_status` gets the PXP status of the last reply.
  [[nodiscard]] UcGscStatus authenticate_huc(uint64_t huc_ggtt, uint32_t huc_bytes, uint32_t* pxp_status);
  bool huc_authenticated();

  // One message of another GSC client (HDCP, GuCHuC.GscServices.md 2.1) through the kernel message buffer: the GSC header is added here
  // with `host_session`, `request` follows it; the reply's payload (header removed) goes to `reply` and `reply_bytes` gets its length.
  // A "pending" reply is resubmitted with the GSC's handle, `attempts` submissions in all, kGscPendingDelayUs apart. Needs the firmware
  // loaded and its proxy running (state Running).
  [[nodiscard]] UcGscStatus exchange_message(uint8_t client, uint64_t host_session, ConstByteView request, ByteView reply, uint32_t* reply_bytes,
                                             uint32_t attempts);
  // The release of the GSC file load() was given (major.minor.hotfix.build), zero before.
  UcVersion firmware_release();

  // 8.13: enables the HECI2 interrupt, runs one exchange and waits for HECI_FWSTS1 state 5 (7.6 step 8). Running afterwards.
  [[nodiscard]] UcGscStatus start_proxy(IUcCsmeProxy& csme);
  // One exchange (the HECI2 interrupt, class "other" instance 3, asked for it).
  [[nodiscard]] UcGscStatus proxy_exchange(IUcCsmeProxy& csme);

  // 14: GUNIT_GSC_INTR_ENABLE/MASK and HECI2_RSVD_INTR_MASK. `engine_bits` are the GT's usual engine interrupt bits for the GSCCS
  // (DriverLoaded only; GSC_ER_COMPLETE is added).
  void enable_interrupts(uint16_t engine_bits);
  void disable_interrupts();

  // Wa_14015076503 around a GSC engine reset while the firmware is loaded: prepare (ER_PREP, IG, 200 ms) before, finish after. Both do
  // nothing where the workaround does not apply or the firmware is not loaded. False from finish when GSCI_TIMER_STATUS reports the timer
  // expired (the GSC is dead: only a bus reset recovers it).
  void prepare_engine_reset();
  [[nodiscard]] bool finish_engine_reset();

  bool firmware_running();   // HECI_FWSTS1 bit 9
  uint32_t proxy_state();    // HECI_FWSTS1 3:0
  // Read by other threads (PXP and HDCP readiness) while the proxy worker changes it.
  UcGscState state() const { return static_cast<UcGscState>(__atomic_load_n(&state_, __ATOMIC_ACQUIRE)); }
  // The GSC holds the load buffer until the next function-level reset: the device needs an FLR when the driver unloads (7.6 step 2).
  bool needs_flr() const { return needs_flr_; }
  // A GT reset: the GSC firmware survives it (15.3). An FLR or D3cold does not: call this then.
  void lost_power();

 private:
  [[nodiscard]] UcGscStatus submit_locked(const UcGgttAllocation& memory, uint32_t in_offset, uint32_t in_bytes, uint32_t out_offset,
                                          uint32_t out_bytes, uint32_t min_payload, UcGscHeader* reply);
  [[nodiscard]] UcGscStatus query_locked(UcGscCompatibility* out);
  [[nodiscard]] UcGscStatus exchange_locked(IUcCsmeProxy& csme);
  [[nodiscard]] bool message_buffer_locked();
  [[nodiscard]] bool wait_fwsts(uint32_t heci_base, uint32_t offset, uint32_t mask, uint32_t value, uint64_t timeout_us);
  void heci_csr_write(uint32_t base, uint32_t set);

  driver::IRegisterSpace& gt_;
  driver::IRegisterSpace& primary_;
  driver::ITimeSource& time_;
  IUcGgtt& ggtt_;
  IUcGscEngine& engine_;
  const UcPlatform platform_;
  const UcGscKind kind_;
  const UcHeciBases bases_;
  const uint64_t floor_, top_;
  UcGgttAllocation fw_buffer_;
  UcFirmware* firmware_ = nullptr;   // the image load() was given (marked Running when the proxy finishes)
  kernel::Mutex message_mutex_;
  UcGgttAllocation message_;
  kernel::Mutex proxy_mutex_;
  UcGgttAllocation proxy_;
  ByteBuffer csme_out_, csme_in_;
  uint8_t state_ = static_cast<uint8_t>(UcGscState::NotLoaded);   // UcGscState, atomic
  void set_state(UcGscState state) { __atomic_store_n(&state_, static_cast<uint8_t>(state), __ATOMIC_RELEASE); }
  bool needs_flr_ = false;
};

}  // namespace hardware::intel_uc
