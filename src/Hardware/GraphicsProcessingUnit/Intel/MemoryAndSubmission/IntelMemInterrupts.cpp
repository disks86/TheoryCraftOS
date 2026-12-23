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

#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_mem {

namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;

// One 16-bit mask field of the gen 11 table (section 14).
struct MaskField {
  uint32_t reg;
  bool upper;
};

// The engine classes in the order the reports and the loops use.
constexpr EngineClass kEngineClasses[] = {EngineClass::Render, EngineClass::Video, EngineClass::VideoEnhance, EngineClass::Copy,
                                          EngineClass::Compute, EngineClass::Other};

// The mask registers that exist on a generation (section 14), each written all-ones at reset.
constexpr uint32_t kGen11Masks[] = {0x190090, 0x1900a0, 0x1900a8, 0x1900ac, 0x1900d0, 0x1900e8, 0x1900ec, 0x1900f0, 0x1900f4};
constexpr uint32_t kGen12Masks[] = {0x1900b0, 0x1900b4, 0x1900d4, 0x1900e4};
constexpr uint32_t kComputeMasks[] = {0x190100, 0x190104};
constexpr uint32_t kXeHpcCopyMasks[] = {0x190110, 0x190114, 0x190118, 0x19011c};
constexpr uint32_t kGen11Enables[] = {0x190030, 0x190034, 0x190038, 0x19003c, 0x190040, 0x190044};

}  // namespace

uint16_t EngineSet::of(EngineClass engine_class) const {
  switch (engine_class) {
    case EngineClass::Render: return render;
    case EngineClass::Video: return video;
    case EngineClass::VideoEnhance: return video_enhance;
    case EngineClass::Copy: return copy;
    case EngineClass::Compute: return compute;
    case EngineClass::Other: return gsc ? 1 : 0;
  }
  return 0;
}

uint16_t InterruptReport::events_of(EngineClass engine_class, uint32_t instance) const {
  uint16_t events = 0;
  for (uint32_t i = 0; i < engine_count && i < kMaxEngines; ++i) {
    const EngineEvent& e = engines[i];
    if (e.engine_class == engine_class && e.instance == instance) events |= e.events;
  }
  return events;
}

IntelMemInterrupts::IntelMemInterrupts(IntelMemUncore& uncore, const InterruptConfig& config) : uncore_(uncore), config_(config) {
  const uint32_t v = uncore.device().graphics_version;
  scheme_ = v >= 1100 ? Scheme::Gen11 : v >= 800 ? Scheme::Gen8 : v >= 600 ? Scheme::SandyBridge : v >= 500 ? Scheme::Ironlake : Scheme::I9xx;
}

IntelMemUncore& IntelMemInterrupts::uncore_for(EngineClass engine_class) {
  const bool media = engine_class == EngineClass::Video || engine_class == EngineClass::VideoEnhance || engine_class == EngineClass::Other;
  return media && config_.media_uncore && has_media_gt(uncore_.device()) ? *config_.media_uncore : uncore_;
}

uint32_t IntelMemInterrupts::ring_imr_value(bool execlists, bool waiting) {
  uint32_t unmasked = waiting ? kEventUser : 0u;
  unmasked |= execlists ? (kEventContextSwitch | kEventError) : 0u;
  return ~unmasked;
}

uint16_t IntelMemInterrupts::gen11_enable_field() const {
  return config_.execlists ? static_cast<uint16_t>(kEventUser | kEventError | kEventContextSwitch | kEventSemaphoreWait) : kEventUser;
}

