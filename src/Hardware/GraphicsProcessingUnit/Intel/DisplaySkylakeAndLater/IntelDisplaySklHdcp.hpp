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

// HDCP 1.4 (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.14, 12.14.1, 12.14.2):
//
//   hdcp_available / hdcp_unit   where HDCP exists (fuse, ports A-D below 12, never eDP) and the cipher block of a port (DDI below
//                                version 12) or transcoder (12+) with its repeater bit and M0 select in HDCP_REP_CTL
//   IHdcpSink                    the receiver's side, over DPCD (0x68000) or the HDMI DDC (address 0x3A): IntelDisplaySklHdcpDpSink,
//                                IntelDisplaySklHdcpHdmiSink
//   IntelDisplaySklHdcp          the key load (pcode on Skylake-class parts, HDCP_KEY_CONF elsewhere, five attempts), the
//                                authentication of steps 2.1-2.11 (An, AKSV, BKSV with its revocation check, R0 with three tries, MST
//                                stream select), the repeater's second part with the hardware SHA-1 (the M0 splice per leftover byte
//                                count, padding and length), the link check, the disable, line rekeying, and the Kaby Lake HDMI
//                                signalling workaround
//
// HDCP 2.2/2.3 is IntelDisplaySklHdcp2.hpp. The sink-side offsets and bit positions are the HDCP 1.4 specification's (the status file
// lists them). Thread context only (the waits sleep, up to 300 ms for R0' and 5 s for a repeater's KSV list). One object serves every
// unit: HDCP_KEY_CONF, HDCP_REP_CTL and the SHA-1 engine are shared, so the object's mutex covers each call.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPcode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_display_skl {

enum class [[nodiscard]] HdcpStatus : uint8_t {
  Ok,
  NotAvailable,       // fused off, a port without HDCP, eDP, or (HDCP 2) no firmware
  NoSuchUnit,
  KeysFailed,         // the key load never reported done and OK in five attempts
  AuxFailed,          // a DPCD or DDC transfer failed
  NotCapable,         // the receiver has no HDCP
  BadKsv,             // a BKSV without exactly 20 ones
  Revoked,            // a KSV on the revocation list
  AnTimeout,
  R0Timeout,          // neither R0 ready nor encrypting within 1 ms of HDCP_CONF = 3
  RiMismatch,         // R0' did not match in three tries (or Ri' in the link check)
  EncryptTimeout,
  StreamTimeout,      // an MST stream's encryption bit did not follow its select
  KsvFifoTimeout,     // the repeater's KSV list was not ready within 5 s
  TopologyExceeded,   // too many devices or too deep a cascade
  NoDownstream,       // a repeater with nothing behind it
  ShaTimeout,         // SHA-1 ready / complete did not come
  VMismatch,          // the repeater's V' did not match in three tries
  LinkFailed,         // the link check found the cipher off or the sink asking for reauthentication
  DisableTimeout,     // HDCP_STATUS did not read 0 within 50 ms (the rest of the disable was done)
  NotEnabled,
  DeviceNotAnswering,
  // HDCP 2
  FirmwareFailed,     // the firmware answered with an error status or not at all
  BadMessage,         // a sink or firmware message with the wrong id or length
  Timeout,            // a sink message did not arrive in its time
  SeqNumWrapped,      // seq_num_V wrapped or did not start at 0, or seq_num_M wrapped: authenticate again
  StreamTypeRefused,  // type 1 content asked for, but a device downstream cannot take it (or a stream's type did not match)
  NotAuthenticated,   // HDCP2_STATUS did not show the link authenticated after Enable auth
};
[[nodiscard]] const char* hdcp_status_name(HdcpStatus status);

using HdcpKsv = uint8_t[5];

// ------------------------------------------------------------------ registers
inline constexpr uint32_t kHdcpKeyConf = 0x66C00, kHdcpKeyStatus = 0x66C04, kHdcpAksvLo = 0x66C10, kHdcpAksvHi = 0x66C14,
                          kHdcpRepCtl = 0x66D00, kHdcpShaVPrime0 = 0x66D04, kHdcpShaText = 0x66D18;
