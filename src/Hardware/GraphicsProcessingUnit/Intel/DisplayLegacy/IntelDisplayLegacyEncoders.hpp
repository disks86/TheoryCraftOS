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

// The outputs of the unit as IModeSetEncoder (docs/Hardware/Intel/DisplayLegacy.md sections 12.1 to 12.4: the "encoder" steps): thin
// adapters that map the sequence's pre-enable, enable, disable and post-disable steps onto the port classes of sections 12.6, 12.11,
// 12.12 and 12.14. The sync polarities and the pipe come from the EncoderContext of the mode set; everything else from the settings
// the adapter was built with. An adapter refers to its port objects, which the family unit owns and keeps alive while it is used.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyCrt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDdi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDpPort.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyHdmi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyLvds.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyModeSet.hpp"

namespace hardware::intel_display_legacy {

// Analog VGA (section 12.11): pre-enable writes the port with the DAC off (GMCH: BCLRPAT 0 first), enable the DAC on, disable off.
class IntelDisplayLegacyCrtEncoder final : public IModeSetEncoder {
 public:
  explicit IntelDisplayLegacyCrtEncoder(const DisplayIo& io) : io_(io) {}
  [[nodiscard]] uint32_t outputs() const override { return kOutputVga; }
  [[nodiscard]] PllOutput pll_output() const override { return PllOutput::Analog; }
  [[nodiscard]] DisplayStatus pre_enable(const EncoderContext& context) override;
  [[nodiscard]] DisplayStatus enable(const EncoderContext& context) override;
  [[nodiscard]] DisplayStatus disable(const EncoderContext& context) override;
  [[nodiscard]] DisplayStatus post_disable(const EncoderContext& context) override;

 private:
  [[nodiscard]] static CrtSettings settings_of(const EncoderContext& context);
  DisplayIo io_;
};

// LVDS (section 12.14): pre-enable powers the pins (before the PLL), enable the port, panel and backlight, disable the reverse.
class IntelDisplayLegacyLvdsEncoder final : public IModeSetEncoder {
 public:
  IntelDisplayLegacyLvdsEncoder(IntelDisplayLegacyLvds& lvds, IntelDisplayLegacyPps& pps, IntelDisplayLegacyBacklight* backlight,
                                const LvdsSettings& settings, uint32_t level)
      : lvds_(lvds), pps_(pps), backlight_(backlight), settings_(settings), level_(level) {}
  [[nodiscard]] uint32_t outputs() const override { return kOutputLvds; }
  [[nodiscard]] PllOutput pll_output() const override { return PllOutput::Lvds; }
  [[nodiscard]] DisplayStatus pre_enable(const EncoderContext& context) override;
  [[nodiscard]] DisplayStatus enable(const EncoderContext& context) override;
  [[nodiscard]] DisplayStatus disable(const EncoderContext& context) override;
  [[nodiscard]] DisplayStatus post_disable(const EncoderContext& context) override;
  void set_level(uint32_t level) { level_ = level; }

 private:
  IntelDisplayLegacyLvds& lvds_;
  IntelDisplayLegacyPps& pps_;
  IntelDisplayLegacyBacklight* backlight_;
  LvdsSettings settings_;
  uint32_t level_;
};

// HDMI/DVI (section 12.12): pre-enable prepares the port and sets the infoframes, enable after the transcoder runs, disable switches
// the port and the infoframes off (with the Ibex Peak pipe B workaround when `interrupts` is given).
// Valleyview/Cherryview (section 12.2): pre-PLL-enable prepares the port and runs the PHY steps before the PLL (lanes in reset, clock
// channel; Cherryview through EncoderContext::chv_phy, InvalidArgument without it); pre-enable sets the infoframes and turns the port
// on (PHY lane programming, HDMI signal levels, lanes ready); enable has nothing left; post-PLL-disable (Cherryview) clears the clock
// distribution and the lane overrides again.
class IntelDisplayLegacyHdmiEncoder final : public IModeSetEncoder {
 public:
  IntelDisplayLegacyHdmiEncoder(const DisplayIo& io, IntelDisplayLegacyHdmiPort& port, uint8_t port_number, const HdmiPortSettings& settings,
                                const InfoframeSet* infoframes, DisplayInterrupts* interrupts)
      : io_(io), port_(port), port_number_(port_number), settings_(settings), infoframes_(infoframes), interrupts_(interrupts) {}
  [[nodiscard]] uint32_t outputs() const override { return kOutputHdmiB << (port_number_ - 1); }
  [[nodiscard]] PllOutput pll_output() const override { return PllOutput::Hdmi; }
  [[nodiscard]] DisplayStatus pre_pll_enable(const EncoderContext& context) override;
  [[nodiscard]] DisplayStatus pre_enable(const EncoderContext& context) override;
  [[nodiscard]] DisplayStatus enable(const EncoderContext& context) override;
  [[nodiscard]] DisplayStatus disable(const EncoderContext& context) override;
  [[nodiscard]] DisplayStatus post_disable(const EncoderContext& context) override;
  [[nodiscard]] DisplayStatus post_pll_disable(const EncoderContext& context) override;

