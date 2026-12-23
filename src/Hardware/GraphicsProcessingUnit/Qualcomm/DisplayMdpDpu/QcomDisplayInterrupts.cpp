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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIo.hpp"

namespace hardware::qcom_display {

bool irq_register_set(IrqLayout layout, uint32_t r, IrqRegisterSet* out) {
  switch (r) {
    case 0: *out = {0x010, 0x014, 0x018}; return true;   // SSPP_TOP0_INTR
    case 1: *out = {0x008, 0x00c, 0x02c}; return true;   // SSPP_TOP0_INTR2
    case 2: *out = {0x01c, 0x020, 0x024}; return true;   // SSPP_TOP0_HIST_INTR
    default: break;
  }
  if (r >= 3 && r <= 11) {   // INTF0..8
    const uint32_t n = r - 3;
    uint32_t base;
    if (layout == IrqLayout::Legacy) {
      if (n > 5) return false;   // the legacy set has INTF0..5
      base = 0x6a000 + 0x800 * n;
    } else {
      base = (layout == IrqLayout::V7 ? 0x34000u : 0x18d000u) + 0x1000 * n;
    }
    *out = {base + 0x1c0, base + 0x1c4, base + 0x1c8};
    return true;
  }
  if (r == 12 || r == 13) {   // INTF1_TEAR, INTF2_TEAR
    const uint32_t n = r - 11;
    const uint32_t base = layout == IrqLayout::Legacy ? 0x6d700 + 0x100 * n : (layout == IrqLayout::V7 ? 0x34800u : 0x18d800u) + 0x1000 * n;
    *out = {base, base + 4, base + 8};
    return true;
  }
  if ((r == 14 || r == 15) && layout == IrqLayout::Legacy) {   // AD4_0, AD4_1
    const uint32_t base = 0x7c000 + 0x1000 * (r - 14);
    *out = {base + 0x41c, base + 0x420, base + 0x424};
    return true;
  }
  return false;
}

DpuInterrupts::DpuInterrupts(driver::IRegisterSpace& mdp, const Catalog& catalog) : mdp_(mdp), layout_(irq_layout_for(catalog.major)) {
  uint32_t wanted = (1u << 0) | (1u << 1) | (1u << 2);
  for (const IntfConfig& intf : catalog.intf) {
    wanted |= 1u << (3 + intf.id);
    if (intf.irq_tear_rdptr != 0) wanted |= 1u << irq_register(intf.irq_tear_rdptr);
  }
  // Every interrupt the catalog names must lie in a present register (PINGPONG, CTL and WB interrupts are in TOP / TOP2).
  for (uint32_t r = 0; r < kIrqRegisterCount; ++r) {
    if ((wanted >> r & 1) && irq_register_set(layout_, r, &sets_[r])) present_ |= 1u << r;
  }
}

void DpuInterrupts::reset() {
  for (uint32_t r = 0; r < kIrqRegisterCount; ++r) {
    if (!(present_ >> r & 1)) continue;
    mdp_.write32(sets_[r].clear, 0xffffffffu);
    mdp_.write32(sets_[r].enable, 0);
  }
  io_store_barrier();
}

IrqStatus DpuInterrupts::locate(IrqIndex irq, IrqRegisterSet* set, uint32_t* bit) const {
  if (irq == 0 || irq > 32 * kIrqRegisterCount) [[unlikely]] return IrqStatus::BadIndex;
  const uint32_t r = irq_register(irq);
  if (!(present_ >> r & 1)) [[unlikely]] return IrqStatus::NotPresent;
  *set = sets_[r];
  *bit = 1u << irq_bit(irq);
  return IrqStatus::Ok;
}

IrqStatus DpuInterrupts::enable(IrqIndex irq) {
  IrqRegisterSet set;
  uint32_t bit;
  const IrqStatus status = locate(irq, &set, &bit);
  if (status != IrqStatus::Ok) [[unlikely]] return status;
  mdp_.write32(set.clear, bit);
  io_store_barrier();
  mdp_.set_bits32(set.enable, bit);
  return IrqStatus::Ok;
}

IrqStatus DpuInterrupts::disable(IrqIndex irq) {
  IrqRegisterSet set;
  uint32_t bit;
  const IrqStatus status = locate(irq, &set, &bit);
  if (status != IrqStatus::Ok) [[unlikely]] return status;
  mdp_.clear_bits32(set.enable, bit);
  mdp_.write32(set.clear, bit);
  io_store_barrier();
  return IrqStatus::Ok;
}

bool DpuInterrupts::enabled(IrqIndex irq) {
  IrqRegisterSet set;
  uint32_t bit;
  if (locate(irq, &set, &bit) != IrqStatus::Ok) [[unlikely]] return false;
  return (mdp_.read32(set.enable) & bit) != 0;
}

uint32_t DpuInterrupts::dispatch(IrqHandler handler, void* context) {
  uint32_t pending[kIrqRegisterCount] = {};
  bool any_status = false;
  for (uint32_t r = 0; r < kIrqRegisterCount; ++r) {
    if (!(present_ >> r & 1)) continue;
    const uint32_t status = mdp_.read32(sets_[r].status);
    if (status == 0) continue;   // (most registers are idle on any one interrupt)
    const uint32_t enable = mdp_.read32(sets_[r].enable);
    if (status == 0xffffffffu && enable == 0xffffffffu) [[unlikely]] {
      gone_ = true;
      continue;
    }
    mdp_.write32(sets_[r].clear, status);
    pending[r] = status & enable;
    any_status = true;
  }
  if (!any_status) return 0;
  io_store_barrier();   // the CLEAR writes reach the block before the handlers run and the line is acknowledged
  uint32_t count = 0;
  for (uint32_t r = 0; r < kIrqRegisterCount; ++r) {
    uint32_t bits = pending[r];
    while (bits != 0) {
      const uint32_t b = static_cast<uint32_t>(__builtin_ctz(bits));
      bits &= bits - 1;
      handler(context, irq_index(static_cast<IrqRegister>(r), b));
      ++count;
    }
  }
  return count;
}

}  // namespace hardware::qcom_display