namespace hdcpreg {
inline constexpr uint32_t kConf = 0x00, kAnInit = 0x04, kAnLo = 0x08, kAnHi = 0x0C, kBksvLo = 0x10, kBksvHi = 0x14, kRPrime = 0x18,
                          kStatus = 0x1C, kAuth2 = 0x98, kCtl2 = 0xB0, kStatus2 = 0xB4, kStreamStatus2 = 0xC0;
inline constexpr uint32_t kConfCaptureAn = 1, kConfAuthEncrypt = 3;
inline constexpr uint32_t kStatusAuth = 1u << 21, kStatusEnc = 1u << 20, kStatusRiMatch = 1u << 19, kStatusR0Ready = 1u << 18,
                          kStatusAnReady = 1u << 17, kStatusCipher = 1u << 16;
inline constexpr uint32_t kKeyConfSendAksv = 1u << 31, kKeyConfClearKeys = 1u << 30, kKeyConfLoad = 1u << 8;
inline constexpr uint32_t kKeyFuseInProgress = 1u << 7, kKeyFuseError = 1u << 6, kKeyFuseDone = 1u << 5, kKeyLoadOk = 1u << 1,
                          kKeyLoadDone = 1u << 0;
inline constexpr uint32_t kRepVMatch = 1u << 19, kRepShaComplete = 1u << 18, kRepShaReady = 1u << 17, kRepShaBusy = 1u << 16;
// HDCP_REP_CTL [3:1] text modes
inline constexpr uint32_t kText32 = 1u << 1, kCompleteHash = 2u << 1, kText24 = 4u << 1, kText16 = 5u << 1, kText8 = 6u << 1,
                          kText0 = 7u << 1;
inline constexpr uint32_t kDdiFuncHdcpSignalling = 1u << 9, kDdiFuncHdcpSelect = 1u << 5;
// HDCP 2
inline constexpr uint32_t kAuth2LinkAuthenticated = 1u << 31, kAuth2LinkType = 1u << 30, kAuth2ForceClearCounter = 1u << 19,
                          kAuth2ClearKeys = 1u << 18;
inline constexpr uint32_t kCtl2LinkEncryptionRequest = 1u << 31;
inline constexpr uint32_t kStatus2LinkType = 1u << 22, kStatus2LinkAuthenticated = 1u << 21, kStatus2LinkEncrypting = 1u << 20;
inline constexpr uint32_t kStreamStatus2Encrypted = 1u << 31, kStreamStatus2Type = 1u << 30;
}  // namespace hdcpreg

struct HdcpUnit {
  uint8_t index = 0;          // DDI (below 12) or transcoder (12+)
  uint32_t base = 0;          // the cipher block
  uint32_t repeater_bit = 0;  // in HDCP_REP_CTL
  uint32_t m0_select = 0;     // HDCP_REP_CTL [22:20] value, placed
};
// HDCP exists on this port: the fuse (DisplayInfo::has_hdcp), ports A-D below version 12, never eDP.
[[nodiscard]] bool hdcp_available(const DisplayInfo& info, uint8_t port, bool edp);
// HDCP 2.2: version 10+ or Kaby Lake / Coffee Lake / Comet Lake on 9 (the firmware's presence is the caller's).
[[nodiscard]] bool hdcp2_available(const DisplayInfo& info, uint8_t port, bool edp);
// The cipher unit of `port` (below 12) or `transcoder` (12+, A-D). False when there is none.
[[nodiscard]] bool hdcp_unit(const DisplayInfo& info, uint8_t port, uint8_t transcoder, HdcpUnit* out);
// Exactly 20 ones in the 40 bits.
[[nodiscard]] bool hdcp_ksv_valid(const uint8_t (&ksv)[5]);

// ------------------------------------------------------------------ the receiver
namespace hdcp1dp {
inline constexpr uint32_t kBksv = 0x68000, kRiPrime = 0x68005, kAksv = 0x68007, kAn = 0x6800C, kVPrime = 0x68014, kBcaps = 0x68028,
                          kBstatus = 0x68029, kBinfo = 0x6802A, kKsvFifo = 0x6802C;
inline constexpr uint8_t kBcapsCapable = 1u << 0, kBcapsRepeater = 1u << 1;
inline constexpr uint8_t kBstatusReady = 1u << 0, kBstatusR0Available = 1u << 1, kBstatusLinkFailure = 1u << 2, kBstatusReauth = 1u << 3;
}  // namespace hdcp1dp
namespace hdcp1hdmi {
inline constexpr uint8_t kAddress = 0x3A;   // 7-bit (0x74 8-bit)
inline constexpr uint8_t kBksv = 0x00, kRiPrime = 0x08, kAksv = 0x10, kAn = 0x18, kVPrime = 0x20, kBcaps = 0x40, kBstatus = 0x41,
                         kKsvFifo = 0x43;
inline constexpr uint8_t kBcapsRepeater = 1u << 6, kBcapsReady = 1u << 5;
}  // namespace hdcp1hdmi

