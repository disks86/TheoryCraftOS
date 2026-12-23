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

// The DPU interrupt block (docs/Hardware/Qualcomm/DisplayMdpDpu.md 14.2 and 7.2 step 7): the EN / STATUS / CLEAR register sets of
// the TOP and of each INTF, numbered `1 + 32 * r + b`, with the three register layouts (legacy DPU < 7, 7xxx for 7..12, 13xx for 13).
//
// Concurrency: dispatch() runs in the interrupt handler and only reads EN and STATUS and writes CLEAR. enable() and disable()
// read-modify-write EN; the caller serializes them against each other (one device lock), as they are rare (mode sets, vblank on/off).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayCatalog.hpp"

namespace hardware::qcom_display {

enum class IrqLayout : uint8_t { Legacy, V7, V13 };
constexpr IrqLayout irq_layout_for(uint8_t dpu_major) { return dpu_major >= 13 ? IrqLayout::V13 : dpu_major >= 7 ? IrqLayout::V7 : IrqLayout::Legacy; }

// One register set, offsets in the `mdp` region.
struct IrqRegisterSet {
  uint32_t enable, status, clear;
};
// The set of register `r` in `layout`; false when the layout has no such register (AD4 on 7xxx and 13xx, INTF6..8 in the legacy set).
[[nodiscard]] bool irq_register_set(IrqLayout layout, uint32_t r, IrqRegisterSet* out);

enum class IrqStatus : uint8_t { Ok, BadIndex, NotPresent };

// Called once per pending, enabled interrupt.
using IrqHandler = void (*)(void* context, IrqIndex irq);

class DpuInterrupts {
 public:
  DpuInterrupts(driver::IRegisterSpace& mdp, const Catalog& catalog);

  // The registers this DPU has: TOP, TOP2 and HIST always, each INTF of the catalog, and the tear registers of INTF1 and INTF2 when
  // the catalog gives them a tear interrupt.
  uint32_t present_mask() const { return present_; }
  IrqLayout layout() const { return layout_; }

  // 7.2 step 7: every present register: CLEAR all ones, EN 0.
  void reset();
  // Enabling: CLEAR the bit first (a stale event must not fire at once), then set it in EN. Disabling: clear it in EN, then CLEAR.
  [[nodiscard]] IrqStatus enable(IrqIndex irq);
  [[nodiscard]] IrqStatus disable(IrqIndex irq);
  bool enabled(IrqIndex irq);
  // The handler: for each present register, read STATUS and EN, write CLEAR with the whole STATUS, then call `handler` for each bit of
  // STATUS & EN in index order; a store barrier follows the CLEAR writes. Returns the number of interrupts dispatched. A register
  // whose STATUS and EN both read all ones is a block without power: it is skipped, and device_gone() reports it.
  uint32_t dispatch(IrqHandler handler, void* context);
  bool device_gone() const { return gone_; }

 private:
  [[nodiscard]] IrqStatus locate(IrqIndex irq, IrqRegisterSet* set, uint32_t* bit) const;

  driver::IRegisterSpace& mdp_;
  IrqLayout layout_;
  uint32_t present_ = 0;
  bool gone_ = false;
  IrqRegisterSet sets_[kIrqRegisterCount] = {};
};

}  // namespace hardware::qcom_display
