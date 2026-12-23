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

// The Haswell/Broadwell DDI ports (docs/Hardware/Intel/DisplayLegacy.md section 12.8) and their side of link training (12.7): the DP/eDP
// level numbering, the buffer translation tables (DisplayLegacy.Tables.md) and their writes, PORT_CLK_SEL, TRANS_CLK_SEL,
// TRANS_DDI_FUNC_CTL, TRANS_MSA_MISC and DP_TP_CTL; the DP/eDP pre-enable (link training through the shared DpLinkTrainer), enable and
// disable sequences; and the HDMI/DVI port enable and disable, whose infoframes (12.12) the caller writes between pre-enable and enable
// and turns off before disable.
//
// Ports by number: 0 A (eDP only), 1 B, 2 C, 3 D, 4 E (FDI to the PCH VGA DAC, or DP when DDI A has two lanes). Transcoders: 0 A, 1 B,
// 2 C, 3 eDP (kTranscoderEdp). One object per port, used by one thread at a time (the mode-set lock).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/DpLinkTrain.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDpPort.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyTables.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_display_legacy {

inline constexpr uint8_t kDdiPorts = 5, kPortE = 4;
inline constexpr uint32_t kDdiTranslationEntries = 9;    // DP, eDP and FDI entries 0 to 8
inline constexpr uint32_t kDdiHdmiTranslationSlot = 9;
inline constexpr uint64_t kDdiBufferActiveUs = 518;      // the buffer becomes active
inline constexpr uint64_t kDdiIdleDoneTimeoutUs = 2000;  // DP_TP_STATUS_IDLE_DONE
inline constexpr uint64_t kDdiBufferIdleTimeoutUs = 10000;
inline constexpr uint64_t kTranscoderOffTimeoutUs = 100000;

// The source maximum of the nine-entry table (section 12.8): vswing 2, pre-emphasis 3.
inline constexpr DpDriveLimits kDdiDriveLimits{2, 3};
// The DP/eDP level (0 to 8, the DDI_BUF_TRANS_SELECT value) of a drive; empty for a combination outside the table (3/0 is level 9,
// which the nine-entry table does not have).
[[nodiscard]] Optional<uint8_t> ddi_dp_level(const DpDrive& drive);
// The drive of a DP_TRAINING_LANEx_SET value limited to the DDI source (pre-emphasis to 3, swing to 2 and to 3 - pre-emphasis).
[[nodiscard]] DpDrive clamp_ddi_drive(uint8_t lane_set);

// The nine DP/eDP entries: Haswell's DP table, Broadwell's low-swing eDP table when the VBT selects it, else Broadwell's DP table.
[[nodiscard]] ArrayView<const tables::DdiBufferTranslation> ddi_dp_translations(Platform platform, bool edp_low_swing);
[[nodiscard]] ArrayView<const tables::DdiBufferTranslation> ddi_fdi_translations(Platform platform);
// The HDMI entry for slot 9: the VBT hdmi_level_shift if it names an entry of the table, else the table default (Haswell 6, Broadwell
// 7). `vbt_level_shift` < 0: no VBT value.
[[nodiscard]] Optional<tables::DdiBufferTranslation> ddi_hdmi_translation(Platform platform, int32_t vbt_level_shift);
// Writes entries 0 to 8 of DDI_BUF_TRANS_LO/HI(port). InvalidArgument unless `entries` has nine.
[[nodiscard]] DisplayStatus ddi_write_translations(const DisplayIo& io, uint8_t port, ArrayView<const tables::DdiBufferTranslation> entries);
[[nodiscard]] DisplayStatus ddi_write_hdmi_translation(const DisplayIo& io, uint8_t port, const tables::DdiBufferTranslation& entry);

// PORT_CLK_SEL for a DP link: LCPLL 810 for 162000 kHz, 1350 for 270000, 2700 for 540000.
[[nodiscard]] Optional<uint32_t> ddi_dp_port_clock(uint32_t link_khz);
// PORT_CLK_SEL for WRPLL 0 or 1, or the SPLL (`pll` 2).
[[nodiscard]] Optional<uint32_t> ddi_pll_port_clock(uint8_t pll);