// BINFO (DP) / BSTATUS (HDMI): device count [6:0], max devices exceeded 7, depth [10:8], max cascade exceeded 11.
struct HdcpTopology {
  uint8_t device_count = 0, depth = 0;
  bool max_devices_exceeded = false, max_cascade_exceeded = false;
};
[[nodiscard]] HdcpTopology hdcp_topology(const uint8_t (&binfo)[2]);

class IHdcpSink {
 public:
  virtual bool hdmi() const = 0;
  // Bcaps (DP), or a valid BKSV (HDMI): HDCP at all, and a repeater.
  [[nodiscard]] virtual bool read_caps(bool* capable, bool* repeater) = 0;
  [[nodiscard]] virtual bool write_an_aksv(const uint8_t (&an)[8], const uint8_t (&aksv)[5]) = 0;
  [[nodiscard]] virtual bool read_bksv(uint8_t (&bksv)[5]) = 0;
  [[nodiscard]] virtual bool read_ri_prime(uint8_t (&ri)[2]) = 0;
  [[nodiscard]] virtual bool read_ksv_ready(bool* ready) = 0;
  [[nodiscard]] virtual bool read_binfo(uint8_t (&binfo)[2]) = 0;
  // `out.size()` bytes of the KSV list (5 per device).
  [[nodiscard]] virtual bool read_ksv_fifo(ByteView out) = 0;
  [[nodiscard]] virtual bool read_v_prime(uint32_t index, uint8_t (&part)[4]) = 0;
  // DP: BSTATUS shows neither a link-integrity failure nor a reauthentication request. HDMI: always true (Ri' is checked).
  [[nodiscard]] virtual bool link_good(bool* good) = 0;

 protected:
  IHdcpSink() = default;
  ~IHdcpSink() = default;
};

class IntelDisplaySklHdcpDpSink final : public IHdcpSink {
 public:
  explicit IntelDisplaySklHdcpDpSink(IDpcdAux& aux) : aux_(aux) {}
  bool hdmi() const override { return false; }
  bool read_caps(bool* capable, bool* repeater) override;
  bool write_an_aksv(const uint8_t (&an)[8], const uint8_t (&aksv)[5]) override;
  bool read_bksv(uint8_t (&bksv)[5]) override;
  bool read_ri_prime(uint8_t (&ri)[2]) override;
  bool read_ksv_ready(bool* ready) override;
  bool read_binfo(uint8_t (&binfo)[2]) override;
  bool read_ksv_fifo(ByteView out) override;
  bool read_v_prime(uint32_t index, uint8_t (&part)[4]) override;
  bool link_good(bool* good) override;

 private:
  IDpcdAux& aux_;
};

class IntelDisplaySklHdcpHdmiSink final : public IHdcpSink {
 public:
  explicit IntelDisplaySklHdcpHdmiSink(II2cBus& ddc) : ddc_(ddc) {}
  bool hdmi() const override { return true; }
  bool read_caps(bool* capable, bool* repeater) override;
  bool write_an_aksv(const uint8_t (&an)[8], const uint8_t (&aksv)[5]) override;
  bool read_bksv(uint8_t (&bksv)[5]) override;
  bool read_ri_prime(uint8_t (&ri)[2]) override;
  bool read_ksv_ready(bool* ready) override;
  bool read_binfo(uint8_t (&binfo)[2]) override;
  bool read_ksv_fifo(ByteView out) override;
  bool read_v_prime(uint32_t index, uint8_t (&part)[4]) override;
  bool link_good(bool* good) override;

 private:
  [[nodiscard]] bool read(uint8_t offset, ByteView out);
  [[nodiscard]] bool write(uint8_t offset, ConstByteView data);
  II2cBus& ddc_;
};

// ------------------------------------------------------------------ the transmitter
class IHdcpRandom {
 public:
  virtual uint32_t random32() = 0;

