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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Interrupt.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Timer.hpp"

namespace hardware::nv_nv30 {

namespace {
constexpr uint32_t kPcrtcIntr = 0x600100;      // + 0x2000 for head 1; bit 0 vblank
constexpr uint32_t kPcrtcHeadStride = 0x2000;
constexpr uint32_t kPvideoIntr = 0x008100;
}  // namespace

void Nv30Interrupts::configure(const Nv30Chip& chip, driver::IRegisterSpace& bar0, const Nv30InterruptUnits& units, Nv30InterruptSink sink,
                               void* context) {
  chip_ = chip;
  bar0_ = &bar0;
  units_ = units;
  sink_ = sink;
  sink_context_ = context;
}

void Nv30Interrupts::install(driver::IInterruptLines* lines, Nv30MessageTarget* target, const IPciBus* pci, PciAddress function,
                             uint16_t pci_device, bool host_big_endian) {
  uninstall();
  if (!bar0_) [[unlikely]] return;
  pci_ = pci;
  function_ = function;
  (void)work_.start("nv30-irq", &Nv30Interrupts::work_routine, this);   // false: pumped from poll()
  installed_ = true;
  const bool rearm_possible = chip_.msi != Nv30MsiRearm::ConfigSpace || pci != nullptr;
  if (!lines || !target || !rearm_possible || !nv30_msi_allowed(chip_, pci_device, host_big_endian)) return;
  const Optional<driver::IInterruptLines::MessageLine> message = lines->allocate_message_line();
  if (!message.has_value()) return;
  if (!target->program_message(message.value().vector)) [[unlikely]] return;
  // Message interrupts are edges: one per message.
  if (!lines->attach(message.value().number, false, true, &Nv30Interrupts::fast_routine, this, "nv30")) {
    target->clear_message();
    return;
  }
  lines_ = lines;
  target_ = target;
  line_ = message.value().number;
  line_attached_ = true;
}

void Nv30Interrupts::uninstall() {
  if (!installed_) return;
  if (bar0_) bar0_->write32(reg::kPmcIntrEn, 0);
  if (line_attached_) {
    lines_->detach(line_, &Nv30Interrupts::fast_routine, this);
    target_->clear_message();
  }
  line_attached_ = false;
  lines_ = nullptr;
  target_ = nullptr;
  work_.stop();
  installed_ = false;
}

void Nv30Interrupts::enable() {
  if (bar0_) bar0_->write32(reg::kPmcIntrEn, 1);
}

void Nv30Interrupts::disable() {
  if (bar0_) bar0_->write32(reg::kPmcIntrEn, 0);
}

bool Nv30Interrupts::fast_routine(void* context) {
  Nv30Interrupts* self = static_cast<Nv30Interrupts*>(context);
  driver::IRegisterSpace* bar0 = self->bar0_;
  if (!bar0) [[unlikely]] return false;
  const uint32_t intr = bar0->read32(reg::kPmcIntr);
  if (intr == 0) return false;   // another device's (a shared line)
  if (intr == 0xffffffffu) [[unlikely]] {
    __atomic_store_n(&self->gone_, true, __ATOMIC_RELEASE);
    return false;
  }
  bar0->write32(reg::kPmcIntrEn, 0);
  self->work_.signal();
  return true;
}

void Nv30Interrupts::work_routine(void* context) {
  Nv30InterruptReport report;
  (void)static_cast<Nv30Interrupts*>(context)->service(&report);
}

bool Nv30Interrupts::poll() {
  if (!line_attached_) (void)fast_routine(this);
  return work_.pump();
}

bool Nv30Interrupts::service(Nv30InterruptReport* out) {
  Nv30InterruptReport r;
  if (!bar0_) [[unlikely]] {
    *out = r;
    return false;
  }
  driver::IRegisterSpace& bar0 = *bar0_;
  const uint32_t pmc = bar0.read32(reg::kPmcIntr);
  if (pmc == 0xffffffffu) [[unlikely]] {
    __atomic_store_n(&gone_, true, __ATOMIC_RELEASE);
    r.device_gone = true;
    *out = r;
    if (sink_) sink_(sink_context_, r);
    return false;
  }
  r.pmc = pmc;
  uint32_t unclaimed = pmc;
  if ((pmc & reg::kIntrPvpe) != 0 && units_.mpeg && units_.mpeg->ready()) {
    r.mpeg = units_.mpeg->interrupt(&r.mpeg_report);
    unclaimed &= ~reg::kIntrPvpe;
  }
  if ((pmc & reg::kIntrPfifo) != 0 && units_.fifo && units_.fifo->ready()) {
    r.fifo = units_.fifo->interrupt(units_.software, &r.fifo_report);
    unclaimed &= ~reg::kIntrPfifo;
  }
  if ((pmc & reg::kIntrPgraph) != 0 && units_.graph && units_.graph->ready()) {
    r.graph = units_.graph->interrupt(&r.graph_report);
    unclaimed &= ~reg::kIntrPgraph;
  }
  if ((pmc & reg::kIntrPtimer) != 0 && units_.timer) {
    r.timer_alarm = nv30_timer_interrupt(bar0);
    unclaimed &= ~reg::kIntrPtimer;
  }
  for (uint32_t head = 0; head < 2; ++head) {
    const uint32_t bit = head == 0 ? reg::kIntrPcrtc0 : reg::kIntrPcrtc1;
    if ((pmc & bit) == 0) continue;
    bar0.write32(kPcrtcIntr + head * kPcrtcHeadStride, 1);
    r.vblank[head] = true;
    unclaimed &= ~bit;
  }
  if ((pmc & reg::kIntrPvideo) != 0 && chip_.has_overlay) {
    r.pvideo = bar0.read32(kPvideoIntr);
    bar0.write32(kPvideoIntr, r.pvideo);
    unclaimed &= ~reg::kIntrPvideo;
  }
  if ((pmc & reg::kIntrPbus) != 0 && units_.bus) {
    r.bus = nv30_pbus_interrupt(chip_, bar0, &r.bus_report);
    unclaimed &= ~reg::kIntrPbus;
  }
  if ((pmc & reg::kIntrSoftware) != 0) {
    bar0.write32(reg::kPmcIntr, 0);   // bits 30:0 are read-only: this clears only the software bit
    r.software = true;
    unclaimed &= ~reg::kIntrSoftware;
  }
  // A unit nobody drives cannot be acknowledged at its own status register (PMEDIA has no handler in any source, a PMPEG or PVIDEO
  // that is not set up): it is held in reset through PMC ENABLE, which stops it from keeping the line asserted (status file).
  uint32_t hold = 0;
  hold |= (unclaimed & reg::kIntrPmedia) != 0 ? reg::kEnablePmedia : 0u;
  hold |= (unclaimed & reg::kIntrPvpe) != 0 ? reg::kEnablePmpeg : 0u;
  hold |= (unclaimed & reg::kIntrPvideo) != 0 ? (1u << 28) : 0u;
  if (hold != 0) bar0.clear_bits32(reg::kPmcEnable, hold);
  r.unclaimed = unclaimed;
  __atomic_add_fetch(&serviced_, 1, __ATOMIC_RELAXED);
  *out = r;
  if (sink_) sink_(sink_context_, r);
  // The handler's "1 when it leaves": a new edge for anything still pending; then the MSI re-arm.
  bar0.write32(reg::kPmcIntrEn, 1);
  if (line_attached_) (void)nv30_msi_rearm(chip_, bar0, pci_, function_);
  return pmc != 0;
}

}  // namespace hardware::nv_nv30
