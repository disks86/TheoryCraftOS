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

// HDMI 2.1 FRL link training and link bring-up (docs/Hardware/AMD/DisplayCore.Sequences.md 2.1, 2.3, 2.4; DisplayCore.Dcn60.md 14.1):
// the SCDC registers the training uses, one training attempt at a rate with its FFE stepping, the HPD RX handling at run time, and the
// whole link bring-up order of 2.3 with the retries and rate fallback of 2.4. The PHY is the VBIOS's (IAmdDisplayFrlPhy, implemented
// by the AtomBios unit or the family unit that runs the transmitter command table). No locking: one caller per link.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayHpoFrl.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayPixelClock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"

namespace hardware::amd_display {

// --- SCDC (Sequences 2.1; I2C address 0x54) ------------------------------------------------------------------------------------------

inline constexpr uint8_t kScdcSinkVersion = 0x01, kScdcSourceVersion = 0x02, kScdcUpdate0 = 0x10, kScdcConfig0 = 0x30, kScdcConfig1 = 0x31,
                         kScdcSourceTest = 0x35, kScdcStatus0 = 0x40, kScdcLtpLanes01 = 0x41, kScdcLtpLanes23 = 0x42;
// Update flags 0 (a flag is cleared by writing 1 to it).
inline constexpr uint8_t kScdcStatusUpdate = 0x01, kScdcCedUpdate = 0x02, kScdcRrTest = 0x04, kScdcSourceTestUpdate = 0x08, kScdcFrlStart = 0x10,
                         kScdcFltUpdate = 0x20, kScdcRsedUpdate = 0x40;
// Source test request bits and status flags 0.
inline constexpr uint8_t kScdcFltNoTimeout = 0x20, kScdcFltReady = 0x40;

// One SCDC register: a write of the offset, a repeated start and a one-byte read; a write of offset and value. False on an I2C failure.
[[nodiscard]] bool amd_display_scdc_read(II2cBus& ddc, uint8_t offset, uint8_t* value);
[[nodiscard]] bool amd_display_scdc_write(II2cBus& ddc, uint8_t offset, uint8_t value);

// --- PHY (2.3 step 1, Dcn60.md 14.1) ------------------------------------------------------------------------------------------------

struct AmdDisplayFrlPhyLink {
  uint8_t transmitter = 0;      // UNIPHY A..F = 0..5; its PLL is COMBO_PHY_PLL<transmitter>
  uint8_t hpo_engine = 0;       // the HPO engine id the transmitter call carries
  uint8_t lanes = 4;            // 3 or 4 (set per rate by AmdDisplayFrlLink)
  uint32_t character_khz = 0;   // the link clock of the rate (Sequences 2.2)
};

// The VBIOS DIG1TransmitterControl calls of FRL: ENABLE / DISABLE with signal HDMI FRL, the combo PHY PLL of the transmitter, the
// character clock in kHz, the lane count and the HPO engine id; SET_VOLTAGE_AND_PREEMPHASIS with the FFE preset byte (lane select 0, lane
// count = the FRL lanes) and pixel_clock = character clock / 10. False when the table or the firmware refused.
class IAmdDisplayFrlPhy {
 public:
  virtual bool enable(const AmdDisplayFrlPhyLink& link) = 0;
  virtual bool disable(const AmdDisplayFrlPhyLink& link) = 0;
  virtual bool set_ffe(const AmdDisplayFrlPhyLink& link, uint8_t preset, uint32_t pixel_clock_10khz) = 0;

 protected:
  IAmdDisplayFrlPhy() = default;
  ~IAmdDisplayFrlPhy() = default;
};

// --- Training (2.4) -----------------------------------------------------------------------------------------------------------------

enum class AmdDisplayFrlOutcome : uint8_t {
  Trained,    // every lane reported 0: the link is up at the rate
  NoFrl,      // SCDC sink version 0: fall back to TMDS
  DropRate,   // a lane asked for 0xF, or for 0xE with an FFE limit of 0: try a lower rate
  Timeout,    // no success within 220 ms (320 ms at 16 Gb/s and above); 0x31 was written 0
  Abort,      // an I2C, PHY or encoder failure
};

struct AmdDisplayFrlTrainingOptions {
  uint32_t ffe_limit = 7;                    // a debug option can lower the highest FFE level (the rate's maximum applies anyway)
  bool no_timeout_test = false;              // the driver's no-timeout test flag (2.4 step 1)
  uint64_t test_limit_us = 10'000'000;       // the test mode's bound (the document gives none; the sink drives the patterns)
};

// What an HPD RX (or a poll) found in SCDC 0x10 at run time.
struct AmdDisplayFrlHpdRx {
  bool frl_start = false;          // FRL_START was set (and is cleared)
  bool source_test_update = false; // SOURCE_TEST_UPDATE was set: 0x35 was read again into `source_test` (and the flag cleared)
  uint8_t source_test = 0;
  bool flt_update = false;         // FLT_UPDATE was set (and is cleared)
  bool ffe_adjusted = false;       // ... and a lane asked for 0xE: the FFE level was stepped, nothing else needed
  bool retrain = false;            // ... and the sink asked for more: the caller runs the link training again (AmdDisplayFrlLink)
};

class AmdDisplayFrlTrainer {
 public:
  AmdDisplayFrlTrainer(AmdDisplayHpoFrlLinkEncoder& encoder, IAmdDisplayFrlPhy& phy, II2cBus& ddc, driver::ITimeSource& time)
      : encoder_(encoder), phy_(phy), ddc_(ddc), time_(time) {}

