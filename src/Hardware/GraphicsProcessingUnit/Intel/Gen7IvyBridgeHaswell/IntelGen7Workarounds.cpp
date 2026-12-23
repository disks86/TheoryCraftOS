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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Workarounds.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Registers.hpp"

namespace hardware::intel_gen7 {

using intel_mem::MemStatus;

namespace {

constexpr uint32_t bit(uint32_t n) { return 1u << n; }

// The lists are short and fixed; a full list is a programming error the tests would see, so the builders add without checking each
// result and mark the list unusable instead (a list that overflowed is returned empty and apply() of it does nothing visible: the tests
// check the exact contents of every list, so an overflow cannot go unnoticed).
class Builder {
 public:
  void add(const RegisterOp& op) {
    if (!list_.add(op)) [[unlikely]] overflow_ = true;
  }
  RegisterOpList take() { return overflow_ ? RegisterOpList{} : list_; }

 private:
  RegisterOpList list_;
  bool overflow_ = false;
};

constexpr uint32_t kRender = kRenderBase;

}  // namespace

RegisterOpList clock_gating_ops(const Gen7Variant& v) {
  Builder b;
  if (v.ivb()) {
    b.add(write_op(reg::kIvbChicken3, bit(5) | bit(2)));
    b.add(masked_enable(reg::kGen7RowChicken2, bit(0)));
    if (v.tier >= 2) b.add(masked_enable(reg::kGen7RowChicken2Gt2, bit(0)));
    b.add(write_op(reg::kGen6Ucgctl2, bit(13)));
    b.add(set_op(reg::kGen7SqChickenMbcunitConfig, bit(11)));
    b.add(field_op(reg::kGen6MbcunitSnpcr, 3u << 21, 1u << 21));   // 22:21 = 1, medium
  } else if (v.byt()) {
    b.add(write_op(reg::kIvbChicken3, bit(5) | bit(2)));
    b.add(masked_enable(reg::kGen7RowChicken2, bit(0)));
    b.add(set_op(reg::kGen7SqChickenMbcunitConfig, bit(11)));
    b.add(write_op(reg::kGen6Ucgctl2, bit(13)));
    b.add(set_op(reg::kGen7Ucgctl4, bit(25)));
    b.add(write_op(reg::kVlvGunitClockGate, bit(8)));
  } else {
    b.add(set_op(reg::kGen7SqChickenMbcunitConfig, bit(11)));
    b.add(set_op(reg::kGamEcochk, bit(6)));
  }
  return b.take();
}

RegisterOpList gt_setup_ops(const Gen7Variant& v, const GtSetupOptions& options) {
  Builder b;
  if (v.hsw()) {
    if (v.edram) b.add(set_op(reg::kHswIdicr, 0xfu << 16));
    b.add(write_op(reg::kHswMiPredicateResult2, v.chip == Chip::HswGt3 ? 1u : 0u));
  }
  // Section 16, "GT" rows, in the table's order.
  if (v.ivb()) {
    b.add(masked_disable(reg::kGen7CommonSliceChicken1, bit(10)));
    b.add(write_op(reg::kGen7L3cntlreg1, 0x3c47ff8c));
    b.add(write_op(reg::kGen7L3ChickenModeRegister, 0x20000000));
  }
  if (v.ivb() || v.byt()) b.add(clear_op(reg::kGen7L3sqcreg4, bit(27)));
  if (v.byt()) b.add(write_op(reg::kGen7L3sqcreg1, 0x00d30000));
  if (v.hsw()) {
    b.add(write_op(reg::kHswScratch1, bit(27)));
    b.add(masked_enable(reg::kHswRowChicken3, bit(6)));
    b.add(clear_op(reg::kGen7FfThreadMode, bit(15)));
  }
  if (options.bit6_swizzle) {
    b.add(set_op(reg::kDispArbCtl, bit(13)));
    b.add(set_op(reg::kTilectl, bit(0)));
    b.add(masked_enable(reg::kArbMode, bit(5)));
  }
  return b.take();
}

RegisterOpList engine_workaround_ops(const Gen7Variant& v) {
  Builder b;
  if (v.hsw()) {
    b.add(masked_enable(reg::kHswHalfSliceChicken3, bit(9)));
    b.add(masked_disable(reg::kCacheMode0Gen7, bit(2)));
  }
  if (v.ivb() || v.byt()) {
    b.add(masked_enable(reg::k3dChicken3, bit(10)));
    b.add(clear_op(reg::kGen7FfThreadMode, 0x0077070));
  }
  if (v.byt()) b.add(masked_enable(reg::kGen7HalfSliceChicken1, (8u << 12) | bit(3)));
  if (v.ivb() && v.tier == 1) b.add(masked_enable(reg::kGen7HalfSliceChicken1, bit(3)));
  b.add(masked_enable(kRender + reg::kRingModeGen7, bit(13) | bit(11)));
  b.add(masked_field(reg::kGen7GtMode, bit(9) | bit(7), bit(9)));
  b.add(masked_enable(kRender + reg::kRingMiMode, bit(14)));
  return b.take();
}

RegisterOpList context_workaround_ops(const Gen7Variant&) {
  // The three rows apply to every Gen7 chip.
  Builder b;
  b.add(masked_enable(reg::kInstpm, bit(7)));
  b.add(masked_disable(reg::kCacheMode0Gen7, bit(0)));
  b.add(masked_enable(reg::kCacheMode1, bit(6)));
  return b.take();
}

MemStatus apply(IIntelGen7Mmio& mmio, ArrayView<const RegisterOp> ops) {
  for (const RegisterOp& op : ops) {
    uint32_t value = op.value;
    switch (op.kind) {
      case OpKind::Write: break;
      case OpKind::Masked: value = op.masked_dword(); break;
      case OpKind::Modify: {
        uint32_t old = 0;
        if (!mmio.read32(op.offset, &old)) [[unlikely]] return MemStatus::NoWake;
        if (old == 0xffffffffu) [[unlikely]] return MemStatus::Dead;
        value = (old & ~op.clear) | op.value;
        break;
      }
    }
    if (!mmio.write32(op.offset, value)) [[unlikely]] return MemStatus::NoWake;
  }
  return MemStatus::Ok;
}

MemStatus verify(IIntelGen7Mmio& mmio, ArrayView<const RegisterOp> ops, uint32_t* mismatches, uint32_t* first_mismatch) {
  uint32_t bad = 0;
  uint32_t first = 0;
  for (const RegisterOp& op : ops) {
    uint32_t now = 0;
    if (!mmio.read32(op.offset, &now)) [[unlikely]] return MemStatus::NoWake;
    if (now == 0xffffffffu) [[unlikely]] return MemStatus::Dead;
    bool good = true;
    switch (op.kind) {
      case OpKind::Write: good = now == op.value; break;
      case OpKind::Modify: good = (now & (op.clear | op.value)) == op.value; break;
      case OpKind::Masked: good = (now & op.clear & 0xffffu) == (op.value & op.clear); break;
    }
    if (!good) {
      if (bad == 0) first = op.offset;
      ++bad;
    }
  }
  *mismatches = bad;
  if (first_mismatch != nullptr) *first_mismatch = first;
  return MemStatus::Ok;
}

MemStatus emit_context_workarounds(intel_mem::IntelMemCommandWriter& writer, const Gen7Variant& variant) {
  const RegisterOpList ops = context_workaround_ops(variant);
  intel_mem::RegisterWrite writes[RegisterOpList::kCapacity];
  uint32_t n = 0;
  for (const RegisterOp& op : ops.view()) {
    if (op.kind != OpKind::Masked) [[unlikely]] return MemStatus::Invalid;   // a context row must be a masked register
    writes[n++] = {op.offset, op.masked_dword()};
  }
  const intel_mem::IntelMemCommands commands(uint16_t{700});
  return commands.load_register_imm(writer, ArrayView<const intel_mem::RegisterWrite>(writes, n));
}

MemStatus check_sskpd(IIntelGen7Mmio& mmio, const Gen7Variant& variant, bool* trusted, uint32_t* wm0) {
  if (!variant.ivb()) [[unlikely]] return MemStatus::Unsupported;
  uint32_t value = 0;
  if (!mmio.read32(reg::kMchSskpd, &value)) [[unlikely]] return MemStatus::NoWake;
  if (value == 0xffffffffu) [[unlikely]] return MemStatus::Dead;
  const uint32_t field = value & 0x3f;
  *trusted = field == kSskpdExpectedWm0;
  if (wm0 != nullptr) *wm0 = field;
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen7