enum class DdiMode : uint8_t { Hdmi = 0, Dvi = 1, DpSst = 2, DpMst = 3, Fdi = 4 };
struct DdiFunction {
  uint8_t port = 0;
  DdiMode mode = DdiMode::DpSst;
  uint32_t bpc = 8;                // 6, 8, 10, 12
  bool hsync_high = false;
  bool vsync_high = false;
  uint32_t lanes = 4;              // DP and FDI
  uint8_t edp_pipe = 0;            // the eDP transcoder's input pipe
  bool edp_pipe_a_onoff = false;   // pipe A through its panel fitter (on/off input) instead of the always-on input
};
// TRANS_DDI_FUNC_CTL with the enable bit; empty for a bpc, port, lane count or eDP input the register cannot hold.
[[nodiscard]] Optional<uint32_t> trans_ddi_func_ctl(uint8_t transcoder, const DdiFunction& function);
// TRANSCONF_ENABLE cleared and up to 100 ms for its state bit (Timeout otherwise).
[[nodiscard]] DisplayStatus ddi_transcoder_off(const DisplayIo& io, uint8_t transcoder);
// TRANS_MSA_MISC: synchronous clock, the bpc code (6 bpc 0, 8 bpc 1, 10 bpc 2, 12 bpc 3), CEA range.
[[nodiscard]] Optional<uint32_t> trans_msa_misc(uint32_t bpc, bool limited_range);

struct DdiDpSettings {
  uint8_t port = 1;
  uint8_t transcoder = 0;       // kTranscoderEdp for port A
  uint8_t pipe = 0;
  uint32_t lanes = 4;
  bool enhanced_framing = false;
  bool reversal = false;        // DDI_BUF_PORT_REVERSAL (VBT)
  bool a_4_lanes = false;       // DDI_A_4_LANES strap (Fuses::ddi_a_4_lanes)
  bool edp_low_swing = false;   // Broadwell eDP: the VBT selects the low-swing table
  uint32_t bpc = 8;
  bool hsync_high = false;
  bool vsync_high = false;
  bool limited_range = false;
  bool edp_pipe_a_onoff = false;
  // DisplayPort MST (section 12.24, ports B to D): DP_TP_CTL in MST mode from the start of training; TRANS_CLK_SEL and TRANS_MSA_MISC
  // are then each stream's (IntelDisplayLegacyDdiMst), not written by pre_enable, and the port is taken down by disable_port().
  bool mst = false;
};

class IntelDisplayLegacyDdiDp final : public IDpSource {
 public:
  explicit IntelDisplayLegacyDdiDp(const DisplayIo& io) : io_(io) {}
  IntelDisplayLegacyDdiDp(const IntelDisplayLegacyDdiDp&) = delete;
  IntelDisplayLegacyDdiDp& operator=(const IntelDisplayLegacyDdiDp&) = delete;

