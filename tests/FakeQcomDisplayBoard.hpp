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

// Host tests only: the DPU side of a Qualcomm display board (DisplayMdpDpu.md 5, 10.1) as register models whose "hardware" runs on
// the virtual clock: every interrupt STATUS/CLEAR pair, a CTL_FLUSH that the next vsync latches (it reads 0 again and the vsync of every
// INTF whose timing engine runs is raised one frame later), the VBIF halt handshake (XIN_HALT_CTRL1 acknowledges what CTRL0 asks), and a
// CTL software reset that completes at once. Shared by the scanout, device and registration tests.
#pragma once
#include <stdint.h>
#include <functional>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayCtl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpuRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayVbif.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeQcomDisplayDpuModel {
 public:
  static constexpr uint64_t kMdpBytes = 0x200000, kVbifBytes = 0x1000;
  static constexpr uint64_t kFrameUs = 16'000;   // the model's frame time: a flush is latched this long after it is written

  FakeQcomDisplayDpuModel(const hardware::qcom_display::Catalog& catalog, FakeDriverTime& time, EventLog* log = nullptr)
      : catalog(catalog), time(time), mdp("mdp", kMdpBytes, log), vbif("vbif", kVbifBytes, log) {
    using namespace hardware::qcom_display;
    DpuInterrupts layout_source(mdp, catalog);
    for (uint32_t r = 0; r < kIrqRegisterCount; ++r) {
      if (!((layout_source.present_mask() >> r) & 1)) continue;
      IrqRegisterSet set;
      if (!irq_register_set(layout_source.layout(), r, &set)) continue;
      mdp.define(set.status).read_only();
      mdp.define(set.clear).write_one_to_clear().clears(set.status);
    }
    layout_ = layout_source.layout();
    for (const CtlConfig& ctl : catalog.ctl) {
      const uint64_t flush = ctl.base + ctl_reg::kFlush;
      mdp.define(flush).on_write([this, flush](uint64_t value) {
        ++flushes;
        if (value == 0 || !latch_flushes) return;
        this->time.at(kFrameUs, [this, flush] {
          mdp.poke(flush, 0);
          if (vsync_stopped) return;
          for (const IntfConfig& intf : this->catalog.intf)
            if ((mdp.peek(intf.base + dpu_reg::intf::kIntfTimingEngineEn) & 1) != 0) raise(intf.irq_vsync);
        });
      });
    }
    // The VBIF acknowledges a halt request at once.
    vbif.define(vbif_reg::kXinHaltCtrl1).on_read([this](uint64_t) { return vbif.peek(vbif_reg::kXinHaltCtrl0); });
  }

  // The hardware raises interrupt `irq`: its STATUS bit.
  void raise(hardware::qcom_display::IrqIndex irq) {
    using namespace hardware::qcom_display;
    if (irq == 0) return;
    IrqRegisterSet set;
    if (!irq_register_set(layout_, irq_register(irq), &set)) return;
    mdp.poke_bits(set.status, 1u << irq_bit(irq));
    if (on_raise) on_raise();
  }
  // Whether any interrupt STATUS bit is set (the MDSS wrapper's MDP child bit).
  bool any_pending() const {
    using namespace hardware::qcom_display;
    for (uint32_t r = 0; r < kIrqRegisterCount; ++r) {
      IrqRegisterSet set;
      if (irq_register_set(layout_, r, &set) && mdp.peek(set.status) != 0) return true;
    }
    return false;
  }
  bool timing_engine_on(uint8_t intf) const {
    const hardware::qcom_display::IntfConfig* config = catalog.find_intf(intf);
    return config && (mdp.peek(config->base + hardware::qcom_display::dpu_reg::intf::kIntfTimingEngineEn) & 1) != 0;
  }

  const hardware::qcom_display::Catalog& catalog;
  FakeDriverTime& time;
  RegisterModel mdp, vbif;
  bool latch_flushes = true;   // false: CTL_FLUSH stays pending and no vsync comes
  bool vsync_stopped = false;  // true: the flush is latched but no vsync interrupt is raised
  uint32_t flushes = 0;
  std::function<void()> on_raise;   // the interrupt line, for boards that deliver interrupts

 private:
  hardware::qcom_display::IrqLayout layout_{};
};

}  // namespace drivertest
