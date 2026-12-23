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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Interrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Registers.hpp"

namespace hardware::intel_xe2 {

namespace {

constexpr uint32_t gt_intr_dw(uint32_t n) { return reg::kGtIntrDw + n * reg::kGtIntrDwStride; }
constexpr uint32_t identity_reg(uint32_t n) { return reg::kIntrIdentityReg + n * reg::kIntrIdentityRegStride; }
constexpr uint32_t selector_reg(uint32_t n) { return reg::kIirRegSelector + n * reg::kIirRegSelectorStride; }
constexpr uint32_t pair(uint32_t even, uint32_t odd) { return ~((even << 16) | odd); }

constexpr EngineId kEngineByClass[6][9] = {
    // render
    {EngineId::Rcs0, EngineId::Count, EngineId::Count, EngineId::Count, EngineId::Count, EngineId::Count, EngineId::Count,
     EngineId::Count, EngineId::Count},
    // video decode
    {EngineId::Vcs0, EngineId::Vcs1, EngineId::Vcs2, EngineId::Vcs3, EngineId::Vcs4, EngineId::Vcs5, EngineId::Vcs6, EngineId::Vcs7,
     EngineId::Count},
    // video enhancement
    {EngineId::Vecs0, EngineId::Vecs1, EngineId::Vecs2, EngineId::Vecs3, EngineId::Count, EngineId::Count, EngineId::Count,
     EngineId::Count, EngineId::Count},
    // copy
    {EngineId::Bcs0, EngineId::Bcs1, EngineId::Bcs2, EngineId::Bcs3, EngineId::Bcs4, EngineId::Bcs5, EngineId::Bcs6, EngineId::Bcs7,
     EngineId::Bcs8},
    // other: only instance 6 is an engine
    {EngineId::Count, EngineId::Count, EngineId::Count, EngineId::Count, EngineId::Count, EngineId::Count, EngineId::Gsccs0,
     EngineId::Count, EngineId::Count},
    // compute
    {EngineId::Ccs0, EngineId::Ccs1, EngineId::Ccs2, EngineId::Ccs3, EngineId::Count, EngineId::Count, EngineId::Count,
     EngineId::Count, EngineId::Count},
};

constexpr uint32_t kOtherMediaGucInstance = 16;

}  // namespace

Xe2IrqEnables irq_enables(uint16_t graphics_version, bool msix) {
  Xe2IrqEnables e;
  e.common = kIrqUser | kIrqFlushComplete;
  e.render_compute = e.common | ((graphics_version == 3511 && !msix) ? kIrqComputeWalker : 0u);
  return e;
}

bool engine_of_identity(uint32_t engine_class, uint32_t instance, EngineId* out) {
  if (engine_class >= 6 || instance >= 9) return false;
  const EngineId id = kEngineByClass[engine_class][instance];
  if (id == EngineId::Count) return false;
  *out = id;
  return true;
}

Xe2IrqBit engine_irq_bit(EngineId id) {
  const Xe2Engine& e = engine(id);
  switch (e.engine_class) {
    case EngineClass::Render: return {0, 0};
    case EngineClass::Compute: return {0, static_cast<uint8_t>(4 + e.instance)};
    case EngineClass::Copy: return {0, static_cast<uint8_t>(e.instance == 8 ? 23 : 15 - e.instance)};
    case EngineClass::Video: return {1, e.instance};
    case EngineClass::VideoEnhance: return {1, static_cast<uint8_t>(31 - e.instance)};
    case EngineClass::Other: return {0, 31};
  }
  return {};
}

IntelXe2Interrupts::IntelXe2Interrupts(IntelXe2Mmio& mmio, driver::ITimeSource& time, uint16_t graphics_version, EngineMask engines,
                                       bool pxp, bool msix)
    : mmio_(mmio),
      time_(time),
      engines_(engines),
      pxp_(pxp),
      enables_(irq_enables(graphics_version, msix)) {}

void IntelXe2Interrupts::reset_unit(uint32_t base) {
  mmio_.write32(base + kIrqUnitMask, 0xFFFFFFFFu);
  (void)mmio_.read32(base + kIrqUnitMask);
  mmio_.write32(base + kIrqUnitEnable, 0);
  for (int i = 0; i < 2; ++i) {   // twice: the identity register can hold a second event behind the first
    mmio_.write32(base + kIrqUnitIdentity, 0xFFFFFFFFu);
    (void)mmio_.read32(base + kIrqUnitIdentity);
  }
}

void IntelXe2Interrupts::reset() {
  // Step 1: the master off, then every enable off and every mask set.
  mmio_.write32(reg::kDg1MstrTileIntr, 0);
  const uint32_t pending = mmio_.read32(reg::kDg1MstrTileIntr);
  if (pending != 0) mmio_.write32(reg::kDg1MstrTileIntr, pending);
  mmio_.write32(reg::kRenderCopyIntrEnable, 0);
  mmio_.write32(reg::kVcsVecsIntrEnable, 0);
  mmio_.write32(reg::kCcsRsvdIntrEnable, 0);
  mmio_.write32(reg::kGpmWgboxperfIntrEnable, 0);
  mmio_.write32(reg::kGucSgIntrEnable, 0);
  mmio_.write32(reg::kRcs0RsvdIntrMask, 0xFFFFFFFFu);
  mmio_.write32(reg::kBcsRsvdIntrMask, 0xFFFFFFFFu);
  mmio_.write32(reg::kVcs0Vcs1IntrMask, 0xFFFFFFFFu);
  mmio_.write32(reg::kVcs2Vcs3IntrMask, 0xFFFFFFFFu);
  mmio_.write32(reg::kVecs0Vecs1IntrMask, 0xFFFFFFFFu);
  if (has_pair(EngineId::Vcs4, EngineId::Vcs5)) mmio_.write32(reg::kVcs4Vcs5IntrMask, 0xFFFFFFFFu);
  if (has_pair(EngineId::Vcs6, EngineId::Vcs7)) mmio_.write32(reg::kVcs6Vcs7IntrMask, 0xFFFFFFFFu);
  if (has_pair(EngineId::Vecs2, EngineId::Vecs3)) mmio_.write32(reg::kVecs2Vecs3IntrMask, 0xFFFFFFFFu);
  if (has_pair(EngineId::Ccs0, EngineId::Ccs1)) mmio_.write32(reg::kCcs0Ccs1IntrMask, 0xFFFFFFFFu);
  if (has_pair(EngineId::Ccs2, EngineId::Ccs3)) mmio_.write32(reg::kCcs2Ccs3IntrMask, 0xFFFFFFFFu);
  if (has_pair(EngineId::Bcs1, EngineId::Bcs2)) mmio_.write32(reg::kXehpcBcs1Bcs2IntrMask, 0xFFFFFFFFu);
  if (has_pair(EngineId::Bcs3, EngineId::Bcs4)) mmio_.write32(reg::kXehpcBcs3Bcs4IntrMask, 0xFFFFFFFFu);
  if (has_pair(EngineId::Bcs5, EngineId::Bcs6)) mmio_.write32(reg::kXehpcBcs5Bcs6IntrMask, 0xFFFFFFFFu);
  if (has_pair(EngineId::Bcs7, EngineId::Bcs8)) mmio_.write32(reg::kXehpcBcs7Bcs8IntrMask, 0xFFFFFFFFu);
  mmio_.write32(reg::kGpmWgboxperfIntrMask, 0xFFFFFFFFu);
  mmio_.write32(reg::kGucSgIntrMask, 0xFFFFFFFFu);
  if (has(EngineId::Gsccs0)) {
    mmio_.write32(reg::kGunitGscIntrEnable, 0);
    mmio_.write32(reg::kGunitGscIntrMask, 0xFFFFFFFFu);
    mmio_.write32(reg::kHeci2RsvdIntrMask, 0xFFFFFFFFu);
    mmio_.write32(reg::kCryptoRsvdIntrEnable, 0);
    mmio_.write32(reg::kCryptoRsvdIntrMask, 0xFFFFFFFFu);
  }
  // Step 2: the PCU and G-unit miscellaneous blocks.
  reset_unit(static_cast<uint32_t>(reg::kPcuIrqOffset));
  reset_unit(static_cast<uint32_t>(reg::kGuMiscIrqOffset));
  // Step 3: acknowledge anything pending.
  mmio_.write32(reg::kGfxMstrIrq, 0xFFFFFFFFu);
}

void IntelXe2Interrupts::post_install() {
  const uint32_t base = static_cast<uint32_t>(reg::kGuMiscIrqOffset);
  mmio_.write32(base + kIrqUnitMask, ~reg::kGuMiscGse);
  mmio_.write32(base + kIrqUnitEnable, reg::kGuMiscGse);
  mmio_.write32(reg::kDg1MstrTileIntr, reg::kDg1MstrIrq);
}

void IntelXe2Interrupts::enable_engines(Gt gt) {
  const uint32_t e = enables_.common, rc = enables_.render_compute;
  if (gt == Gt::Primary) {
    mmio_.write32(reg::kRenderCopyIntrEnable, (rc << 16) | e);
    const bool compute = has(EngineId::Ccs0) || has(EngineId::Ccs1) || has(EngineId::Ccs2) || has(EngineId::Ccs3);
    if (compute) mmio_.write32(reg::kCcsRsvdIntrEnable, rc << 16);
    mmio_.write32(reg::kRcs0RsvdIntrMask, ~(rc << 16));
    mmio_.write32(reg::kBcsRsvdIntrMask, ~(e << 16));
    if (has_pair(EngineId::Bcs1, EngineId::Bcs2)) mmio_.write32(reg::kXehpcBcs1Bcs2IntrMask, pair(e, e));
    if (has_pair(EngineId::Bcs3, EngineId::Bcs4)) mmio_.write32(reg::kXehpcBcs3Bcs4IntrMask, pair(e, e));
    if (has_pair(EngineId::Bcs5, EngineId::Bcs6)) mmio_.write32(reg::kXehpcBcs5Bcs6IntrMask, pair(e, e));
    if (has_pair(EngineId::Bcs7, EngineId::Bcs8)) mmio_.write32(reg::kXehpcBcs7Bcs8IntrMask, pair(e, e));
    if (has_pair(EngineId::Ccs0, EngineId::Ccs1)) mmio_.write32(reg::kCcs0Ccs1IntrMask, pair(rc, rc));
    if (has_pair(EngineId::Ccs2, EngineId::Ccs3)) mmio_.write32(reg::kCcs2Ccs3IntrMask, pair(rc, rc));
    return;
  }
  mmio_.write32(reg::kVcsVecsIntrEnable, (e << 16) | e);
  if (has_pair(EngineId::Vcs0, EngineId::Vcs1)) mmio_.write32(reg::kVcs0Vcs1IntrMask, pair(e, e));
  if (has_pair(EngineId::Vcs2, EngineId::Vcs3)) mmio_.write32(reg::kVcs2Vcs3IntrMask, pair(e, e));
  if (has_pair(EngineId::Vcs4, EngineId::Vcs5)) mmio_.write32(reg::kVcs4Vcs5IntrMask, pair(e, e));
  if (has_pair(EngineId::Vcs6, EngineId::Vcs7)) mmio_.write32(reg::kVcs6Vcs7IntrMask, pair(e, e));
  if (has_pair(EngineId::Vecs0, EngineId::Vecs1)) mmio_.write32(reg::kVecs0Vecs1IntrMask, pair(e, e));
  if (has_pair(EngineId::Vecs2, EngineId::Vecs3)) mmio_.write32(reg::kVecs2Vecs3IntrMask, pair(e, e));
  if (has(EngineId::Gsccs0)) {
    const uint32_t g = e | kIrqGscErComplete, h = kIrqHeci1;
    mmio_.write32(reg::kGunitGscIntrEnable, g | h);
    mmio_.write32(reg::kGunitGscIntrMask, ~g);
    mmio_.write32(reg::kHeci2RsvdIntrMask, ~(h << 16));
  }
  if (pxp_) {
    mmio_.write32(reg::kCryptoRsvdIntrEnable, uint32_t{kIrqKcr} << 16);
    mmio_.write32(reg::kCryptoRsvdIntrMask, ~(uint32_t{kIrqKcr} << 16));
  }
}

void IntelXe2Interrupts::enable_guc(Gt gt) {
  mmio_.write32(reg::kGucSgIntrEnable, uint32_t{kIrqGucToHost} << 16);
  const uint32_t own = gt == Gt::Primary ? uint32_t{kIrqGucToHost} << 16 : uint32_t{kIrqGucToHost};
  const uint32_t mask = mmio_.read32(reg::kGucSgIntrMask);
  mmio_.write32(reg::kGucSgIntrMask, mask & ~own);
}

void IntelXe2Interrupts::dispatch(uint32_t word, uint32_t identity, IXe2InterruptSink& sink) {
  const uint32_t engine_class = (identity >> 16) & 0x7u, instance = (identity >> 20) & 0x3Fu;
  const uint16_t bits = static_cast<uint16_t>(identity & 0xFFFFu);
  if (engine_class == static_cast<uint32_t>(EngineClass::Other)) {
    switch (instance) {
      case reg::kOtherGucInstance: sink.guc_interrupt(Gt::Primary, bits); return;
      case kOtherMediaGucInstance: sink.guc_interrupt(Gt::Media, bits); return;
      case reg::kOtherGscHeci2Instance: sink.other_interrupt(Xe2IrqOther::GscProxy, bits); return;
      case reg::kOtherKcrInstance: sink.other_interrupt(Xe2IrqOther::Kcr, bits); return;
      default: break;
    }
  }
  EngineId id;
  if (engine_of_identity(engine_class, instance, &id) && has(id)) {
    sink.engine_interrupt(id, bits);
    return;
  }
  __atomic_fetch_add(&unknown_identities_, 1u, __ATOMIC_RELAXED);
  sink.unknown_identity(word, identity);
}

void IntelXe2Interrupts::handle_word(uint32_t word, IXe2InterruptSink& sink) {
  const uint32_t pending = mmio_.read32(gt_intr_dw(word));
  if (pending == 0xFFFFFFFFu) [[unlikely]] {
    __atomic_fetch_add(&dead_reads_, 1u, __ATOMIC_RELAXED);
    return;
  }
  uint32_t identities[32];
  uint32_t found = 0;
  for (uint32_t bits = pending; bits != 0; bits &= bits - 1) {
    const uint32_t bit = static_cast<uint32_t>(__builtin_ctz(bits));
    mmio_.write32(selector_reg(word), 1u << bit);
    const uint64_t start = time_.now_us();
    uint32_t identity = 0;
    for (uint32_t reads = 0; reads < kIdentityMaxReads; ++reads) {
      identity = mmio_.read32(identity_reg(word));
      if ((identity & reg::kIntrDataValid) != 0 || time_.now_us() - start > kIdentityTimeoutUs) break;
    }
    if ((identity & reg::kIntrDataValid) == 0) [[unlikely]] {
      __atomic_fetch_add(&identity_timeouts_, 1u, __ATOMIC_RELAXED);
      continue;
    }
    mmio_.write32(identity_reg(word), identity);   // acknowledge
    identities[found++] = identity;
  }
  mmio_.write32(gt_intr_dw(word), pending);
  for (uint32_t i = 0; i < found; ++i) dispatch(word, identities[i], sink);
}

bool IntelXe2Interrupts::handle(IXe2InterruptSink& sink) {
  if (__atomic_exchange_n(&busy_, true, __ATOMIC_ACQUIRE)) return false;
  const bool handled = handle_locked(sink);
  __atomic_store_n(&busy_, false, __ATOMIC_RELEASE);
  return handled;
}

bool IntelXe2Interrupts::handle_locked(IXe2InterruptSink& sink) {
  // Step 1.
  mmio_.write32(reg::kDg1MstrTileIntr, 0);
  const uint32_t tiles = mmio_.read32(reg::kDg1MstrTileIntr);
  if (tiles == 0) {
    mmio_.write32(reg::kDg1MstrTileIntr, reg::kDg1MstrIrq);
    return false;
  }
  if (tiles == 0xFFFFFFFFu) [[unlikely]] {   // the device is gone: leave the master off
    __atomic_fetch_add(&dead_reads_, 1u, __ATOMIC_RELAXED);
    return false;
  }
  mmio_.write32(reg::kDg1MstrTileIntr, tiles);
  // Step 2: these platforms have one tile.
  if ((tiles & 1u) != 0) {
    const uint32_t master = mmio_.read32(reg::kGfxMstrIrq);
    if (master == 0xFFFFFFFFu) [[unlikely]] {
      __atomic_fetch_add(&dead_reads_, 1u, __ATOMIC_RELAXED);
    } else {
      mmio_.write32(reg::kGfxMstrIrq, master);
      // Steps 3 and 4.
      if (master & 1u) handle_word(0, sink);
      if (master & 2u) handle_word(1, sink);
      // Step 5.
      if (master & kErrorIrqMask) sink.hardware_error((master & kErrorIrqMask) >> kErrorIrqShift);
      if (master & kCscHeciIrq) sink.tile0_interrupt(Xe2Tile0Source::CscHeci);
      if (master & reg::kDisplayIrq) sink.tile0_interrupt(Xe2Tile0Source::Display);
      if (master & reg::kI2cIrq) sink.tile0_interrupt(Xe2Tile0Source::I2c);
      if (master & reg::kSysctrlIrq) sink.tile0_interrupt(Xe2Tile0Source::SystemController);
      if (master & reg::kSocH2dmemintIrq) sink.tile0_interrupt(Xe2Tile0Source::Mert);
      if (master & reg::kGuMiscIrq) {
        const uint32_t identity_offset = static_cast<uint32_t>(reg::kGuMiscIrqOffset) + kIrqUnitIdentity;
        const uint32_t identity = mmio_.read32(identity_offset);
        if (identity != 0) {
          mmio_.write32(identity_offset, identity);
          sink.gunit_misc_interrupt(identity);
        }
      }
    }
  }
  // Step 6.
  mmio_.write32(reg::kDg1MstrTileIntr, reg::kDg1MstrIrq);
  return true;
}

}  // namespace hardware::intel_xe2
