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

// HDMI on a DDI (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.5.6):
//
//   IntelDisplaySklScdc   the sink's Status and Control Data Channel over the DDC bus (I2C address 0x54): TMDS configuration
//                         (scrambling, 1/40 bit clock ratio) and the scrambling status (HDMI 2.0, see the status file's gaps)
//   IntelDisplaySklHdmi   the enable (pre-enable: clock, IO power, Type-C DP mode, TRANS_CLK_SEL, infoframes; then
//                         TRANS_DDI_FUNC_CTL and the transcoder; then the sink's scrambling, the version 9 entry 9, the 14+ D2D link,
//                         the signal levels, WA #1143, combo lane power-up, DDI_BUF_CTL and its idle wait, the sink's scrambling
//                         status) and the disable (the 100 ms quirk after TRANS_DDI_FUNC_CTL included).
//
// The waits sleep: thread context only. Not synchronised: a port belongs to its commit.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDdi.hpp"

namespace hardware::intel_display_skl {

// TMDS character rates above 340 MHz need scrambling and the 1/40 bit clock ratio.
inline constexpr uint32_t kHdmiScramblingThresholdKhz = 340000;
[[nodiscard]] constexpr bool hdmi_needs_scrambling(uint32_t tmds_khz) { return tmds_khz > kHdmiScramblingThresholdKhz; }

class IntelDisplaySklScdc {
 public:
  static constexpr uint8_t kAddress = 0x54, kSinkVersion = 0x01, kSourceVersion = 0x02, kTmdsConfig = 0x20, kScramblerStatus = 0x21;
  static constexpr uint8_t kScramblingEnable = 0x01, kBitClockRatio40 = 0x02, kScramblingStatus = 0x01;

  explicit IntelDisplaySklScdc(II2cBus& ddc) : ddc_(ddc) {}
  [[nodiscard]] bool read(uint8_t offset, uint8_t* value);
  [[nodiscard]] bool write(uint8_t offset, uint8_t value);
  // TMDS_CONFIG: scrambling and the bit clock ratio together.
  [[nodiscard]] bool set_tmds(bool scrambling, bool ratio_40);
  [[nodiscard]] bool scrambling_live(bool* live);

 private:
  II2cBus& ddc_;
};

struct HdmiPortConfig {
  uint8_t port = kPortB;
  uint8_t transcoder = kTranscoderA;
  DdiOutput output = DdiOutput::Hdmi;   // Hdmi, or Dvi for a DVI sink (no scrambling, no infoframes)
  uint8_t lanes = 3;                    // 3 TMDS, 4 FRL (version 14+)
  uint32_t port_clock = 0;              // TMDS character rate kHz
  uint8_t bpc = 8;
  bool hsync_high = false, vsync_high = false;
  bool lane_reversal = false, ddi_a_4_lanes = false;
  bool type_c = false, thunderbolt = false;
  bool sink_scrambling = false;         // the sink's SCDC is present (HF-VSDB SCDC_Present), required above 340 MHz
  bool sink_needs_delay = false;        // the 100 ms quirk after TRANS_DDI_FUNC_CTL is cleared
  uint8_t level = 0;                    // hdmi_signal_level()
  bool vbt_iboost = false;
  uint8_t vbt_iboost_value = 0;
};

enum class [[nodiscard]] HdmiStatus : uint8_t {
  Ok, BadConfig, NoScdc, Clock, IoPower, DpMode, TransClock, Infoframes, FuncCtl, Transcoder, Scdc, SignalLevels, D2d, LanePower, Buffer,
  ScramblingNotLive,   // everything is enabled but the sink never reported scrambling (the picture may be missing)
};
const char* hdmi_status_name(HdmiStatus status);

class IntelDisplaySklHdmi {
 public:
  static constexpr uint64_t kScramblingTimeoutUs = 200'000, kScramblingPollUs = 10'000, kQuirkDelayUs = 100'000;

  IntelDisplaySklHdmi(IntelDisplaySklDdi& ddi, IntelDisplaySklSignalLevels& levels, driver::ITimeSource& time, const DisplayInfo& info)
      : ddi_(ddi), levels_(levels), time_(time), info_(info) {}

  // `scdc` may be null for a sink without SCDC (DVI, HDMI 1.4 at 340 MHz or less). `table` is the HDMI buffer translation table.
  [[nodiscard]] HdmiStatus enable(const HdmiPortConfig& config, const BufTransView& table, IDdiHooks& hooks, IntelDisplaySklScdc* scdc,
                                  IPhyLevels* phy_levels);
  void disable(const HdmiPortConfig& config, IDdiHooks& hooks, IntelDisplaySklScdc* scdc);

 private:
  DdiLink link_of(const HdmiPortConfig& c, uint32_t buf_ctl) const;

  IntelDisplaySklDdi& ddi_;
  IntelDisplaySklSignalLevels& levels_;
  driver::ITimeSource& time_;
  DisplayInfo info_;
};

}  // namespace hardware::intel_display_skl
