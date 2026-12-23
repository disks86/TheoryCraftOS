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

// Hot plug (docs/Hardware/Nvidia/DisplayEvo.md 12.13.2) and the backlight (12.12).
//
// NvEvoHotplug ties connectors to their hot-plug GPIO: the connector table's HPD index (0 to 6) names a GPIO function (0x07, 0x08, 0x51,
// 0x52, 0x5e, 0x5f, 0x60), the GPIO table names its line; both edges of that line are enabled, and the deferred routine's GPIO events
// are turned into "connector c changed, and is now present or not" for the owner to re-probe (EDID over I2C, DAC load detection). DP and
// eDP report plug, unplug and IRQ_HPD through the AUX interrupts instead (NvEvoAuxInterrupts); nv_evo_dp_irq_hpd() reads what a sink's
// IRQ_HPD pulse is about (DPCD 0x200 to 0x205). NV04 has no hot-plug interrupt: the owner polls connected().
//
// NvEvoBacklight drives the panel backlight of 12.12: the NV40 PMC field, the NV50 to GT200 SOR PWM, the GT215+ SOR PWM with its divider,
// and the eDP capability check that sends a panel's backlight over AUX instead.
//
// Locking: both are used by the owner's thread (the deferred routine), serialized with its other GPIO and SOR register work.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoBios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoGpio.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoStatus.hpp"

namespace hardware::nv_evo {

class NvEvoHotplug {
 public:
  static constexpr uint32_t kMaxConnectors = 16;

  NvEvoHotplug(NvEvoGpio& gpio, const INvEvoBios& bios);

  // Watches connector `connector` whose connector-table HPD index is `hpd_index`: enables both edges of its GPIO line. NotFound when the
  // GPIO table has no line for that function (the connector has no hot plug: poll it); BadArgument for an index past 6 or a connector
  // number past kMaxConnectors.
  [[nodiscard]] NvEvoStatus watch(uint32_t connector, uint32_t hpd_index);
  // Stops watching: disables both edges (unless another watched connector shares the line).
  [[nodiscard]] NvEvoStatus unwatch(uint32_t connector);
  // Whether the connector's sink is present now (its HPD function's logical state).
  [[nodiscard]] NvEvoStatus connected(uint32_t connector, bool& present);
  // Turns GPIO edges into connectors: bit c of `changed` = a watched connector whose line had an edge; bit c of `present` = its state
  // read after the edge (valid for the changed bits).
  [[nodiscard]] NvEvoStatus decode(const NvEvoGpioEvents& events, uint32_t& changed, uint32_t& present);

 private:
  struct Watch {
    bool active = false;
    uint8_t function = 0;
    uint8_t line = 0;
  };
  NvEvoGpio& gpio_;
  const INvEvoBios& bios_;
  Watch watches_[kMaxConnectors];
};

// What a DP sink's IRQ_HPD pulse reports (DPCD 0x200 to 0x205): the sink count, the device service IRQ vector, the lane status words and
// the alignment / sink status. The vector's bits are left for the handler of each request to clear.
struct NvEvoDpIrqStatus {
  uint8_t sink_count = 0;      // 0x200
  uint8_t service_irq = 0;     // 0x201
  uint8_t lane01 = 0;          // 0x202
  uint8_t lane23 = 0;          // 0x203
  uint8_t align = 0;           // 0x204 (bit 0 interlane align done, bit 6 downstream port status changed, bit 7 link status updated)
  uint8_t sink_status = 0;     // 0x205
};
[[nodiscard]] bool nv_evo_dp_irq_hpd(hardware::IDpcdAux& aux, NvEvoDpIrqStatus& out);

// The backlight register forms of 12.12.
enum class NvEvoBacklightKind : uint8_t { None, Nv40Pmc, Nv50Sor, Gt215Sor };

class NvEvoBacklight {
 public:
  // `sor`: the SOR driving the panel (NV50+). `gsp_rm`: GSP-RM owns the SORs (TU102+ with GSP-RM): every call answers GspOwned.
  NvEvoBacklight(driver::IRegisterSpace& bar0, const NvEvoChip& chip, uint32_t sor = 0, bool gsp_rm = false);

  NvEvoBacklightKind kind() const { return kind_; }
  // The level range: 0 to 31 on NV40 (the raw field), 0 to 100 (percent) on the SOR forms.
  uint32_t max_level() const { return kind_ == NvEvoBacklightKind::Nv40Pmc ? 31u : 100u; }

  // Whether the panel's backlight is controlled here. NV40: the field reads non-zero at load (a 0 means no control on this board).
  [[nodiscard]] NvEvoStatus probe(bool& present);
  [[nodiscard]] NvEvoStatus get(uint32_t& level);
  // BadArgument above max_level(). GT215+: Unsupported when the divider reads 0 (no PWM period programmed: nothing is written).
  [[nodiscard]] NvEvoStatus set(uint32_t level);

 private:
  [[nodiscard]] NvEvoStatus usable() const;

  driver::IRegisterSpace& bar0_;
  NvEvoBacklightKind kind_ = NvEvoBacklightKind::None;
  uint32_t sor_;
  bool gsp_rm_;
};

// eDP panels (12.12): AUX backlight is used when DPCD 0x701 bit 1 and 0x702 bit 2 are both set.
[[nodiscard]] bool nv_evo_edp_aux_backlight(hardware::IDpcdAux& aux, bool& supported);

}  // namespace hardware::nv_evo