  // Encoder pre-enable (section 12.8 steps 1 to 9): buffer value, eDP panel on, PORT_CLK_SEL, the nine translations, DDI_BUF_CTL at
  // level 0, then SET_POWER D0 and link training (DP_TP_CTL enable, the buffer on, the levels in DDI_BUF_TRANS_SELECT; pattern 3 at
  // 5.4 Gbit/s when the sink has it; idle, and normal pixels for ports other than A, at the end), TRANS_CLK_SEL and TRANS_MSA_MISC.
  // WrongPlatform off Haswell/Broadwell; InvalidArgument for a port/transcoder/lane combination the hardware does not have (port A is
  // eDP on the eDP transcoder, four lanes only with DDI_A_4_LANES; port E at most two lanes and absent with DDI_A_4_LANES). A failed
  // training turns the buffer, DP_TP_CTL, the port clock and the panel off again: LinkFailed.
  [[nodiscard]] DisplayStatus pre_enable(IDpcdAux& aux, const Dpcd::Capabilities& caps, const DpLinkConfig& link, const DdiDpSettings& settings,
                                         const DpPanel& panel, DpLinkTrainer::Outcome* outcome = nullptr);
  // Encoder enable: TRANS_DDI_FUNC_CTL, TRANSCONF_ENABLE, port A's normal pixels, the backlight.
  [[nodiscard]] DisplayStatus enable(const DpPanel& panel);
  // Disable: backlight off, the port into idle, TRANSCONF off (and its state bit), the DDI function off with its port select, the panel
  // fitter off, SET_POWER D3 (with `aux`), TRANS_CLK_SEL 0, the buffer and DP_TP_CTL off, DDI_BUF_IS_IDLE, eDP panel off, PORT_CLK_SEL
  // none. Every step runs; the first failure is returned. The DP link needs no PLL of its own (LCPLL taps).
  [[nodiscard]] DisplayStatus disable(IDpcdAux* aux, const DpPanel& panel, bool* sink_powered_down = nullptr);
  // The port alone, after its last MST stream is gone (section 12.24 "the last stream then disables the port as for SST"): SET_POWER
  // D3 (with `aux`), the buffer and DP_TP_CTL off, DDI_BUF_IS_IDLE, PORT_CLK_SEL none. Every step runs; the first failure is returned.
  [[nodiscard]] DisplayStatus disable_port(IDpcdAux* aux, bool* sink_powered_down = nullptr);
  [[nodiscard]] bool ready() const { return ready_; }

  // IDpSource, called by DpLinkTrainer::train.
  bool start_training() override;
  bool set_pattern(uint8_t pattern) override;
  bool complete_training() override;
  bool set_drive(uint8_t lane_set) override;
  void delay_us(uint32_t microseconds) override { io_.delay_us(microseconds); }

  [[nodiscard]] uint32_t buffer_value() const { return buffer_; }
  [[nodiscard]] uint32_t tp_value() const { return tp_; }
  [[nodiscard]] uint8_t level() const { return level_; }

 private:
  void teardown(const DpPanel& panel);

  DisplayIo io_;
  DdiDpSettings settings_;
  uint32_t buffer_ = 0;
  uint32_t tp_ = 0;
  uint8_t level_ = 0;
  bool ready_ = false;
};

// --- HDMI and DVI on a DDI port

struct DdiHdmiSettings {
  uint8_t port = 1;           // B to E (port A is eDP only)
  uint8_t transcoder = 0;     // A to C
  uint8_t pipe = 0;
  uint8_t pll = 0;            // WRPLL 0 or 1 (ddi_pll_port_clock)
  bool dvi = false;
  uint32_t bpc = 8;
  bool hsync_high = false;
  bool vsync_high = false;
  bool reversal = false;
  int32_t vbt_level_shift = -1;
};
// Pre-enable: PORT_CLK_SEL = the PLL, TRANS_CLK_SEL = port + 1. (The caller writes the infoframes next.)
[[nodiscard]] DisplayStatus ddi_hdmi_pre_enable(const DisplayIo& io, const DdiHdmiSettings& settings);
// Enable: the HDMI entry into slot 9, DDI_BUF_CTL enable (518 us), TRANS_DDI_FUNC_CTL in HDMI or DVI mode, TRANSCONF_ENABLE.
[[nodiscard]] DisplayStatus ddi_hdmi_enable(const DisplayIo& io, const DdiHdmiSettings& settings);
// Disable (after the caller turned the infoframes off): TRANSCONF off, the DDI function off, the panel fitter off, TRANS_CLK_SEL 0,
// the buffer off and idle, PORT_CLK_SEL none. The WRPLL is the caller's to turn off when no other port uses it.
[[nodiscard]] DisplayStatus ddi_hdmi_disable(const DisplayIo& io, const DdiHdmiSettings& settings);

}  // namespace hardware::intel_display_legacy