bool IntelMemInterrupts::gen11_mask_field(EngineClass engine_class, uint32_t instance, uint32_t* reg, bool* upper) const {
  const IntelMemDevice& d = uncore_.device();
  const bool gen12 = d.graphics_version >= 1200;
  MaskField f{0, true};
  switch (engine_class) {
    case EngineClass::Render:
      if (instance != 0) return false;
      f = {0x190090, true};
      break;
    case EngineClass::Copy:
      if (instance == 0) {
        f = {0x1900a0, true};
      } else if (instance <= 8 && d.platform == Platform::PonteVecchio) {
        // copy 1, 3, 5, 7 in the upper halves, copy 2, 4, 6, 8 in the lower halves of 0x190110 to 0x19011c
        f = {0x190110 + 4 * ((instance - 1) / 2), (instance & 1u) != 0};
      } else {
        return false;
      }
      break;
    case EngineClass::Video: {
      if (instance >= 8 || (instance >= 4 && !gen12)) return false;
      static constexpr uint32_t kRegs[] = {0x1900a8, 0x1900ac, 0x1900b0, 0x1900b4};
      f = {kRegs[instance / 2], (instance & 1u) == 0};
      break;
    }
    case EngineClass::VideoEnhance:
      if (instance >= 4 || (instance >= 2 && !gen12)) return false;
      f = {instance < 2 ? 0x1900d0u : 0x1900d4u, (instance & 1u) == 0};
      break;
    case EngineClass::Compute:
      if (instance >= 4) return false;
      f = {instance < 2 ? 0x190100u : 0x190104u, (instance & 1u) == 0};
      break;
    case EngineClass::Other:
      if (instance != 0) return false;
      f = {kGunitMask, true};   // the GSC engine
      break;
  }
  *reg = f.reg;
  *upper = f.upper;
  return true;
}

// ---------------------------------------------------------------- the enabled bits per scheme

uint32_t IntelMemInterrupts::i9xx_engine_bits() const {
  uint32_t bits = config_.engines.has(EngineClass::Render, 0) ? kI9xxRenderUser : 0u;
  if (uncore_.device().platform == Platform::G4x && config_.engines.has(EngineClass::Video, 0)) bits |= kG4xVideoUser;
  return bits;
}

uint32_t IntelMemInterrupts::gt_engine_bits() const {
  const EngineSet& e = config_.engines;
  if (scheme_ == Scheme::Ironlake) {
    return (e.has(EngineClass::Render, 0) ? kIlkRenderUser : 0u) | (e.has(EngineClass::Video, 0) ? kIlkVideoUser : 0u);
  }
  uint32_t bits = e.has(EngineClass::Render, 0) ? (kSnbRenderUser | kSnbRenderError) : 0u;
  bits |= e.has(EngineClass::Video, 0) ? kSnbVideoUser : 0u;
  bits |= e.has(EngineClass::Copy, 0) ? kSnbBlitterUser : 0u;
  return bits;
}

uint16_t IntelMemInterrupts::pm_register_bits() const {
  uint16_t bits = static_cast<uint16_t>(config_.pm_events & kPmRpsEvents);
  if (uncore_.device().platform == Platform::Haswell && config_.engines.has(EngineClass::VideoEnhance, 0)) bits |= kHswVideoEnhanceUser;
  return bits;
}

uint32_t IntelMemInterrupts::gen8_bank_bits(uint32_t bank) const {
  const EngineSet& e = config_.engines;
  const uint32_t field = gen11_enable_field();   // the same rule: user always, error/context switch/semaphore in execlist mode
  switch (bank) {
    case 0: return (e.has(EngineClass::Render, 0) ? field : 0u) | (e.has(EngineClass::Copy, 0) ? field << 16 : 0u);
    case 1: return (e.has(EngineClass::Video, 0) ? field : 0u) | (e.has(EngineClass::Video, 1) ? field << 16 : 0u);
    case 2: return config_.pm_events & kPmRpsEvents;
    case 3: return e.has(EngineClass::VideoEnhance, 0) ? field : 0u;
    default: return 0;
  }
}

// ---------------------------------------------------------------- reset and enable

