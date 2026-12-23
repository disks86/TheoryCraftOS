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

// The composite video encoder (VEC) of BCM2835/6/7 and BCM2711 (docs/Hardware/Broadcom/Vc4Display.md sections 12.13 and 15, Vc4Display.Downstream.md
// section 6): mode validation for the 525-line (htotal 858) and 625-line (htotal 864) timings, interlaced or progressive, the TV standard table, the
// enable and disable sequences, the 108 MHz clock and the BCM2835 power domain.
//
// The enable sequence runs in the CRTC's pre-configure step, so the pixel valve sees its 13.5 MHz clock when EN goes on; Linux runs it from the encoder's
// enable, after the CRTC's (the document does not place it in the 12.4 order). The VEC output goes off (VEC_CFG, DAC power-down) in the post-disable
// step, after the pixel valve has stopped video, and the clock and power domain in power-down.
//
// Not synchronized: the display device serializes calls. The steps may sleep (clock and power-domain calls).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayCrtc.hpp"

namespace hardware::vc4_display {

// The TV standards of 12.13, in the order of its table.
enum class TvStandard : uint8_t { Ntsc, Ntsc443, NtscJ, Pal, Pal60, PalM, PalN, Secam, Mono50, Mono60 };
inline constexpr uint32_t kTvStandardCount = 10;
const char* tv_standard_name(TvStandard standard);

struct TvStandardInfo {
  uint16_t htotal;          // 858 (525 lines) or 864 (625 lines)
  uint32_t config0;
  uint32_t config1;
  uint32_t custom_frequency;   // 0: none (CONFIG1.CUSTOM_FREQ clear, FREQ registers left alone)
};
const TvStandardInfo& tv_standard_info(TvStandard standard);

inline constexpr uint64_t kVecClockHz = 108'000'000;   // the pixel clock is a eighth of it: 13.5 MHz
inline constexpr uint32_t kVecSubcarrierPhase = 0x28;   // VEC_SCHPH: 360 * 0x28 / 256 = 39.375 degrees
inline constexpr uint32_t kVecClamp0Start = 0xac, kVecClamp0End = 0xec;

enum class VecStatus : uint8_t {
  Ok,
  BadHtotal,        // not 858 or 864, or not the standard's
  BadHdisplay,      // not a multiple of 4, or 0
  NoHsync,
  BadVtotal,        // more lines per field than 262 (858) or 312 (864)
  BadVdisplay,      // not 1..253 (858) or 1..305 (864)
  BadVsync,         // not after the active lines, not 3 lines long, or too few lines after it (4 for 858, 2 for 864)
  BadOrder,         // the mode's values are not ordered
  ClockFailed,      // the clock or the power domain answered an error
};
const char* vec_status_name(VecStatus status);

// The mode check of 12.13, against the standard's htotal.
[[nodiscard]] VecStatus vec_check_mode(const DisplayMode& mode, TvStandard standard);

// VEC_DAC_CONFIG of 12.13 step 8: BCM2835/6/7 and BCM2711 values.
uint32_t vec_dac_config(Generation generation);

class Vec final : public ICrtcEncoder {
 public:
  Vec(driver::IRegisterSpace& regs, driver::IResourceControl& resources, const driver::PlatformDevice& device, Generation generation);
  ~Vec();
  Vec(const Vec&) = delete;
  Vec& operator=(const Vec&) = delete;

  // The connector's TV mode property; used by the next enable.
  void set_standard(TvStandard standard) { standard_ = standard; }
  TvStandard standard() const { return standard_; }
  [[nodiscard]] VecStatus check(const DisplayMode& mode) const { return vec_check_mode(mode, standard_); }
  // No load detection: always connected.
  bool connected() const { return true; }

  // --- ICrtcEncoder
  Encoder kind() const override { return Encoder::Vec; }
  [[nodiscard]] bool pre_configure(const DisplayMode& mode) override;
  [[nodiscard]] bool pre_enable(const DisplayMode&) override { return true; }
  [[nodiscard]] bool post_enable(const DisplayMode&) override { return true; }
  void post_disable() override;
  void power_down() override;
  // Section 8 hands over HDMI outputs only; a VEC the firmware left on is switched off by the next modeset of its CRTC.
  [[nodiscard]] bool take_over() override { return true; }

  VecStatus last_status() const { return status_; }
  bool running() const { return output_on_; }
  bool powered() const { return powered_; }

 private:
  [[nodiscard]] VecStatus power_up();
  void write_enable(const DisplayMode& mode, const TvStandardInfo& info);

  driver::IRegisterSpace& regs_;
  driver::IResourceControl& resources_;
  const driver::PlatformDevice& device_;
  Generation generation_;
  TvStandard standard_ = TvStandard::Ntsc;
  VecStatus status_ = VecStatus::Ok;
  bool has_domain_ = false;
  bool powered_ = false;     // domain (when there is one) and clock on: the runtime reference of section 15
  bool output_on_ = false;   // VEC_CFG.VEC_EN set
};

}  // namespace hardware::vc4_display
