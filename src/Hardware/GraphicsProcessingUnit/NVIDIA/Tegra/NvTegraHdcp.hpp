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

// HDCP 1.x transmitters of the Tegra20-124 HDMI block and of the Tegra210 "sor1" SOR (docs/Hardware/Nvidia/Tegra.md 12.13): the KFUSE device keys,
// the key load, the authentication over DDC (HDMI, with the repeater's KSV list and V' check) or over AUX (DisplayPort), encryption, the link
// re-check every 1.5 s and the retry 1 s after a failure. Register tables: NvTegraHdcpRegisters.hpp (generated from 12.13).
//
//   NvTegraKfuse kfuse;                        // the fuse block that holds the device keys (one per SoC, shared by the transmitters)
//   kfuse.initialize(kfuse_config);
//   NvTegraHdcp hdcp;
//   hdcp.initialize(config);                   // the output (NvTegraHdmi or NvTegraSor), its DDC bus or AUX channel, the KFUSE
//   ... the output enabled ...
//   int error = hdcp.enable();                 // authenticates now; on failure it tries again from poll() 1 s later
//   hdcp.poll();                               // periodically: the Ri check, the DP link-integrity check, the retries
//   hdcp.disable();                            // before the output is disabled
//
// Errors are negative errno values (uapi_err): -EINVAL when the output is not enabled or not an HDCP transmitter, -EOPNOTSUPP for a receiver without
// HDCP or a DisplayPort repeater (its V' check needs M0, which the Tegra210 DP transmitter gives only to the TSEC firmware), -EPERM for a revoked KSV,
// -EIO when the keys did not load, a KSV is not a valid KSV, the receiver did not answer or a check failed, -ETIMEDOUT when the transmitter or a
// repeater did not become ready.
//
// Thread safety: every call takes the transmitter's mutex. It touches only the HDCP words of the output's register file, never the output's state, and
// it reads the output's enabled() flag (an atomic) before every register access; the output must not be disabled while a call of this class runs
// (disable HDCP first). Lock order: the KFUSE mutex is taken inside the transmitter's.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraHdcpRegisters.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::nv_tegra {

class NvTegraHdmi;
class NvTegraSor;

inline constexpr uint32_t kKfuseKeyWords = 144;              // 12.13 KFUSE
inline constexpr uint32_t kHdcpMaxDevices = 127;             // BSTATUS DEVICE_COUNT is 7 bits
inline constexpr uint32_t kHdcpKsvBytes = 5;
inline constexpr uint32_t kHdcpMaxRevoked = 256;
inline constexpr uint64_t kHdcpRecheckUs = 1'500'000;        // 12.13 step 10
inline constexpr uint64_t kHdcpRetryUs = 1'000'000;
inline constexpr uint64_t kHdcpRepeaterReadyUs = 5'000'000;  // HDCP 1.4: the KSV list is ready within 5 s of the R0 check

// The KFUSE block (12.13): byte offsets of its registers.
namespace kfuse_reg {
inline constexpr uint32_t PD = 0x24, STATE = 0x80, KEYADDR = 0x88, KEYS = 0x8c, CG1 = 0x90;
inline constexpr uint32_t PD_POWERED_DOWN = 1u << 0;
inline constexpr uint32_t STATE_DONE = 1u << 16, STATE_CRCPASS = 1u << 17;
inline constexpr uint32_t KEYADDR_AUTOINC = 1u << 16;
}  // namespace kfuse_reg

// The fuse block with the HDCP device keys. Reading powers it up and down again around the read.
class NvTegraKfuse {
 public:
  struct Config {
    const driver::PlatformDevice* device = nullptr;
    driver::IRegisterSpace* registers = nullptr;
    driver::IResourceControl* resources = nullptr;   // null: the clock is the firmware's
    driver::ITimeSource* time = nullptr;
  };

  [[nodiscard]] bool initialize(const Config& config);
  // The 144 key words (12.13). -EINVAL: `out` is not 144 words; -EIO: the clock refused or the CRC failed; -ETIMEDOUT: STATE.DONE did not come
  // within 50 polls 10 ms apart. The block is powered down again either way.
  [[nodiscard]] int read_keys(ArrayView<uint32_t> out);
  uint64_t reads() const { return reads_; }

 private:
  Config config_;
  bool initialized_ = false;
  kernel::Mutex mutex_;
  uint64_t reads_ = 0;
};

enum class NvTegraHdcpPort : uint8_t { HdmiBlock, SorTmds, SorDp };
enum class NvTegraHdcpState : uint8_t { Off, Authenticated, Failed };

