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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Memirq.hpp"

namespace hardware::intel_xe2 {

namespace {

// With MSI-X every engine reports as instance 0 of its class (14.6).
EngineId instance0_of(EngineClass engine_class, EngineId self) {
  switch (engine_class) {
    case EngineClass::Render: return EngineId::Rcs0;
    case EngineClass::Compute: return EngineId::Ccs0;
    case EngineClass::Copy: return EngineId::Bcs0;
    case EngineClass::Video: return EngineId::Vcs0;
    case EngineClass::VideoEnhance: return EngineId::Vecs0;
    case EngineClass::Other: return self;   // the GSC engine: not in 14.6's list, keeps its own source
  }
  return self;
}

uint8_t source_of(EngineId id) {
  const Xe2IrqBit bit = engine_irq_bit(id);
  return static_cast<uint8_t>(32u * bit.word + bit.bit);
}

}  // namespace

uint8_t memirq_source(EngineId id, bool msix) {
  return source_of(msix ? instance0_of(engine(id).engine_class, id) : id);
}

uint32_t memirq_page(EngineId id, bool msix) { return msix ? engine(id).instance : 0u; }

uint32_t memirq_pages(EngineMask engines, bool msix) {
  if (!msix) return 1;
  uint32_t pages = 0;
  for (const Xe2Engine& e : intel_xe2::engines()) {
    const uint32_t needed = uint32_t{e.instance} + 1;
    if ((engines & engine_bit(e.id)) != 0 && needed > pages) pages = needed;
  }
  return pages;
}

IntelXe2Memirq::IntelXe2Memirq(intel_uc::IUcGgtt& ggtt, EngineMask engines, bool msix, bool media_gt)
    : memirq_(ggtt), engines_(engines), msix_(msix), media_gt_(media_gt), pages_(memirq_pages(engines, msix)) {
  for (const Xe2Engine& e : intel_xe2::engines()) {
    if ((engines & engine_bit(e.id)) == 0) continue;
    slots_[slot_count_++] = Slot{e.id, static_cast<uint8_t>(memirq_page(e.id, msix)), memirq_source(e.id, msix)};
  }
}

intel_uc::UcMemirqStatus IntelXe2Memirq::init(uint64_t floor, uint64_t top) {
  if (pages_ == 0) [[unlikely]] return intel_uc::UcMemirqStatus::BadArgument;   // (MSI-X without any engine)
  const intel_uc::UcMemirqStatus status = memirq_.init(pages_, floor, top);
  if (status != intel_uc::UcMemirqStatus::Ok) [[unlikely]] return status;
  memirq_.set_enabled(false);
  return status;
}

bool IntelXe2Memirq::context_setup(EngineId id, uint16_t vector, Xe2ContextSetup* setup) const {
  if (!memirq_.valid() || (engines_ & engine_bit(id)) == 0) [[unlikely]] return false;
  const uint32_t page = memirq_page(id, msix_);
  const uint64_t enable = memirq_.enable_ggtt();
  const uint64_t status = memirq_.status_ggtt(page);
  const uint64_t source = memirq_.source_ggtt(page);
  // The report registers and the MI_LOAD_REGISTER_MEM address of 10.3 are 32 bits wide.
  if ((enable | status | source) >> 32) [[unlikely]] return false;
  setup->memory_interrupts = true;
  setup->interrupt_enable_ggtt = static_cast<uint32_t>(enable);
  setup->interrupt_status_ggtt = static_cast<uint32_t>(status);
  setup->interrupt_source_ggtt = static_cast<uint32_t>(source);
  setup->msix = msix_;
  setup->msix_vector = msix_ ? vector : 0;
  return true;
}

intel_uc::UcPlatform IntelXe2Memirq::guc_platform(Gt gt) {
  intel_uc::UcPlatform p;   // UcMemirq reads only which GT the GuC belongs to (its unit)
  p.graphics_ip = 2000;
  p.media_gt = gt == Gt::Media;
  return p;
}

intel_uc::UcMemirqStatus IntelXe2Memirq::register_guc(intel_uc::UcMmioTransport& transport, Gt gt, intel_uc::UcMmioReply* reply) {
  if (gt == Gt::Media && !media_gt_) [[unlikely]] return intel_uc::UcMemirqStatus::BadArgument;
  return memirq_.register_guc(transport, guc_platform(gt), reply);
}

uint32_t IntelXe2Memirq::handle(IXe2InterruptSink& sink) {
  if (!memirq_.valid()) [[unlikely]] return 0;
  uint32_t fired = 0;
  // Engines: the source byte alone decides (the user interrupt is the only one enabled, so its status byte need not be read).
  for (uint32_t i = 0; i < slot_count_; ++i) {
    const Slot& s = slots_[i];
    if (memirq_.take_source(s.page, s.unit)) {
      sink.engine_interrupt(s.engine, kIrqUser);
      ++fired;
    }
  }
  // GuCs: a GuC-to-host event, and software interrupt 0 cleared once it has been handled.
  const uint32_t gts = media_gt_ ? 2u : 1u;
  for (uint32_t g = 0; g < gts; ++g) {
    const Gt gt = static_cast<Gt>(g);
    const intel_uc::UcPlatform platform = guc_platform(gt);
    uint16_t vector = 0;
    if (memirq_.take_guc(platform, &vector)) {
      sink.guc_interrupt(gt, vector);
      memirq_.guc_handled(platform, vector);
      ++fired;
    }
  }
  return fired;
}

}  // namespace hardware::intel_xe2
