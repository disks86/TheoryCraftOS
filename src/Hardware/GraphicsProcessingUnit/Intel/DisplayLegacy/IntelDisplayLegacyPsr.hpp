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

// Panel self refresh (PSR1) on the eDP panel of DDI A, Haswell and Broadwell (docs/Hardware/Intel/DisplayLegacy.md section 12.23; the
// sink side in DisplaySkylakeAndLater.md 12.11.2):
//
//   - read_psr_sink(): the sink's PSR version, capabilities, setup time and synchronisation latency;
//   - plan_psr(): whether PSR may run (DDI A, a PSR sink, the setup time inside the vertical blank, no interlace, no audio on the eDP
//     transcoder) and every value the enable writes: SRD_CTL (idle frames, maximum sleep, link entry time, link standby, TP times with
//     workaround 0479, TPS3, CRC), SRD_DEBUG, DP_PSR_EN_CFG, the exit AUX message; pure;
//   - IntelDisplayLegacyPsr: enable (sink, exit AUX message, masks, interrupts, the VSC DIP, the chicken bits, SRD_CTL), forced exit
//     (CURSURFLIVE), deactivate/activate with the idle wait, disable, the eDP link-training maximum-sleep workaround, the PSR interrupt
//     and the state and residency readout.
//
// Single frame update (SRD_CTL bit 30) is not used, as in the reference driver. Used under the mode-set lock, one thread at a time;
// take_interrupts() from the family unit's interrupt work.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyAux.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyTiming.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyVbt.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_display_legacy {

namespace psr {
// DPCD (DisplayPort standard; DisplaySkylakeAndLater.md 12.11.2).
inline constexpr uint32_t kDpcdPsrSupport = 0x070;      // PSR version, 0: none
inline constexpr uint32_t kDpcdPsrCaps = 0x071;         // 3:1 setup time code
inline constexpr uint32_t kDpcdPsrEnCfg = 0x170;        // 0 enable, 1 main link active, 2 CRC verification
inline constexpr uint32_t kDpcdSyncLatency = 0x2009;    // 3:0 frames
inline constexpr uint8_t kEnCfgEnable = 1u << 0;
inline constexpr uint8_t kEnCfgMainLinkActive = 1u << 1;
inline constexpr uint8_t kEnCfgCrcVerification = 1u << 2;
inline constexpr uint8_t kDefaultSyncLatency = 8;        // when 0x2009 cannot be read

// SRD_CTL (12.23 table).
inline constexpr uint32_t kCtlEnable = 1u << 31;
inline constexpr uint32_t kCtlSingleFrame = 1u << 30;
inline constexpr uint32_t kCtlRestoreActiveContext = 1u << 29;   // hardware owned: preserved on every write
inline constexpr uint32_t kCtlLinkStandby = 1u << 27;
inline constexpr uint32_t kCtlMinLinkEntryShift = 25;
inline constexpr uint32_t kCtlMaxSleepShift = 20;
inline constexpr uint32_t kCtlMaxSleepMask = 0x1Fu << 20;
inline constexpr uint32_t kCtlSkipAuxExit = 1u << 12;
inline constexpr uint32_t kCtlTp1Tp3 = 1u << 11;
inline constexpr uint32_t kCtlCrcEnable = 1u << 10;
inline constexpr uint32_t kCtlTp23TimeShift = 8;
inline constexpr uint32_t kCtlTp1TimeShift = 4;
inline constexpr uint32_t kCtlIdleFramesMask = 0xFu;
inline constexpr uint32_t kMaxSleepDefault = 0x1F;

// SRD_DEBUG masks.
inline constexpr uint32_t kDebugMaskMaxSleep = 1u << 28;
inline constexpr uint32_t kDebugMaskLpsp = 1u << 27;
inline constexpr uint32_t kDebugMaskMemup = 1u << 26;
inline constexpr uint32_t kDebugMaskHpd = 1u << 25;
inline constexpr uint32_t kDebugMaskSpriteEnable = 1u << 21;   // Haswell

// SRD_STATUS state (31:29), the eDP bits of EDP_PSR_IMR/IIR.
inline constexpr uint32_t kStatusStateShift = 29;
inline constexpr uint32_t kIrqError = 1u << 2;
inline constexpr uint32_t kIrqPostExit = 1u << 1;
inline constexpr uint32_t kIrqPreEntry = 1u << 0;
inline constexpr uint32_t kIrqAll = kIrqError | kIrqPostExit | kIrqPreEntry;

// Waits of 12.23.
inline constexpr uint64_t kIdleTimeoutUs = 2000000;
inline constexpr uint64_t kIdlePollUs = 1000;
}  // namespace psr

enum class PsrState : uint8_t { Idle = 0, SrdOnAck = 1, SrdEnt = 2, BufOff = 3, BufOn = 4, AuxAck = 5, SrdOffAck = 6, Unknown = 7 };

// What the sink reports.
struct PsrSink {
  uint8_t version = 0;          // DPCD 0x070 (0: no PSR)
  uint8_t caps = 0;             // DPCD 0x071
  uint8_t sync_latency = psr::kDefaultSyncLatency;
  bool tps3 = false;            // the sink takes training pattern 3 (Dpcd::Capabilities::tps3)
};