// The transmitter's register words for a port (12.13): the HDCP words of its column; the key-load words of the SOR (DP) are the SOR's TMDS ones,
// since the DP column has none and the document gives the SOR one key load.
const hdcp_reg::NvTegraHdcpWords& hdcp_words(NvTegraHdcpPort port);
const hdcp_reg::NvTegraHdcpWords& hdcp_key_words(NvTegraHdcpPort port);

// A KSV is valid when exactly 20 of its 40 bits are set (HDCP 1.4, 12.13 steps 4 and 5).
[[nodiscard]] bool hdcp_ksv_valid(uint64_t ksv);
// The 40-bit KSV of five bytes, least significant first (the receiver's order).
uint64_t hdcp_ksv_from_bytes(ConstByteView bytes);
// V' check (HDCP 1.4): SHA-1 of the KSV list, BSTATUS (two bytes, as read) and M0 (eight bytes, least significant first) against V' (five 32-bit
// words H0'..H4', each least significant byte first, as the receiver sends them). Constant time in the comparison.
[[nodiscard]] bool hdcp_vprime_matches(ConstByteView ksv_list, uint16_t bstatus, uint64_t m0, ConstByteView vprime);

// The S' read (12.13, CMODE = READ_S): the status bits, the 56-bit K' and, when the transmitter reports connection state (STATUS_CS), CS.
struct NvTegraHdcpSprime {
  uint32_t status = 0;     // SPRIME_MSB bits 7:0 above SPRIME_LSB2 bits 31:24
  uint64_t kprime = 0;     // SPRIME_LSB2 bits 23:0 above SPRIME_LSB1
  bool has_cs = false;
  uint64_t cs = 0;
  uint64_t dksv = 0;
};

// The output an HDCP transmitter belongs to: whether it can do HDCP 1.x from the host, whether it is enabled (its registers powered), and which
// register column it uses now.
class INvTegraHdcpLink {
 public:
  virtual bool hdcp_capable() const = 0;
  virtual bool link_enabled() const = 0;
  virtual NvTegraHdcpPort hdcp_port() const = 0;

 protected:
  INvTegraHdcpLink() = default;
  ~INvTegraHdcpLink() = default;
};

// The Tegra20-124 HDMI block as an HDCP link: always capable once initialized.
class NvTegraHdmiHdcpLink final : public INvTegraHdcpLink {
 public:
  explicit NvTegraHdmiHdcpLink(const NvTegraHdmi& hdmi) : hdmi_(hdmi) {}
  bool hdcp_capable() const override;
  bool link_enabled() const override;
  NvTegraHdcpPort hdcp_port() const override { return NvTegraHdcpPort::HdmiBlock; }

 private:
  const NvTegraHdmi& hdmi_;
};

// A SOR as an HDCP link: capable when its row of 5.5 says HDCP and it is not an nvdisplay SOR (whose HDCP belongs to the TSEC firmware, 12.13);
// TMDS while it drives HDMI, DP otherwise.
class NvTegraSorHdcpLink final : public INvTegraHdcpLink {
 public:
  explicit NvTegraSorHdcpLink(const NvTegraSor& sor) : sor_(sor) {}
  bool hdcp_capable() const override;
  bool link_enabled() const override;
  NvTegraHdcpPort hdcp_port() const override;

 private:
  const NvTegraSor& sor_;
};

class NvTegraHdcp {
 public:
  struct Config {
    driver::IRegisterSpace* registers = nullptr;   // the output's register file
    driver::ITimeSource* time = nullptr;
    NvTegraKfuse* kfuse = nullptr;
    const INvTegraHdcpLink* link = nullptr;
    II2cBus* ddc = nullptr;                        // HDMI (the block, or the SOR driving TMDS): the receiver at DDC address 0x74 (8-bit form)
    IDpcdAux* aux = nullptr;                       // the SOR driving DP: the receiver's DPCD
  };

  NvTegraHdcp() = default;
  NvTegraHdcp(const NvTegraHdcp&) = delete;
  NvTegraHdcp& operator=(const NvTegraHdcp&) = delete;

  // False when a required part is missing (an HDMI-block link without a DDC bus, a SOR link with neither DDC nor AUX), the register file is too short,
  // or the link cannot do HDCP 1.x.
  [[nodiscard]] bool initialize(const Config& config);

  // Authenticates now (12.13 steps 1-9, or the DP sequence 1-6) and keeps the link encrypted: poll() re-checks it and authenticates again after a
  // failure. The error of this attempt is returned; a failure is retried from poll() 1 s later while enabled.
  [[nodiscard]] int enable();
  // Encryption off (CTRL = 0) and no more retries.
  void disable();
  // The re-check every 1.5 s (HDMI: Ri against Ri'; DP: Bstatus link integrity failure and re-authentication request); after a failure the
  // authentication again 1 s later. An output that was disabled meanwhile is not touched: the state becomes Off until it is enabled again.
  void poll();