MemStatus IntelMemInterrupts::reset() {
  IntelMemUncore& u = uncore_;
  switch (scheme_) {
    case Scheme::I9xx: {
      const uint32_t bits = i9xx_engine_bits();
      if (uncore_.device().gen() == 2) {
        driver::IRegisterSpace& bar = u.bar0();
        const uint16_t ier = bar.read16(kIer);
        if (ier == 0xFFFF) [[unlikely]] return MemStatus::Dead;
        bar.write16(kIer, static_cast<uint16_t>(ier & ~bits));
        bar.write16(kImr, static_cast<uint16_t>(bar.read16(kImr) | bits));
        bar.write16(kIir, static_cast<uint16_t>(bits));
        return MemStatus::Ok;
      }
      const uint32_t ier = u.raw_read32(kIer);
      if (ier == kAllOnes) [[unlikely]] return MemStatus::Dead;
      u.raw_write32(kIer, ier & ~bits);
      u.raw_write32(kImr, u.raw_read32(kImr) | bits);
      u.raw_write32(kIir, bits);
      return MemStatus::Ok;
    }
    case Scheme::Ironlake:
    case Scheme::SandyBridge: {
      if (u.raw_read32(kGtIer) == kAllOnes) [[unlikely]] return MemStatus::Dead;
      u.raw_write32(kGtImr, kAllOnes);
      u.raw_write32(kGtIer, 0);
      u.raw_write32(kGtIir, kAllOnes);
      u.raw_write32(kGtIir, kAllOnes);   // (a second event may be queued behind the first)
      {
        kernel::ScopedMutex lock(mutex_);
        gtimr_ = kAllOnes;
      }
      if (scheme_ == Scheme::SandyBridge) {
        u.raw_write32(kPmImr, kAllOnes);
        u.raw_write32(kPmIer, 0);
        u.raw_write32(kPmIir, kAllOnes);
        u.raw_write32(kPmIir, kAllOnes);
      }
      break;
    }
    case Scheme::Gen8: {
      if (u.raw_read32(kGen8MasterIrq) == kAllOnes) [[unlikely]] return MemStatus::Dead;
      u.raw_write32(kGen8MasterIrq, 0);
      for (uint32_t bank = 0; bank < 4; ++bank) {
        u.raw_write32(gen8_imr(bank), kAllOnes);
        u.raw_write32(gen8_ier(bank), 0);
        u.raw_write32(gen8_iir(bank), kAllOnes);
        u.raw_write32(gen8_iir(bank), kAllOnes);
      }
      break;
    }
    case Scheme::Gen11: {
      const MemStatus s = reset_gen11();
      if (s != MemStatus::Ok) [[unlikely]] return s;
      break;
    }
  }
  return write_ring_imr_all(true);
}

MemStatus IntelMemInterrupts::reset_gen11() {
  IntelMemUncore& u = uncore_;
  const IntelMemDevice& d = u.device();
  if (u.raw_read32(kGen11Master) == kAllOnes) [[unlikely]] return MemStatus::Dead;
  u.raw_write32(kGen11Master, 0);
  // Section 14: zero to the enables, all-ones to every mask, before programming either.
  for (uint32_t reg : kGen11Enables) u.raw_write32(reg, 0);
  if (d.graphics_version >= 1200 || config_.engines.compute) u.raw_write32(kComputeEnable, 0);
  for (uint32_t reg : kGen11Masks) u.raw_write32(reg, kAllOnes);
  if (d.graphics_version >= 1200) {
    for (uint32_t reg : kGen12Masks) u.raw_write32(reg, kAllOnes);
  }
  if (d.graphics_version >= 1255 || config_.engines.compute) {
    for (uint32_t reg : kComputeMasks) u.raw_write32(reg, kAllOnes);
  }
  if (d.platform == Platform::PonteVecchio) {
    for (uint32_t reg : kXeHpcCopyMasks) u.raw_write32(reg, kAllOnes);
  }
  // Whatever was pending stays in the DW registers until serviced; drain it so that a stale identity does not reach the next handler.
  for (uint32_t bank = 0; bank < 2; ++bank) {
    const uint32_t dw = u.raw_read32(gen11_dw(bank));
    if (dw == 0) continue;
    InterruptReport discard;
    if (!service_gen11(bank == 0 ? kGen11MasterDw0 : kGen11MasterDw1, &discard)) [[unlikely]] return MemStatus::Dead;
  }
  return MemStatus::Ok;
}