// Reads 0x070/0x071 (false when they cannot be read) and the sync latency (the default 8 when 0x2009 cannot be read).
[[nodiscard]] bool read_psr_sink(IDpcdAux& aux, const Dpcd::Capabilities& caps, PsrSink* out);
// The PSR setup time of DPCD 0x071 bits 3:1 in microseconds (codes 0 to 6: 330 down to 0 in 55 us steps); empty for code 7.
[[nodiscard]] Optional<uint32_t> psr_setup_time_us(uint8_t caps);
// The SRD_CTL TP time code of a wake-up time: 0 us -> 3, up to 100 us -> 1, up to 500 us -> 0, above -> 2.
[[nodiscard]] uint32_t psr_tp_code(uint32_t us);

// The panel's PSR configuration (from the VBT, section 12.23).
struct PsrSettings {
  bool link_standby = false;    // VBT full_link
  uint8_t idle_frames = 0;      // VBT idle frames
  uint32_t tp1_us = 0;          // VBT TP1 wake-up time
  uint32_t tp2_tp3_us = 0;      // VBT TP2/TP3 wake-up time
};
[[nodiscard]] PsrSettings psr_settings_from_vbt(const VbtPsr& vbt);

struct PsrRequest {
  uint8_t ddi_port = 0;         // must be 0 (DDI A, the eDP panel)
  DisplayMode mode;             // the mode the eDP transcoder runs
  bool audio = false;           // audio is sent on the eDP transcoder
  bool haswell_ult = false;     // Haswell ULT: LPSP exits are masked too
  PsrSettings settings;
  PsrSink sink;
};

enum class PsrCheck : uint8_t { Ok, WrongPlatform, NotPortA, NoSinkSupport, BadSetupTime, SetupTooLong, Interlaced, Audio };
[[nodiscard]] const char* psr_check_name(PsrCheck check);

struct PsrPlan {
  uint32_t srd_ctl = 0;         // with the enable bit, without bit 29 (preserved from the register)
  uint32_t debug = 0;           // SRD_DEBUG
  uint8_t sink_config = 0;      // DP_PSR_EN_CFG without the enable bit
  uint32_t setup_lines = 0;     // the sink's setup time in lines of the mode
  uint32_t idle_frames = 0;
};

// Section 12.23 "Availability" and enable steps 1, 3 and 5. Pure.
[[nodiscard]] Optional<PsrPlan> plan_psr(const Chip& chip, const PsrRequest& request, PsrCheck* why = nullptr);

class IntelDisplayLegacyPsr {
 public:
  // `aux` is the AUX channel of port A: the sink's DPCD and the control value the hardware's exit message uses.
  IntelDisplayLegacyPsr(const DisplayIo& io, IntelDisplayLegacyAux& aux) : io_(io), aux_(aux) {}
  IntelDisplayLegacyPsr(const IntelDisplayLegacyPsr&) = delete;
  IntelDisplayLegacyPsr& operator=(const IntelDisplayLegacyPsr&) = delete;

  [[nodiscard]] bool exists() const;

  // Enable (after the pipe and planes run): the sink (DP_PSR_EN_CFG without, then with the enable), the exit AUX message
  // (SRD_AUX_DATA, SRD_AUX_CTL), SRD_DEBUG, the PSR error interrupt when `unmask_error` (EDP_PSR_IMR), the VSC DIP of the eDP
  // transcoder, CHICKEN_PAR1_1 / CHICKEN_PIPESL_1, then SRD_CTL (bit 29 kept). WrongState when PSR is already on; LinkFailed when the
  // sink cannot be configured (nothing is enabled then).
  [[nodiscard]] DisplayStatus enable(const PsrPlan& plan, bool unmask_error);
  // Forces an exit after a front-buffer change: CURSURFLIVE(pipe). WrongState when PSR is not enabled.
  [[nodiscard]] DisplayStatus force_exit(uint8_t pipe);
  // Clears the enable bit and waits up to 2 s for SRD_STATUS idle (Timeout otherwise). Nothing happens when not active.
  [[nodiscard]] DisplayStatus deactivate();
  // Sets the enable bit again after deactivate(). WrongState when enable() has not run (or disable() did).
  [[nodiscard]] DisplayStatus activate();
  // Deactivate, then DP_PSR_EN_CFG = 0 and the error interrupt masked again. The first failure is returned; every step runs.
  [[nodiscard]] DisplayStatus disable();

  // The eDP link-training workaround: maximum sleep time 0 in SRD_CTL before training, the saved value back after TRANSCONF of the
  // eDP transcoder is enabled.
  void before_link_training();
  void after_transcoder_enable();

  // The PSR interrupt (DE_IIR bit 19 / GEN8_DE_MISC_IIR bit 19 led here): the eDP bits of EDP_PSR_IIR, acknowledged. An error
  // deactivates PSR (it stays off until activate()).
  [[nodiscard]] uint32_t take_interrupts();
  [[nodiscard]] PsrState state() const;
  [[nodiscard]] uint32_t residency() const;
  [[nodiscard]] bool enabled() const { return enabled_; }
  [[nodiscard]] bool active() const { return active_; }

 private:
  [[nodiscard]] uint32_t address(uint32_t offset_in_block, uint32_t element = 0) const;
  [[nodiscard]] bool write_sink(uint8_t value);
  void write_vsc();

  DisplayIo io_;
  IntelDisplayLegacyAux& aux_;
  PsrPlan plan_{};
  bool enabled_ = false;
  bool active_ = false;
  bool training_ = false;
  uint32_t saved_sleep_ = 0;
};

}  // namespace hardware::intel_display_legacy