  // The revoked KSVs (from an SRM the caller has checked). -ENOSPC beyond kHdcpMaxRevoked, -EINVAL for a value wider than 40 bits.
  [[nodiscard]] int set_revocation_list(ArrayView<const uint64_t> ksvs);

  // The upstream status read (12.13, CMODE = TMDS0_LINK0 | READ_S, SPRIME_VALID) with the upstream's Cn and Cksv. HDMI ports only; -EINVAL unless
  // authenticated, -EOPNOTSUPP on DP, -ETIMEDOUT when SPRIME_VALID does not come, -EIO when the DKSV read back is not a valid KSV.
  [[nodiscard]] int read_sprime(uint64_t cn, uint64_t cksv, NvTegraHdcpSprime* out);

  // state(), encrypted() and the counters may be read from any thread; the other accessors describe the last authentication and are meant for the
  // thread that drives this object.
  NvTegraHdcpState state() const { return static_cast<NvTegraHdcpState>(__atomic_load_n(&state_, __ATOMIC_ACQUIRE)); }
  bool encrypted() const { return state() == NvTegraHdcpState::Authenticated; }
  bool requested() const { return requested_; }
  NvTegraHdcpPort port() const { return port_; }
  uint64_t aksv() const { return aksv_; }
  uint64_t bksv() const { return bksv_; }
  uint64_t an() const { return an_; }
  bool repeater() const { return repeater_; }
  bool hdcp11() const { return hdcp11_; }
  uint32_t device_count() const { return device_count_; }
  uint32_t depth() const { return depth_; }
  uint64_t downstream_ksv(uint32_t index) const;
  uint64_t authentications() const { return __atomic_load_n(&authentications_, __ATOMIC_RELAXED); }
  uint64_t failures() const { return __atomic_load_n(&failures_, __ATOMIC_RELAXED); }
  uint64_t link_checks() const { return __atomic_load_n(&link_checks_, __ATOMIC_RELAXED); }
  const char* status() const { return status_.c_str(); }

 private:
  // (mutex_ held)
  void set_state(NvTegraHdcpState state) { __atomic_store_n(&state_, static_cast<uint8_t>(state), __ATOMIC_RELEASE); }
  uint32_t read(uint32_t word);
  void write(uint32_t word, uint32_t value);
  [[nodiscard]] bool wait_ctrl(uint32_t bits, uint32_t* last);
  [[nodiscard]] int fail(const char* step, int error);
  [[nodiscard]] int authenticate();
  [[nodiscard]] int load_keys();
  [[nodiscard]] int start_cipher();
  void write_bksv(uint64_t ksv, bool repeater);
  [[nodiscard]] bool revoked(uint64_t ksv) const;
  [[nodiscard]] int authenticate_hdmi();
  [[nodiscard]] int verify_repeater();
  [[nodiscard]] int authenticate_dp();
  [[nodiscard]] bool check_r0(bool dp);
  [[nodiscard]] bool check_link();
  [[nodiscard]] bool read_m0(uint64_t* m0);
  void stop_cipher();
  // The receiver (DDC offsets, or DPCD addresses).
  [[nodiscard]] bool rx_read(uint32_t offset, ByteView out);
  [[nodiscard]] bool rx_write(uint32_t offset, ConstByteView data);

  Config config_;
  bool initialized_ = false;
  kernel::Mutex mutex_;
  NvTegraHdcpPort port_ = NvTegraHdcpPort::HdmiBlock;
  uint8_t state_ = static_cast<uint8_t>(NvTegraHdcpState::Off);   // an NvTegraHdcpState (atomics take integers)
  bool requested_ = false;
  bool repeater_ = false, hdcp11_ = false;
  uint64_t aksv_ = 0, bksv_ = 0, an_ = 0;
  uint32_t device_count_ = 0, depth_ = 0;
  uint16_t bstatus_ = 0;
  uint64_t checked_us_ = 0, retry_us_ = 0;
  uint64_t authentications_ = 0, failures_ = 0, link_checks_ = 0;
  uint32_t revoked_count_ = 0;
  uint64_t revoked_[kHdcpMaxRevoked] = {};
  uint8_t ksv_list_[kHdcpMaxDevices * kHdcpKsvBytes] = {};
  FixedString<96> status_;
};

}  // namespace hardware::nv_tegra