MemStatus IntelMemInterrupts::enable() {
  IntelMemUncore& u = uncore_;
  switch (scheme_) {
    case Scheme::I9xx: {
      const uint32_t bits = i9xx_engine_bits();
      if (uncore_.device().gen() == 2) {
        driver::IRegisterSpace& bar = u.bar0();
        const uint16_t ier = bar.read16(kIer);
        if (ier == 0xFFFF) [[unlikely]] return MemStatus::Dead;
        bar.write16(kIer, static_cast<uint16_t>(ier | bits));
        bar.write16(kImr, static_cast<uint16_t>(bar.read16(kImr) & ~bits));
        return MemStatus::Ok;
      }
      const uint32_t ier = u.raw_read32(kIer);
      if (ier == kAllOnes) [[unlikely]] return MemStatus::Dead;
      u.raw_write32(kIer, ier | bits);
      u.raw_write32(kImr, u.raw_read32(kImr) & ~bits);
      return MemStatus::Ok;
    }
    case Scheme::Ironlake: {
      if (u.raw_read32(kGtIer) == kAllOnes) [[unlikely]] return MemStatus::Dead;
      // GTIER enables the engines' user interrupts; GTIMR keeps them masked until someone waits (add_waiter()).
      u.raw_write32(kGtIer, gt_engine_bits());
      kernel::ScopedMutex lock(mutex_);
      u.raw_write32(kGtImr, gtimr_);
      return MemStatus::Ok;
    }
    case Scheme::SandyBridge: {
      if (u.raw_read32(kGtIer) == kAllOnes) [[unlikely]] return MemStatus::Dead;
      const uint32_t bits = gt_engine_bits();
      u.raw_write32(kGtIer, bits);
      {
        kernel::ScopedMutex lock(mutex_);
        gtimr_ = ~bits;
        u.raw_write32(kGtImr, gtimr_);
      }
      const uint16_t pm = pm_register_bits();
      u.raw_write32(kPmIer, pm);
      u.raw_write32(kPmImr, ~uint32_t{pm});
      break;
    }
    case Scheme::Gen8: {
      if (u.raw_read32(kGen8MasterIrq) == kAllOnes) [[unlikely]] return MemStatus::Dead;
      for (uint32_t bank = 0; bank < 4; ++bank) {
        const uint32_t bits = gen8_bank_bits(bank);
        u.raw_write32(gen8_ier(bank), bits);
        u.raw_write32(gen8_imr(bank), ~bits);
      }
      break;
    }
    case Scheme::Gen11: {
      const MemStatus s = enable_gen11();
      if (s != MemStatus::Ok) [[unlikely]] return s;
      break;
    }
  }
  const MemStatus s = write_ring_imr_all(false);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  if (scheme_ == Scheme::Gen8 || scheme_ == Scheme::Gen11) enable_master();
  return MemStatus::Ok;
}

MemStatus IntelMemInterrupts::enable_gen11() {
  IntelMemUncore& u = uncore_;
  if (u.raw_read32(kGen11Master) == kAllOnes) [[unlikely]] return MemStatus::Dead;
  const EngineSet& e = config_.engines;
  const uint32_t field = gen11_enable_field();
  // Enables: one field per class.
  u.raw_write32(kRenderCopyEnable, (e.render ? field << 16 : 0u) | (e.copy ? field : 0u));
  u.raw_write32(kVideoEnable, (e.video ? field << 16 : 0u) | (e.video_enhance ? field : 0u));
  if (e.compute) u.raw_write32(kComputeEnable, field << 16);
  if (e.gsc) u.raw_write32(kGunitEnable, field << 16);
  const uint32_t pm = config_.pm_events & kPmRpsEvents;
  u.raw_write32(kPmEnable, pm << 16);
  // Masks: the complement of the enabled events for every present instance; the fields of absent instances stay all-ones.
  uint32_t values[48] = {};
  uint32_t regs[48] = {};
  uint32_t count = 0;
  auto set_field = [&](uint32_t reg, bool upper, uint16_t enabled) {
    uint32_t i = 0;
    while (i < count && regs[i] != reg) ++i;
    if (i == count) {
      if (count == 48) [[unlikely]] return;
      regs[count] = reg;
      values[count] = kAllOnes;
      ++count;
    }
    const uint32_t shift = upper ? 16u : 0u;
    values[i] = (values[i] & ~(0xFFFFu << shift)) | (uint32_t{static_cast<uint16_t>(~enabled)} << shift);
  };
  for (EngineClass c : kEngineClasses) {
    const uint16_t present = e.of(c);
    for (uint32_t instance = 0; instance < kMaxInstances; ++instance) {
      if (((present >> instance) & 1u) == 0) continue;
      uint32_t reg = 0;
      bool upper = false;
      if (!gen11_mask_field(c, instance, &reg, &upper)) continue;   // (the configuration names an engine section 14 has no field for)
      set_field(reg, upper, static_cast<uint16_t>(field));
    }
  }
  set_field(kPmMask, true, static_cast<uint16_t>(pm));
  for (uint32_t i = 0; i < count; ++i) u.raw_write32(regs[i], values[i]);
  return MemStatus::Ok;
}