  // One attempt at `rate` (1..9) on a PHY that is enabled at that rate (`link` with its lanes and clock):
  // 1. 0x35 read; FLT_NO_TIMEOUT with the test flag selects the test mode (no 220/320 ms limit; options.test_limit_us instead).
  // 2. 0x31 = 0 if its FRL_RATE is not 0; the sink version 0x01: 0 is NoFrl, 1 gets the source version 0x02 = 1.
  // 3. 0x40 FLT_READY polled every 2 ms for up to 220 ms; FLT_UPDATE cleared; FFE level 0 with the type of 0x35 applied to the PHY.
  // 4. 0x31 = rate | max FFE << 4 (7 above 12 Gb/s, else 3, lowered by options.ffe_limit).
  // 5. 0x10 polled every 2 ms for up to 220 ms (320 ms from 16 Gb/s): on FLT_UPDATE, 0x41/0x42 read and FLT_UPDATE cleared, then all
  //    lanes 0 (lane 3 counts as 0 on 3 lanes) is Trained; a 0xF is DropRate; a 0xE steps the FFE level (0 past the maximum; DropRate
  //    with a limit of 0); a 3 keeps going; otherwise the patterns request - 1 of the lanes asking 1..8, with training enabled.
  // 6. On timeout 0x31 = 0.
  // BadArgument (nothing done) for an unknown rate or a link whose lanes do not match it.
  [[nodiscard]] AmdDisplayStatus attempt(const AmdDisplayFrlPhyLink& link, uint32_t rate, const AmdDisplayFrlTrainingOptions& options,
                                         AmdDisplayFrlOutcome* outcome);
  // Run time (2.4): read 0x10; clear FRL_START; on SOURCE_TEST_UPDATE re-read 0x35; on FLT_UPDATE read the lane requests, clear the flag,
  // and when a lane asks for 0xE step the FFE level of the last training (no retrain), else ask for a retrain unless every lane is 0.
  // Failed on an I2C or PHY failure.
  [[nodiscard]] AmdDisplayStatus service_hpd_rx(const AmdDisplayFrlPhyLink& link, uint32_t rate, AmdDisplayFrlHpdRx* out);

  [[nodiscard]] uint32_t ffe_level() const { return ffe_level_; }
  [[nodiscard]] uint32_t max_ffe() const { return max_ffe_; }
  [[nodiscard]] AmdDisplayFrlFfeType ffe_type() const { return ffe_type_; }
  [[nodiscard]] uint8_t source_test() const { return source_test_; }
  [[nodiscard]] bool test_mode() const { return test_mode_; }

  static constexpr uint64_t kPollUs = 2000;                 // every 2 ms
  static constexpr uint64_t kReadyLimitUs = 220000;         // FLT_READY within 220 ms
  static constexpr uint64_t kTrainingLimitUs = 220000;      // the pattern loop: 220 ms ...
  static constexpr uint64_t kTrainingLimitFastUs = 320000;  // ... 320 ms at 16 Gb/s and above

 private:
  [[nodiscard]] bool apply_ffe(const AmdDisplayFrlPhyLink& link, uint32_t rate);
  [[nodiscard]] bool step_ffe(const AmdDisplayFrlPhyLink& link, uint32_t rate);   // false on a PHY failure

