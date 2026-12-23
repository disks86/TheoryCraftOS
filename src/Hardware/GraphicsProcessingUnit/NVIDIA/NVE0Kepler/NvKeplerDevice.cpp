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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerCopy.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerFb.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerGrInit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerPower.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerTherm.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerTimer.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosBoot.hpp"

namespace hardware::nv_kepler {

namespace {

using S = NvKeplerStatus;
constexpr uint64_t kMiB = 0x100000;
constexpr uint32_t kPmcEnable = 0x000200;
constexpr uint32_t kSixteenTagBits = 1u << 12;   // 0x100c80 bit 12 (9.7)
constexpr uint32_t kBigPage64k = 1u << 0;        // 0x100c80 bit 0 (7.4 step 3.4)

// Appends `text` to `out` at `at`, keeping the terminator; false when it did not fit.
bool append(char* out, uint32_t size, uint32_t* at, const char* text) {
  if (!text) return true;
  for (const char* p = text; *p; ++p) {
    if (*at + 1 >= size) [[unlikely]] {
      out[*at] = '\0';
      return false;
    }
    out[(*at)++] = *p;
  }
  out[*at] = '\0';
  return true;
}

}  // namespace

NvKeplerDevice::NvKeplerDevice(const NvKeplerDeviceConfig& config) : config_(config) {}

void NvKeplerDevice::set_status(const char* a, const char* b, const char* c) {
  uint32_t at = 0;
  status_[0] = '\0';
  (void)(append(status_, sizeof(status_), &at, a) && append(status_, sizeof(status_), &at, b) && append(status_, sizeof(status_), &at, c));
}

NvKeplerStatus NvKeplerDevice::fail(const char* step, NvKeplerStatus status) {
  teardown();
  set_status(step, ": ", nv_kepler_status_name(status));
  return status;
}

NvKeplerStatus NvKeplerDevice::start() {
  if (running_) [[unlikely]] return S::BadState;
  if (!config_.allocator || !config_.bar0 || !config_.time || !config_.windows) [[unlikely]] {
    set_status("missing services");
    return S::BadArgument;
  }
  const S status = bring_up();
  if (status != S::Ok) [[unlikely]] return status;
  running_ = true;
  return S::Ok;
}

NvKeplerStatus NvKeplerDevice::bring_up() {
  driver::IRegisterSpace& bar0 = *config_.bar0;
  driver::ITimeSource& time = *config_.time;
  // 7.1.
  S status = nvk_identify(bar0, &identity_);
  if (status != S::Ok) [[unlikely]] return fail("identify", status);
  {
    uint32_t at = 0;
    const char* product = nv_kepler_product_name(config_.pci_device, config_.subsystem_vendor, config_.subsystem_device);
    (void)(append(name_, sizeof(name_), &at, "NVIDIA ") && append(name_, sizeof(name_), &at, product ? product : "Kepler GPU") &&
           append(name_, sizeof(name_), &at, " (") && append(name_, sizeof(name_), &at, identity_.chip.name) &&
           append(name_, sizeof(name_), &at, ", Kepler)"));
  }
  // 7.2: a board the firmware did not post is left alone (see the header). All ones is a lost device, not a posted one.
  const uint32_t posted = bar0.read32(kNvKeplerPostedRegister);
  if (posted == 0xffffffffu) [[unlikely]] return fail("posted test", S::DeviceLost);
  nv_vbios::NvVbiosVga vga(bar0, identity_.chip.chipset);
  if (nv_vbios::posted_state(bar0, vga, identity_.chip.chipset) != nv_vbios::NvVbiosPostState::Posted) [[unlikely]] {
    teardown();
    set_status("not posted: devinit needs the VBIOS init scripts");
    return S::Unsupported;
  }
  // 7.3.
  nvk_privring_init(bar0);
  NvKeplerPcieInit pcie;
  status = nvk_pcie_init(bar0, &pcie);
  if (status != S::Ok) [[unlikely]] return fail("PCIe", status);
  (void)nvk_pci_init(bar0);
  status = nvk_ptop_read(bar0, identity_.chip, &engines_);
  if (status != S::Ok) [[unlikely]] return fail("PTOP", status);
  pmc_enable_before_ = bar0.read32(kPmcEnable);
  touched_ = true;
  status = nvk_mc_init(bar0, nvk_pmc_sources(engines_, kNvKeplerHandledUnits), 0);
  if (status != S::Ok) [[unlikely]] return fail("MC", status);
  nvk_pbus_init(bar0);
  // 7.4 step 1: PTIMER in nanoseconds, from the host's clock.
  status = nvk_timer_init(bar0, identity_.crystal_khz, time.now_us() * 1000);
  if (status != S::Ok) [[unlikely]] return fail("PTIMER", status);
  status = memory();
  if (status != S::Ok) [[unlikely]] return status;
  status = graphics();
  if (status != S::Ok) [[unlikely]] return status;
  // 15.5 steps 2-4 (BLCG, step 1, was applied by the FB and PGRAPH init): ELCG on each engine PTOP lists.
  if (config_.clock_gating) {
    static constexpr struct { NvKeplerEngineKind kind; uint32_t gate; } kGates[] = {
        {NvKeplerEngineKind::Gr, kGateGr},       {NvKeplerEngineKind::Mspdec, kGateMspdec}, {NvKeplerEngineKind::Msppp, kGateMsppp},
        {NvKeplerEngineKind::Msvld, kGateMsvld}, {NvKeplerEngineKind::Ce0, kGateCe0},       {NvKeplerEngineKind::Ce1, kGateCe1},
        {NvKeplerEngineKind::Msenc, kGateMsenc}, {NvKeplerEngineKind::Ce2, kGateCe2},
    };
    uint32_t gated = 0;
    for (const auto& g : kGates) gated |= engines_[g.kind].present ? g.gate : 0u;
    nvk_elcg_enable(bar0, gated);
    elcg_engines_ = gated;
  }
  // 15.2: the sensor (a board without the sensor fuse reports no temperature, which is not a failure of the device).
  sensor_ = nvk_therm_sensor_init(bar0, time) == S::Ok;
  if (graphics_contexts()) set_status("running");
  return S::Ok;
}

NvKeplerStatus NvKeplerDevice::memory() {
  driver::IRegisterSpace& bar0 = *config_.bar0;
  driver::ITimeSource& time = *config_.time;
  const NvKeplerChip& chip = identity_.chip;
  // 7.4 step 2.
  S status = nvk_vram_detect(bar0, chip, &vram_);
  if (status != S::Ok) [[unlikely]] return fail("VRAM", status);
  if (vram_.heap_count == 0) [[unlikely]] return fail("VRAM", S::BadState);
  // 7.4 step 3: the flush page in system memory, 256-byte aligned, below 2^40.
  if (!flush_page_.allocate(*config_.allocator, 0x1000, 0x1000)) [[unlikely]] return fail("flush page", S::OutOfMemory);
  NvKeplerFbConfig fb;
  fb.flush_page = flush_page_.bus();
  fb.clock_gating = config_.clock_gating;
  fb.big_page_64k = false;   // nouveau's default on Kepler: 128 KiB big pages
  status = nvk_fb_init(bar0, chip, fb);
  if (status != S::Ok) [[unlikely]] return fail("FB", status);
  // The instance heap at the top of the first heap, at most what BAR2 can map; the tag RAM below it (9.7).
  const nv_memfifo::NvMemFifoHeap& heap = vram_.heaps[0];
  uint64_t heap_bytes = config_.bar2_bytes < kNvKeplerMaxInstanceHeap ? config_.bar2_bytes : kNvKeplerMaxInstanceHeap;
  heap_bytes &= ~uint64_t{0xffff};
  if (heap_bytes < kNvKeplerMinInstanceHeap || heap.bytes < heap_bytes + 2 * kMiB) [[unlikely]] return fail("instance heap", S::Unsupported);
  heap_address_ = (heap.end() - heap_bytes) & ~(kMiB - 1);
  status = nvk_ltc_counts(bar0, &ltc_);
  if (status != S::Ok) [[unlikely]] return fail("LTC", status);
  const uint32_t mmu = bar0.read32(0x100c80);
  if (mmu == 0xffffffffu) [[unlikely]] return fail("LTC", S::DeviceLost);
  const Optional<NvKeplerTagRam> tag_ram = nvk_ltc_tag_ram(vram_.size, ltc_.ltcs, (mmu & kSixteenTagBits) != 0);
  if (!tag_ram.has_value() || tag_ram.value().bytes + 0x1000 > heap_address_ - heap.start) [[unlikely]] return fail("tag RAM", S::OutOfMemory);
  tag_address_ = (heap_address_ - tag_ram.value().bytes) & ~uint64_t{0xfff};
  const Optional<uint32_t> tag_base = nvk_ltc_tag_base(tag_address_, tag_ram.value());
  if (!tag_base.has_value()) [[unlikely]] return fail("tag RAM", S::BadState);
  nvk_ltc_init(bar0, ltc_, tag_base.value(), (mmu & kBigPage64k) == 0);
  status = tags_.initialize(chip, bar0, time, ltc_, tag_ram.value(), (mmu & kBigPage64k) != 0);
  if (status != S::Ok) [[unlikely]] return fail("tag pool", status);
  // 7.4 step 5.
  instmem_ = UniquePointer<NvKeplerInstmem>::make(*config_.allocator, *config_.allocator, chip, bar0, time, *config_.windows);
  if (!instmem_) [[unlikely]] return fail("instance memory", S::OutOfMemory);
  NvKeplerInstmemConfig ic;
  ic.heap_address = heap_address_;
  ic.heap_bytes = heap_bytes;
  ic.bar1_bytes = config_.bar1_bytes;
  ic.bar2_bytes = config_.bar2_bytes;
  ic.big_page_64k = (mmu & kBigPage64k) != 0;
  status = instmem_->start(ic);
  if (status != S::Ok) [[unlikely]] return fail("instance memory", status);
  // 7.8.
  fifo_ = UniquePointer<NvKeplerFifoManager>::make(*config_.allocator, *config_.allocator, *instmem_);
  if (!fifo_) [[unlikely]] return fail("PFIFO", S::OutOfMemory);
  status = fifo_->start();
  if (status != S::Ok) [[unlikely]] return fail("PFIFO", status);
  return S::Ok;
}

NvKeplerStatus NvKeplerDevice::graphics() {
  driver::IRegisterSpace& bar0 = *config_.bar0;
  driver::ITimeSource& time = *config_.time;
  const NvKeplerChip& chip = identity_.chip;
  // 7.5: PGOB off, discovery, the MMU scratch pages (VRAM, 256-byte aligned), init steps 1-23.
  NvKeplerPgob pgob;
  S status = nvk_pgob_disable(bar0, time, chip, &pgob);
  if (status != S::Ok) [[unlikely]] return fail("PGOB", status);
  status = nvk_gr_topology(bar0, chip, &topology_);
  if (status != S::Ok) [[unlikely]] return fail("PGRAPH units", status);
  for (NvKeplerObject& scratch : mmu_scratch_) {
    const Optional<NvKeplerObject> page = instmem_->allocate(0x1000, 0x1000);
    if (!page.has_value()) [[unlikely]] return fail("PGRAPH scratch", S::OutOfMemory);
    scratch = page.value();
  }
  NvKeplerGrInitConfig& gc = gr_init_;
  gc = NvKeplerGrInitConfig{};
  gc.mmu_write_scratch = mmu_scratch_[0].address;
  gc.mmu_read_scratch = mmu_scratch_[1].address;
  gc.clock_gating = config_.clock_gating;
  gc.nvidia_firmware = true;
  if (engines_[NvKeplerEngineKind::Gr].has_engine_id) gc.gr_engine = engines_[NvKeplerEngineKind::Gr].engine_id;
  status = nvk_gr_init(bar0, time, chip, topology_, gc);
  if (status != S::Ok) [[unlikely]] return fail("PGRAPH init", status);
  // 7.5 step 24 with NVIDIA's images; without them PGRAPH runs no contexts (status names why).
  if (!config_.firmware) {
    set_status("running, PGRAPH without contexts: no firmware source");
    return S::Ok;
  }
  firmware_ = UniquePointer<NvKeplerGrFirmware>::make(*config_.allocator, *config_.allocator);
  if (!firmware_) [[unlikely]] return fail("PGRAPH firmware", S::OutOfMemory);
  status = nvk_gr_read_firmware(*config_.firmware, chip, firmware_.get());
  if (status == S::NoFirmware || status == S::BadFirmware) {
    set_status("running, PGRAPH without contexts: ", status == S::NoFirmware ? "no firmware " : "bad firmware ", firmware_->missing);
    firmware_.reset();
    return S::Ok;
  }
  if (status != S::Ok) [[unlikely]] return fail("PGRAPH firmware", status);
  gr_ = UniquePointer<NvKeplerGrEngine>::make(*config_.allocator, *config_.allocator, *fifo_, topology_);
  if (!gr_) [[unlikely]] return fail("PGRAPH contexts", S::OutOfMemory);
  status = gr_->start(*firmware_);
  if (status == S::OutOfMemory || status == S::DeviceLost) [[unlikely]] return fail("PGRAPH contexts", status);
  if (status != S::Ok) [[unlikely]] {
    // The firmware did not start or refused the golden context: PGRAPH stays without contexts, the rest of the device runs.
    (void)gr_->stop();
    gr_.reset();
    set_status("running, PGRAPH without contexts: FECS ", nv_kepler_status_name(status));
  }
  return S::Ok;
}

void NvKeplerDevice::teardown() {
  driver::IRegisterSpace& bar0 = *config_.bar0;
  if (gr_) {
    (void)gr_->stop();
    gr_.reset();
  }
  firmware_.reset();
  for (NvKeplerObject& scratch : mmu_scratch_) {
    if (scratch.valid() && instmem_) (void)instmem_->release(scratch);
    scratch = NvKeplerObject{};
  }
  if (fifo_) {
    fifo_->stop();
    fifo_.reset();
  }
  if (instmem_) {
    instmem_->stop();
    instmem_.reset();
  }
  flush_page_.release();
  if (sensor_) nvk_therm_fini(bar0);
  sensor_ = false;
  // 15.8 step 5: ELCG back to RUN before the MC leaves are disarmed.
  if (elcg_engines_ != 0) {
    nvk_elcg_disable(bar0, elcg_engines_);
    elcg_engines_ = 0;
  }
  if (touched_) {
    nvk_mc_disarm(bar0);
    bar0.write32(kPmcEnable, pmc_enable_before_);
    touched_ = false;
  }
  pending_count_ = 0;
  pending_bars_ = 0;
  pending_ctxsw_ = false;
  gpio_seen_ = NvKeplerGpioIntr{};
  running_ = false;
}

void NvKeplerDevice::stop() {
  if (!running_ && !touched_ && !instmem_) return;
  teardown();
  set_status("stopped");
}

int32_t NvKeplerDevice::temperature_millicelsius() {
  if (!running_ || !sensor_) return -1;
  const Optional<uint32_t> celsius = nvk_therm_temperature(*config_.bar0);
  if (!celsius.has_value() || celsius.value() > 1000) [[unlikely]] return -1;
  return static_cast<int32_t>(celsius.value()) * 1000;
}

NvKeplerStatus NvKeplerDevice::poll() {
  if (!running_) [[unlikely]] return S::BadState;
  NvKeplerPmcDispatch dispatch;
  const S status = nvk_pmc_dispatch(*config_.bar0, engines_, *this, config_.msi, &dispatch);
  if (dispatch.ours()) ++counters_.passes;
  return status;
}

bool NvKeplerDevice::handle(NvKeplerPmcUnit unit, uint32_t leaf) {
  (void)leaf;
  driver::IRegisterSpace& bar0 = *config_.bar0;
  S status = S::Ok;
  switch (unit) {
    case NvKeplerPmcUnit::Pfifo: {
      if (!fifo_) return false;
      NvKeplerFifoIntr r;
      status = nvk_fifo_intr(bar0, fifo_->state(), *this, &r);
      if (status != S::DeviceLost) run_recoveries();
      break;
    }
    case NvKeplerPmcUnit::Pgraph: {
      NvKeplerGrIntr r;
      status = nvk_gr_intr(bar0, topology_, true, &r);
      counters_.gr_events += r.count;
      break;
    }
    case NvKeplerPmcUnit::Ptimer: (void)nvk_timer_intr(bar0); break;
    case NvKeplerPmcUnit::Ltc: {
      NvKeplerLtcIntr r;
      status = nvk_ltc_intr(bar0, ltc_, &r);
      counters_.ltc_events += r.count;
      break;
    }
    case NvKeplerPmcUnit::Pbus: {
      NvKeplerPbusIntr r;
      status = nvk_pbus_intr(bar0, &r);
      counters_.pbus_faults += static_cast<uint32_t>(__builtin_popcount(r.faults));
      break;
    }
    case NvKeplerPmcUnit::PrivRing: {
      NvKeplerPrivRingIntr r;
      status = nvk_privring_intr(bar0, *config_.time, &r);
      counters_.priv_faults += r.count;
      break;
    }
    case NvKeplerPmcUnit::Ce0:
    case NvKeplerPmcUnit::Ce1:
    case NvKeplerPmcUnit::Ce2: {
      NvKeplerCeIntr r;
      status = nvk_ce_intr(bar0, static_cast<uint32_t>(unit) - static_cast<uint32_t>(NvKeplerPmcUnit::Ce0), &r);
      counters_.ce_launch_errors += r.launch_error;
      break;
    }
    case NvKeplerPmcUnit::Gpio: {
      NvKeplerGpioIntr r;
      status = nvk_gpio_intr(bar0, &r);
      gpio_seen_.rising |= r.rising;
      gpio_seen_.falling |= r.falling;
      gpio_seen_.aux |= r.aux;
      counters_.gpio_events += static_cast<uint32_t>(__builtin_popcount(r.rising) + __builtin_popcount(r.falling));
      counters_.aux_events += static_cast<uint32_t>(__builtin_popcount(r.aux));
      break;
    }
    default: return false;   // no handler: the dispatch masks the unit (14.1)
  }
  ++counters_.by_unit[static_cast<uint8_t>(unit)];
  if (status != S::Ok) [[unlikely]] ++counters_.errors;
  return true;
}

// 14.3 fault recovery steps 1 and 3 (step 2, the BAR rebind, comes through rebind_bar): a fault recovery raised on purpose recovers the
// channel owning that engine; any other recovers the channel of the faulting instance block; a fault with no channel is only counted.
void NvKeplerDevice::mmu_fault(const nv_memfifo::NvMemFifoMmuFault& fault) {
  ++counters_.mmu_faults;
  if (!fifo_) return;
  if (fifo_->fault_triggered(fault.engine)) {
    ++counters_.triggered_faults;
    const Optional<uint32_t> owner = fifo_->owner_of_fault_unit(fault.engine, true);
    if (owner.has_value()) queue_recovery(owner.value());
    return;
  }
  const Optional<uint32_t> channel = fifo_->channel_by_instance(fault.instance);
  if (channel.has_value()) queue_recovery(channel.value());
}
void NvKeplerDevice::rebind_bar(uint32_t bar) {
  ++counters_.bar_rebinds;
  if (bar == 1 || bar == 2) pending_bars_ |= 1u << bar;
}
bool NvKeplerDevice::software_method(uint32_t, uint32_t, uint32_t, uint32_t) { return false; }
void NvKeplerDevice::pbdma_error(uint32_t, uint32_t channel, uint32_t, uint32_t, bool fatal) {
  ++counters_.pbdma_errors;
  counters_.fatal_pbdma_errors += fatal;
  if (fatal) queue_recovery(channel);   // 15.7: the fatal bits break the channel
}
void NvKeplerDevice::ctxsw_timeout() {
  ++counters_.ctxsw_timeouts;
  pending_ctxsw_ = true;
}

void NvKeplerDevice::queue_recovery(uint32_t channel) {
  for (uint32_t i = 0; i < pending_count_; ++i) {
    if (pending_recoveries_[i] == channel) return;
  }
  if (pending_count_ == kMaxPendingRecoveries || channel > 0xffff) [[unlikely]] {
    ++counters_.recoveries_dropped;   // (its next fault queues it again)
    return;
  }
  pending_recoveries_[pending_count_++] = static_cast<uint16_t>(channel);
}

void NvKeplerDevice::run_recoveries() {
  for (uint32_t bar = 1; bar <= 2; ++bar) {
    if ((pending_bars_ & (1u << bar)) == 0 || !instmem_) continue;
    if (instmem_->rebind(bar) != S::Ok) [[unlikely]] ++counters_.bar_rebind_failures;
  }
  pending_bars_ = 0;
  if (pending_ctxsw_ && fifo_) {
    NvKeplerCtxswRecovery r;
    if (fifo_->recover_ctxsw_timeout(&r) == S::Ok) {
      counters_.ctxsw_recoveries += r.triggered != 0;
    } else {
      ++counters_.recovery_failures;
    }
  }
  pending_ctxsw_ = false;
  bool gr_reset = false;
  for (uint32_t i = 0; i < pending_count_ && fifo_; ++i) {
    const uint32_t channel = pending_recoveries_[i];
    if (fifo_->faulted(channel)) continue;   // already taken with its TSG in this pass
    NvKeplerRecovery r;
    const S status = fifo_->recover_channel(channel, true, &r);
    if (status == S::BadArgument) continue;   // the channel was destroyed meanwhile
    counters_.engine_resets += static_cast<uint32_t>(__builtin_popcount(r.reset_engines));
    gr_reset = gr_reset || (r.reset_engines & (1u << static_cast<uint32_t>(NvKeplerEngineKind::Gr))) != 0;
    if (status == S::Ok) {
      ++counters_.recoveries;
    } else {
      ++counters_.recovery_failures;
    }
  }
  pending_count_ = 0;
  if (gr_reset) restart_graphics();
}

// After a PGRAPH reset (15.6: the unit's state is gone): the init of 7.5 steps 1-23 again with the same configuration, then the context
// firmware restarted, keeping the golden image (its size cannot change with the same firmware).
void NvKeplerDevice::restart_graphics() {
  S status = nvk_gr_init(*config_.bar0, *config_.time, identity_.chip, topology_, gr_init_);
  if (status == S::Ok && gr_ && firmware_) status = gr_->start(*firmware_);
  if (status != S::Ok) [[unlikely]] {
    ++counters_.errors;
    set_status("running, PGRAPH lost after recovery: ", nv_kepler_status_name(status));
    return;
  }
  ++counters_.gr_restarts;
}
void NvKeplerDevice::runlist_event(uint32_t) { ++counters_.runlist_events; }
void NvKeplerDevice::non_stall() { ++counters_.non_stall; }

}  // namespace hardware::nv_kepler