 private:
  [[nodiscard]] bool dpio_phy() const;
  [[nodiscard]] DisplayStatus prepare(const EncoderContext& context);
  [[nodiscard]] DisplayStatus set_infoframes(const EncoderContext& context);
  DisplayIo io_;
  IntelDisplayLegacyHdmiPort& port_;
  uint8_t port_number_;
  HdmiPortSettings settings_;
  const InfoframeSet* infoframes_;
  DisplayInterrupts* interrupts_;
  bool phy_clocks_ = false;   // Cherryview: pre-PLL-enable set up the clock distribution
  bool cl2_taken_ = false;    // Cherryview: and took the common lane 2 override
};

// DisplayPort and eDP (sections 12.6, 12.7): pre-enable prepares the port value (the CPU eDP port A of Ironlake to Ivy Bridge first
// starts its eDP PLL at the link rate, section 12.3 step 2), enable lights the port and trains the link at `link`, disable powers the
// sink and the panel down, post-disable switches the port off (and port A's eDP PLL).
// Valleyview/Cherryview (section 12.2): pre-PLL-enable prepares the port value and runs the PHY steps before the PLL; pre-enable the
// PHY steps before the port (used clock channel; Cherryview TX FIFO reset source, lane stagger and data lane reset release); enable
// lights the port after the transcoder runs and trains (12.6); post-PLL-disable releases the Cherryview clock distribution. On these
// parts the eDP panel power sequencer must already be bound to the port (vlv_pps_kick, section 12.16) when the mode set starts.
class IntelDisplayLegacyDpEncoder final : public IModeSetEncoder {
 public:
  IntelDisplayLegacyDpEncoder(const DisplayIo& io, IntelDisplayLegacyDpPort& port, uint8_t port_number, IDpcdAux& aux,
                              const Dpcd::Capabilities& caps, const DpLinkConfig& link, const DpPanel& panel, const DpPortSettings& settings)
      : io_(io), port_(port), port_number_(port_number), aux_(aux), caps_(caps), link_(link), panel_(panel), settings_(settings) {}
  [[nodiscard]] uint32_t outputs() const override { return kOutputDpA << port_number_; }
  [[nodiscard]] PllOutput pll_output() const override { return PllOutput::DisplayPort; }
  [[nodiscard]] Optional<DpLinkConfig> dp_link() const override { return link_; }
  [[nodiscard]] Optional<uint8_t> dp_port() const override { return port_number_; }
  [[nodiscard]] bool dp_enhanced_framing() const override { return settings_.enhanced_framing; }
  [[nodiscard]] DisplayStatus pre_pll_enable(const EncoderContext& context) override;
  [[nodiscard]] DisplayStatus pre_enable(const EncoderContext& context) override;
  [[nodiscard]] DisplayStatus enable(const EncoderContext& context) override;
  [[nodiscard]] DisplayStatus disable(const EncoderContext& context) override;
  [[nodiscard]] DisplayStatus post_disable(const EncoderContext& context) override;
  [[nodiscard]] DisplayStatus post_pll_disable(const EncoderContext& context) override;
  // The trainer's result of the last enable().
  [[nodiscard]] const DpLinkTrainer::Outcome& outcome() const { return outcome_; }