MemStatus IntelMemInterrupts::write_ring_imr_all(bool initial) {
  if (uncore_.device().graphics_version < 600) return MemStatus::Ok;
  for (EngineClass c : kEngineClasses) {
    const uint16_t present = config_.engines.of(c);
    for (uint32_t instance = 0; instance < kMaxInstances; ++instance) {
      if (((present >> instance) & 1u) == 0) continue;
      uint32_t base = 0;
      if (!engine_base(uncore_.device(), c, instance, &base)) [[unlikely]] return MemStatus::BadArgument;
      IntelMemUncore& u = uncore_for(c);
      if (initial && !u.write32(base + reg::kRingHwstamEngine, kAllOnes)) [[unlikely]] return MemStatus::NoWake;
      bool waiting = false;
      if (!initial) {
        kernel::ScopedMutex lock(mutex_);
        waiting = waiter_slot(c, instance) != 0;
      }
      const uint32_t value = initial ? kAllOnes : ring_imr_value(config_.execlists, waiting);
      if (!u.write32(base + reg::kRingImrEngine, value)) [[unlikely]] return MemStatus::NoWake;
    }
  }
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- the interrupt routine and the thread half

bool IntelMemInterrupts::fast_check(uint32_t* master, bool restore_if_idle) {
  IntelMemUncore& u = uncore_;
  switch (scheme_) {
    case Scheme::I9xx: {
      const uint32_t bits = i9xx_engine_bits();
      const uint32_t iir = uncore_.device().gen() == 2 ? (u.bar0().read16(kIir) | 0xFFFF0000u) : u.raw_read32(kIir);
      if (iir == kAllOnes) [[unlikely]] {
        *master = kAllOnes;
        return false;
      }
      *master = iir & bits;
      return *master != 0;
    }
    case Scheme::Ironlake:
    case Scheme::SandyBridge: {
      const uint32_t gt = u.raw_read32(kGtIir);
      if (gt == kAllOnes) [[unlikely]] {
        *master = kAllOnes;
        return false;
      }
      const uint32_t pm = scheme_ == Scheme::SandyBridge ? (u.raw_read32(kPmIir) & pm_register_bits()) : 0u;
      *master = gt;
      return (gt & gt_engine_bits()) != 0 || pm != 0;
    }
    case Scheme::Gen8: {
      u.raw_write32(kGen8MasterIrq, 0);
      const uint32_t value = u.raw_read32(kGen8MasterIrq);
      *master = value;
      if (value == kAllOnes) [[unlikely]] return false;
      // Bits 6:0 are the GT's (render, blitter, video 0 and 1, the PM/GuC bank, video enhance).
      const bool pending = (value & 0x7Fu) != 0;
      if (!pending && restore_if_idle) u.raw_write32(kGen8MasterIrq, kGen8MasterEnable);
      return pending;
    }
    case Scheme::Gen11: {
      u.raw_write32(kGen11Master, 0);
      const uint32_t value = u.raw_read32(kGen11Master);
      *master = value;
      if (value == kAllOnes) [[unlikely]] return false;
      const bool pending = (value & (kGen11MasterDw0 | kGen11MasterDw1)) != 0;
      if (!pending && restore_if_idle) u.raw_write32(kGen11Master, kGen11MasterEnable);
      return pending;
    }
  }
  return false;
}

void IntelMemInterrupts::enable_master() {
  if (scheme_ == Scheme::Gen8) uncore_.raw_write32(kGen8MasterIrq, kGen8MasterEnable);
  else if (scheme_ == Scheme::Gen11) uncore_.raw_write32(kGen11Master, kGen11MasterEnable);
}

void IntelMemInterrupts::add_engine(InterruptReport* report, EngineClass engine_class, uint32_t instance, uint16_t events) {
  if (events == 0) return;
  for (uint32_t i = 0; i < report->engine_count; ++i) {
    EngineEvent& e = report->engines[i];
    if (e.engine_class == engine_class && e.instance == instance) {
      e.events |= events;
      return;
    }
  }
  if (report->engine_count == InterruptReport::kMaxEngines) [[unlikely]] {
    ++report->dropped;
    return;
  }
  report->engines[report->engine_count++] = {engine_class, static_cast<uint8_t>(instance), events};
}

void IntelMemInterrupts::add_other(InterruptReport* report, uint8_t source, uint16_t events) {
  if (events == 0) return;
  if (report->other_count == InterruptReport::kMaxOthers) [[unlikely]] {
    ++report->dropped;
    return;
  }
  report->others[report->other_count++] = {source, events};
}

MemStatus IntelMemInterrupts::service(uint32_t master, InterruptReport* report, bool reenable_master) {
  *report = InterruptReport{};
  if (master == kAllOnes) [[unlikely]] return MemStatus::Dead;
  IntelMemUncore& u = uncore_;
  switch (scheme_) {
    case Scheme::I9xx: {
      const bool gen2 = uncore_.device().gen() == 2;
      const uint32_t bits = i9xx_engine_bits();
      const uint32_t iir = gen2 ? (u.bar0().read16(kIir) | 0xFFFF0000u) : u.raw_read32(kIir);
      if (iir == kAllOnes) [[unlikely]] return MemStatus::Dead;
      const uint32_t mine = iir & bits;
      if (mine != 0) {
        if (gen2) u.bar0().write16(kIir, static_cast<uint16_t>(mine));
        else u.raw_write32(kIir, mine);
      }
      add_engine(report, EngineClass::Render, 0, (mine & kI9xxRenderUser) ? kEventUser : 0);
      add_engine(report, EngineClass::Video, 0, (mine & kG4xVideoUser) ? kEventUser : 0);
      return MemStatus::Ok;
    }
    case Scheme::Ironlake: {
      const uint32_t gt = u.raw_read32(kGtIir);
      if (gt == kAllOnes) [[unlikely]] return MemStatus::Dead;
      if (gt != 0) u.raw_write32(kGtIir, gt);
      add_engine(report, EngineClass::Render, 0, (gt & kIlkRenderUser) ? kEventUser : 0);
      add_engine(report, EngineClass::Video, 0, (gt & kIlkVideoUser) ? kEventUser : 0);
      return MemStatus::Ok;
    }
    case Scheme::SandyBridge: {
      const uint32_t gt = u.raw_read32(kGtIir);
      if (gt == kAllOnes) [[unlikely]] return MemStatus::Dead;
      if (gt != 0) u.raw_write32(kGtIir, gt);
      service_snb(gt, report);
      return MemStatus::Ok;
    }
    case Scheme::Gen8:
      if (!service_gen8(master, report)) [[unlikely]] return MemStatus::Dead;
      break;
    case Scheme::Gen11:
      if (!service_gen11(master, report)) [[unlikely]] return MemStatus::Dead;
      break;
  }
  if (reenable_master) enable_master();
  return MemStatus::Ok;
}

void IntelMemInterrupts::service_snb(uint32_t gt, InterruptReport* report) {
  uint16_t render = (gt & kSnbRenderUser) ? kEventUser : 0;
  render |= (gt & kSnbRenderError) ? kEventError : 0;
  add_engine(report, EngineClass::Render, 0, render);
  add_engine(report, EngineClass::Video, 0, (gt & kSnbVideoUser) ? kEventUser : 0);
  add_engine(report, EngineClass::Copy, 0, (gt & kSnbBlitterUser) ? kEventUser : 0);
  const uint32_t pm = uncore_.raw_read32(kPmIir);
  if (pm == kAllOnes || pm == 0) return;
  uncore_.raw_write32(kPmIir, pm);
  report->pm_events = static_cast<uint16_t>(pm & kPmRpsEvents);
  add_engine(report, EngineClass::VideoEnhance, 0, (pm & kHswVideoEnhanceUser) ? kEventUser : 0);
}

bool IntelMemInterrupts::service_gen8(uint32_t master, InterruptReport* report) {
  IntelMemUncore& u = uncore_;
  struct Bank {
    uint32_t master_bits;
    uint32_t bank;
  };
  static constexpr Bank kBanks[] = {
      {kGen8MasterRender | kGen8MasterBlitter, 0}, {kGen8MasterVideo0 | kGen8MasterVideo1, 1}, {kGen8MasterVideoEnhance, 3}};
  for (const Bank& b : kBanks) {
    if ((master & b.master_bits) == 0) continue;
    const uint32_t iir = u.raw_read32(gen8_iir(b.bank));
    if (iir == kAllOnes) [[unlikely]] return false;
    if (iir == 0) continue;
    u.raw_write32(gen8_iir(b.bank), iir);
    const uint16_t low = static_cast<uint16_t>(iir), high = static_cast<uint16_t>(iir >> 16);
    switch (b.bank) {
      case 0:
        add_engine(report, EngineClass::Render, 0, low);
        add_engine(report, EngineClass::Copy, 0, high);
        break;
      case 1:
        add_engine(report, EngineClass::Video, 0, low);
        add_engine(report, EngineClass::Video, 1, high);
        break;
      default: add_engine(report, EngineClass::VideoEnhance, 0, low); break;
    }
  }
  // Bank 2 (RPS and GuC): section 14 does not name its master bit, so it is read whenever RPS events are enabled.
  if ((config_.pm_events & kPmRpsEvents) == 0) return true;
  const uint32_t pm = u.raw_read32(gen8_iir(2));
  if (pm == kAllOnes) [[unlikely]] return false;
  if (pm == 0) return true;
  u.raw_write32(gen8_iir(2), pm);
  report->pm_events = static_cast<uint16_t>(pm & kPmRpsEvents);
  return true;
}

void IntelMemInterrupts::decode_identity(uint32_t identity, InterruptReport* report) {
  const uint32_t engine_class = (identity >> 16) & 0x7u;
  const uint32_t instance = (identity >> 20) & 0x3Fu;
  const uint16_t events = static_cast<uint16_t>(identity);
  if (engine_class == static_cast<uint32_t>(EngineClass::Other)) {
    if (instance == static_cast<uint32_t>(OtherSource::PowerManagement)) {
      report->pm_events |= static_cast<uint16_t>(events & kPmRpsEvents);
    } else if (instance == static_cast<uint32_t>(OtherSource::MediaPowerManagement)) {
      report->media_pm_events |= static_cast<uint16_t>(events & kPmRpsEvents);
    } else if (instance == static_cast<uint32_t>(OtherSource::GscEngine)) {
      add_engine(report, EngineClass::Other, 0, events);
    } else {
      add_other(report, static_cast<uint8_t>(instance), events);
    }
    return;
  }
  if (engine_class > static_cast<uint32_t>(EngineClass::Compute) || instance >= kMaxInstances) [[unlikely]] {
    ++report->dropped;   // (a class or instance the document does not define)
    return;
  }
  add_engine(report, static_cast<EngineClass>(engine_class), instance, events);
}

bool IntelMemInterrupts::service_gen11(uint32_t master, InterruptReport* report) {
  IntelMemUncore& u = uncore_;
  for (uint32_t bank = 0; bank < 2; ++bank) {
    if ((master & (bank == 0 ? kGen11MasterDw0 : kGen11MasterDw1)) == 0) continue;
    const uint32_t dw = u.raw_read32(gen11_dw(bank));
    if (dw == kAllOnes) [[unlikely]] return false;
    for (uint32_t pending = dw; pending != 0; pending &= pending - 1) {
      const uint32_t bit = static_cast<uint32_t>(__builtin_ctz(pending));
      u.raw_write32(gen11_selector(bank), 1u << bit);
      uint32_t identity = 0;
      const bool valid = driver::IRegisterSpace::poll(u.time(), kIdentityTimeoutUs, 1, [&] {
        identity = u.raw_read32(gen11_identity(bank));
        return (identity & kGen11IdentityValid) != 0;
      });
      if (!valid || identity == kAllOnes) [[unlikely]] {
        ++report->lost_identities;
        continue;
      }
      u.raw_write32(gen11_identity(bank), identity);   // (written back with bit 31 set: clears it)
      decode_identity(identity, report);
    }
    // Only now may the DW bits be acknowledged: each one's selector and identity have been serviced.
    if (dw != 0) u.raw_write32(gen11_dw(bank), dw);
  }
  return true;
}

// ---------------------------------------------------------------- PM events and waiters

MemStatus IntelMemInterrupts::set_pm_events(uint16_t events) {
  if (scheme_ == Scheme::I9xx || scheme_ == Scheme::Ironlake) [[unlikely]] return MemStatus::Unsupported;
  kernel::ScopedMutex lock(mutex_);
  config_.pm_events = static_cast<uint16_t>(events & kPmRpsEvents);
  IntelMemUncore& u = uncore_;
  const uint32_t pm = config_.pm_events;
  switch (scheme_) {
    case Scheme::SandyBridge: {
      const uint16_t bits = pm_register_bits();
      u.raw_write32(kPmIer, bits);
      u.raw_write32(kPmImr, ~uint32_t{bits});
      break;
    }
    case Scheme::Gen8:
      u.raw_write32(gen8_ier(2), pm);
      u.raw_write32(gen8_imr(2), ~pm);
      break;
    case Scheme::Gen11:
      u.raw_write32(kPmEnable, pm << 16);
      u.raw_write32(kPmMask, (uint32_t{static_cast<uint16_t>(~pm)} << 16) | 0xFFFFu);
      break;
    default: break;
  }
  return MemStatus::Ok;
}

uint32_t IntelMemInterrupts::waiters(EngineClass engine_class, uint32_t instance) const {
  if (instance >= kMaxInstances || static_cast<uint32_t>(engine_class) >= kClasses) return 0;
  kernel::ScopedMutex lock(mutex_);
  return waiters_[static_cast<uint32_t>(engine_class)][instance];
}

MemStatus IntelMemInterrupts::write_ring_imr(EngineClass engine_class, uint32_t instance, bool waiting) {
  uint32_t base = 0;
  if (!engine_base(uncore_.device(), engine_class, instance, &base)) [[unlikely]] return MemStatus::BadArgument;
  if (!uncore_for(engine_class).write32(base + reg::kRingImrEngine, ring_imr_value(config_.execlists, waiting))) [[unlikely]] {
    return MemStatus::NoWake;
  }
  return MemStatus::Ok;
}

MemStatus IntelMemInterrupts::update_user_gate(EngineClass engine_class, uint32_t instance, bool waiting) {
  switch (scheme_) {
    case Scheme::I9xx: return MemStatus::Ok;   // the shared IMR keeps the user interrupts unmasked from enable() on
    case Scheme::Ironlake: {
      const uint32_t bit = engine_class == EngineClass::Render ? kIlkRenderUser : kIlkVideoUser;
      gtimr_ = waiting ? (gtimr_ & ~bit) : (gtimr_ | bit);
      uncore_.raw_write32(kGtImr, gtimr_);
      return MemStatus::Ok;
    }
    default: return write_ring_imr(engine_class, instance, waiting);
  }
}

MemStatus IntelMemInterrupts::add_waiter(EngineClass engine_class, uint32_t instance) {
  if (static_cast<uint32_t>(engine_class) >= kClasses || !config_.engines.has(engine_class, instance)) [[unlikely]] {
    return MemStatus::BadArgument;
  }
  kernel::ScopedMutex lock(mutex_);
  uint32_t& count = waiter_slot(engine_class, instance);
  if (count++ != 0) return MemStatus::Ok;
  const MemStatus s = update_user_gate(engine_class, instance, true);
  if (s != MemStatus::Ok) [[unlikely]] --count;
  return s;
}

MemStatus IntelMemInterrupts::remove_waiter(EngineClass engine_class, uint32_t instance) {
  if (static_cast<uint32_t>(engine_class) >= kClasses || !config_.engines.has(engine_class, instance)) [[unlikely]] {
    return MemStatus::BadArgument;
  }
  kernel::ScopedMutex lock(mutex_);
  uint32_t& count = waiter_slot(engine_class, instance);
  if (count == 0) [[unlikely]] return MemStatus::BadArgument;
  if (--count != 0) return MemStatus::Ok;
  return update_user_gate(engine_class, instance, false);
}

}  // namespace hardware::intel_mem