  AmdDisplayHpoFrlLinkEncoder& encoder_;
  IAmdDisplayFrlPhy& phy_;
  II2cBus& ddc_;
  driver::ITimeSource& time_;
  uint32_t ffe_level_ = 0, max_ffe_ = 0;
  AmdDisplayFrlFfeType ffe_type_ = AmdDisplayFrlFfeType::Both;
  uint8_t source_test_ = 0;
  bool test_mode_ = false;
};

// --- Link bring-up (2.3) with retries and fallback (2.4) ---------------------------------------------------------------------------

struct AmdDisplayFrlLinkConfig {
  AmdDisplayFrlPhyLink phy;           // the transmitter and HPO engine (lanes and clock follow the rate)
  uint32_t rate = 0;                  // the first rate to try (amd_display_frl_link_rate)
  uint32_t otg = 0;
  bool ips_v2 = false;                // the meter-buffer memory power of 2.3 step 2.1
  bool rc_compress_disable = false;   // the sink's HF-VSDB asks for the RC compression workaround (2.3 step 5)
  uint32_t attempts = 3;              // or the platform's preferred count
  // The stream's clock (2.3 step 4): the pixel clock, depth and encoding, the DP DTO source (DCN 3.0) and the DTBCLK DTO request.
  uint32_t pixel_clock_100hz = 0;
  uint32_t bpc = 8;
  AmdPixelEncoding encoding = AmdPixelEncoding::Rgb;
  uint32_t dprefclk_khz = 0;
  AmdDtbclkDtoRequest dtbclk;
  AmdDisplayFrlTrainingOptions training;
};

struct AmdDisplayFrlLinkResult {
  AmdDisplayFrlOutcome outcome = AmdDisplayFrlOutcome::Abort;
  uint32_t rate = 0;                  // the rate the link trained at (or the last tried)
  uint32_t attempts = 0;
  bool frl_start_seen = false;        // step 6 saw FRL_START (false: FLT_UPDATE, the 100 polls ran out, or FLT_NO_TIMEOUT skipped it)
};

class AmdDisplayFrlLink {
 public:
  AmdDisplayFrlLink(AmdDisplayHpoFrlLinkEncoder& encoder, AmdDisplayFrlTrainer& trainer, IAmdDisplayFrlPhy& phy, AmdDisplayPixelClock& clock,
                    AmdDisplayRegisterMap& registers, II2cBus& ddc, driver::ITimeSource& time, AmdDisplayVersion version)
      : encoder_(encoder), trainer_(trainer), phy_(phy), clock_(clock), registers_(registers), ddc_(ddc), time_(time), version_(version) {}

  // 2.3 steps 1 to 7 (the stream encoder, step 8, is the caller's): per attempt the PHY at the rate (1), the link encoder set-up (2) and
  // one training attempt (3); after a DropRate or Timeout the link output is disabled (link encoder and PHY), and after 200 ms the next
  // attempt runs one rate lower (up to `attempts`). Once trained: the pixel clock source and, on DCN 3.1 to 3.6, the DTBCLK DTO (4); the
  // output on (5); FRL start (6: unless FLT_NO_TIMEOUT, 0x10 polled every 2 ms 100 times, FRL_START or FLT_UPDATE cleared and ending
  // the wait, the end of the polls going on regardless); HDMISTREAMCLK (7, DCN 3.1+).
  // Ok with outcome Trained or NoFrl (the caller falls back to TMDS; the link is off again); Failed when every attempt failed or on a
  // PHY/I2C failure (outcome says which); the status of a register step that failed otherwise. BadArgument for a rate of 0 or above 9.
  [[nodiscard]] AmdDisplayStatus enable(const AmdDisplayFrlLinkConfig& config, AmdDisplayFrlLinkResult* result);
  // The reverse: HDMISTREAMCLK off (DCN 3.1+), the link encoder disabled (2.3 disable), the PHY off.
  [[nodiscard]] AmdDisplayStatus disable(const AmdDisplayFrlPhyLink& phy, uint32_t otg);

  static constexpr uint64_t kRetryDelayUs = 200000;   // 200 ms between attempts
  static constexpr uint32_t kStartPolls = 100;        // step 6: 100 polls ...
  static constexpr uint64_t kStartPollUs = 2000;      // ... every 2 ms

 private:
  [[nodiscard]] AmdDisplayStatus off(const AmdDisplayFrlPhyLink& phy);

  AmdDisplayHpoFrlLinkEncoder& encoder_;
  AmdDisplayFrlTrainer& trainer_;
  IAmdDisplayFrlPhy& phy_;
  AmdDisplayPixelClock& clock_;
  AmdDisplayRegisterMap& registers_;
  II2cBus& ddc_;
  driver::ITimeSource& time_;
  AmdDisplayVersion version_;
};

}  // namespace hardware::amd_display