 private:
  [[nodiscard]] bool cpu_edp() const;
  [[nodiscard]] bool dpio_phy() const;
  [[nodiscard]] DisplayStatus prepare(const EncoderContext& context);
  DisplayIo io_;
  IntelDisplayLegacyDpPort& port_;
  uint8_t port_number_;
  IDpcdAux& aux_;
  Dpcd::Capabilities caps_;
  DpLinkConfig link_;
  DpPanel panel_;
  DpPortSettings settings_;
  DpLinkTrainer::Outcome outcome_{};
  bool phy_clocks_ = false;   // Cherryview: pre-PLL-enable set up the clock distribution
  bool cl2_taken_ = false;    // Cherryview: and took the common lane 2 override
};

// --- Haswell/Broadwell DDI outputs (section 12.4). Their enable() turns the DDI function and the transcoder on, their disable() off.

// DisplayPort/eDP on a DDI port (section 12.8): pre-enable is the whole port bring-up with link training, enable the DDI function, the
// transcoder and the backlight, disable everything in the order of 12.8. The transcoder, pipe and bpc come from the EncoderContext.
class IntelDisplayLegacyDdiDpEncoder final : public IModeSetEncoder {
 public:
  IntelDisplayLegacyDdiDpEncoder(IntelDisplayLegacyDdiDp& port, IDpcdAux& aux, const Dpcd::Capabilities& caps, const DpLinkConfig& link,
                                 const DdiDpSettings& settings, const DpPanel& panel)
      : port_(port), aux_(aux), caps_(caps), link_(link), settings_(settings), panel_(panel) {}
  [[nodiscard]] uint32_t outputs() const override { return kOutputDdiA << settings_.port; }
  [[nodiscard]] PllOutput pll_output() const override { return PllOutput::DisplayPort; }
  [[nodiscard]] Optional<DpLinkConfig> dp_link() const override { return link_; }
  [[nodiscard]] Optional<uint8_t> dp_port() const override { return settings_.port; }
  [[nodiscard]] bool dp_enhanced_framing() const override { return settings_.enhanced_framing; }
  [[nodiscard]] DisplayStatus pre_enable(const EncoderContext& context) override;
  [[nodiscard]] DisplayStatus enable(const EncoderContext& context) override;
  [[nodiscard]] DisplayStatus disable(const EncoderContext& context) override;
  [[nodiscard]] DisplayStatus post_disable(const EncoderContext& context) override;
  [[nodiscard]] const DpLinkTrainer::Outcome& outcome() const { return outcome_; }

 private:
  IntelDisplayLegacyDdiDp& port_;
  IDpcdAux& aux_;
  Dpcd::Capabilities caps_;
  DpLinkConfig link_;
  DdiDpSettings settings_;
  DpPanel panel_;
  DpLinkTrainer::Outcome outcome_{};
  bool up_ = false;   // pre_enable() succeeded and disable() has not run
};

// HDMI/DVI on a DDI port (section 12.8, infoframes 12.12): pre-enable selects the WRPLL the mode set runs (EncoderContext::port_pll)
// and the transcoder clock and sets the infoframes; enable the buffer, the DDI function and the transcoder; disable the infoframes, then
// the transcoder, function, fitter, buffer and clock.
class IntelDisplayLegacyDdiHdmiEncoder final : public IModeSetEncoder {
 public:
  IntelDisplayLegacyDdiHdmiEncoder(const DisplayIo& io, const DdiHdmiSettings& settings, const InfoframeSet* infoframes)
      : io_(io), settings_(settings), infoframes_(infoframes) {}
  [[nodiscard]] uint32_t outputs() const override { return kOutputDdiA << settings_.port; }
  [[nodiscard]] PllOutput pll_output() const override { return PllOutput::Hdmi; }
  [[nodiscard]] DisplayStatus pre_enable(const EncoderContext& context) override;
  [[nodiscard]] DisplayStatus enable(const EncoderContext& context) override;
  [[nodiscard]] DisplayStatus disable(const EncoderContext& context) override;
  [[nodiscard]] DisplayStatus post_disable(const EncoderContext& context) override;

 private:
  [[nodiscard]] DdiHdmiSettings settings_of(const EncoderContext& context) const;
  DisplayIo io_;
  DdiHdmiSettings settings_;
  const InfoframeSet* infoframes_;
  bool selected_ = false;   // pre_enable() programmed the clocks
};

// The Lynx Point VGA DAC through FDI on DDI E (sections 12.10, 12.11): pre-enable trains FDI (the SPLL runs), enable sets the DDI
// function (FDI mode), the transcoder, the PCH transcoder with iCLKIP at the mode's clock and the DAC; disable undoes all of it.
class IntelDisplayLegacyHswCrtEncoder final : public IModeSetEncoder {
 public:
  IntelDisplayLegacyHswCrtEncoder(const DisplayIo& io, bool fdi_polarity_reversed) : io_(io), polarity_reversed_(fdi_polarity_reversed) {}
  [[nodiscard]] uint32_t outputs() const override { return kOutputDdiE; }   // as the readout finds it: DDI E in FDI mode
  [[nodiscard]] PllOutput pll_output() const override { return PllOutput::Analog; }
  [[nodiscard]] DisplayStatus pre_enable(const EncoderContext& context) override;
  [[nodiscard]] DisplayStatus enable(const EncoderContext& context) override;
  [[nodiscard]] DisplayStatus disable(const EncoderContext& context) override;
  [[nodiscard]] DisplayStatus post_disable(const EncoderContext& context) override;
  // The clock iCLKIP made for the last enable() (the pipe's real pixel clock).
  [[nodiscard]] uint32_t pixel_clock_khz() const { return pixel_clock_khz_; }

 private:
  DisplayIo io_;
  bool polarity_reversed_;
  bool trained_ = false;
  bool pch_on_ = false;
  uint32_t pixel_clock_khz_ = 0;
};

}  // namespace hardware::intel_display_legacy