 protected:
  IHdcpRandom() = default;
  ~IHdcpRandom() = default;
};

struct HdcpLink {
  uint8_t port = 0, transcoder = 0, pipe = 0;
  bool hdmi = false, edp = false;
  bool mst = false;
  uint8_t stream_transcoder = 0;           // MST: the stream's transcoder (its TRANS_DDI_FUNC_CTL bit 5, HDCP_STATUS bit 31 - it)
  ArrayView<const HdcpKsv> revoked;        // the revocation list (SRM)
};

// Line rekeying (12.14.1): disabled for HDCP 2.x on HDMI, enabled for 1.4. Nothing on parts without the control (or not HDMI).
void hdcp_set_line_rekeying(driver::IRegisterSpace& registers, const DisplayInfo& info, uint8_t transcoder, bool hdmi, bool disable);

class IntelDisplaySklHdcp {
 public:
  static constexpr uint32_t kKeyAttempts = 5, kRiTries = 3, kRepeaterTries = 3;
  static constexpr uint64_t kKeyTimeoutUs = 1000, kAnTimeoutUs = 1000, kR0TimeoutUs = 1000, kRiPollUs = 100, kR0WaitUs = 300'000,
                            kEncryptTimeoutUs = 50'000, kStreamTimeoutUs = 50'000, kDisableTimeoutUs = 50'000, kShaTimeoutUs = 1000,
                            kKsvReadyTimeoutUs = 5'000'000, kKsvReadyPollUs = 100'000, kSignallingOffDelayUs = 6;
  static constexpr uint32_t kPcodeLoadHdcpKeys = 0x5;

  // `pcode` is needed on version 9 except Broxton (the key load is a pcode command there); null elsewhere is fine.
  IntelDisplaySklHdcp(driver::IRegisterSpace& registers, driver::ITimeSource& time, const DisplayInfo& info, IntelDisplaySklPcode* pcode,
                      IHdcpRandom& random)
      : r_(registers), time_(time), info_(info), pcode_(pcode), random_(random) {}

  // Step 1: the keys (power well 1 on), then send AKSV.
  [[nodiscard]] HdcpStatus load_keys();
  // Steps 1-3: keys, authentication, and the repeater part when the sink is one. On a failure after the cipher started, it is
  // turned off again.
  [[nodiscard]] HdcpStatus enable(const HdcpLink& link, IHdcpSink& sink);
  // Step 4 (every 2048 ms, and on a CP_IRQ): LinkFailed means: disable and enable again.
  [[nodiscard]] HdcpStatus check_link(const HdcpLink& link, IHdcpSink& sink);
  // Step 5.
  [[nodiscard]] HdcpStatus disable(const HdcpLink& link);
  bool enabled(const HdcpLink& link) const;

  // The repeater's V' check through the SHA-1 engine (step 3.5), exposed for the tests: the KSV list, BINFO/BSTATUS and V'.
  [[nodiscard]] HdcpStatus verify_v_prime(const HdcpUnit& unit, ConstByteView ksv_list, const uint8_t (&binfo)[2],
                                          const uint32_t (&v_prime)[5]);

 private:
  [[nodiscard]] HdcpStatus load_keys_locked();
  [[nodiscard]] HdcpStatus authenticate(const HdcpLink& link, const HdcpUnit& unit, IHdcpSink& sink, bool* repeater);
  [[nodiscard]] HdcpStatus repeater_part(const HdcpLink& link, const HdcpUnit& unit, IHdcpSink& sink);
  [[nodiscard]] bool write_sha(uint32_t value);
  [[nodiscard]] HdcpStatus disable_locked(const HdcpLink& link, const HdcpUnit& unit);
  [[nodiscard]] bool revoked(const HdcpLink& link, ConstByteView ksv) const;
  void signalling(const HdcpLink& link, bool on);
  uint32_t reg(const HdcpUnit& unit, uint32_t offset) const { return unit.base + offset; }

  driver::IRegisterSpace& r_;
  driver::ITimeSource& time_;
  DisplayInfo info_;
  IntelDisplaySklPcode* pcode_;
  IHdcpRandom& random_;
  mutable kernel::Mutex lock_;
  bool on_[6] = {};                 // per unit index
  uint8_t streams_[6] = {};         // MST streams encrypted per unit (bit per transcoder)
};

}  // namespace hardware::intel_display_skl
