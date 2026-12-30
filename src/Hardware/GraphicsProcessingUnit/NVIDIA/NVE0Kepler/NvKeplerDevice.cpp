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
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerRegisters.hpp"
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
constexpr uint32_t kNvKeplerPmuIrqMaskClear = 0x10a014;   // 15.8 step 2: PMU falcon IRQMCLR
constexpr uint32_t kNvKeplerPmuIrqSuspendMask = 0x60;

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
  if (running_ || suspended_) [[unlikely]] return S::BadState;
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
  // 7.2 step 1 and 3: the image and its tables. Only a lost device or no memory ends the start here; a board without an image is
  // judged by the posted test below.
  vbios_ = UniquePointer<NvKeplerVbios>::make(*config_.allocator, *config_.allocator);
  if (!vbios_) [[unlikely]] return fail("VBIOS", S::OutOfMemory);
  nv_vbios::NvVbiosPciIds ids;
  ids.vendor = 0x10de;
  ids.device = config_.pci_device;
  ids.subsystem_vendor = config_.subsystem_vendor;
  ids.subsystem_device = config_.subsystem_device;
  vbios_status_ = vbios_->load(bar0, identity_.chip, identity_.crystal_khz, ids, config_.vbios);
  if (vbios_status_ == S::DeviceLost || vbios_status_ == S::OutOfMemory) [[unlikely]] return fail("VBIOS", vbios_status_);
  vbios_source_ = vbios_->source();
  memory_type_ = vbios_->memory_type();
  status = devinit_and_units();
  if (status != S::Ok) [[unlikely]] return status;
  status = memory();
  if (status != S::Ok) [[unlikely]] return status;
  status = graphics();
  if (status != S::Ok) [[unlikely]] return status;
  elcg_on();
  // 15.2: the sensor (a board without the sensor fuse reports no temperature, which is not a failure of the device).
  sensor_ = nvk_therm_sensor_init(bar0, time) == S::Ok;
  // 15.1 and 15.2: the domain PLL limits and the voltage regulator from the VBIOS (a board without them keeps its boot level).
  nvk_clk_pll_limits(*vbios_, &pll_limits_);
  volt_.reset();
  if (nvk_volt_config(*vbios_, ids, &volt_config_) == S::Ok) volt_.emplace(bar0, volt_config_);
  // 8.3 and 8.4: the PMU with the owner's program, the video falcons with NVIDIA's firmware (each optional).
  status = auxiliary_on();
  if (status != S::Ok) [[unlikely]] return fail("PMU and video", status);
  // Section 12, last: the display reads the VBIOS's lit heads and takes them over.
  status = display_on();
  if (status != S::Ok) [[unlikely]] return fail("display", status);
  if (graphics_contexts()) set_status("running");
  return S::Ok;
}

NvKeplerStatus NvKeplerDevice::display_on() {
  display_step_ = NvKeplerDisplayStep::None;
  display_status_ = S::Unsupported;
  if (!config_.display || !instmem_) return S::Ok;
  display_status_ = S::NoFirmware;
  if (!vbios_ || !vbios_->loaded()) return S::Ok;   // the outputs, GPIOs and scripts are the VBIOS's (DisplayEvo.md 8)
  if (!display_bios_) {
    display_bios_ = UniquePointer<NvKeplerDisplayBios>::make(*config_.allocator, identity_.chip, *config_.bar0, *config_.time, *vbios_);
    if (!display_bios_) [[unlikely]] return S::OutOfMemory;
  }
  display_status_ = S::Unsupported;
  if (display_bios_->dcb_output_count() == 0) return S::Ok;   // no outputs: a board without a display (or a DCB this unit cannot read)
  if (!display_memory_) display_memory_ = UniquePointer<NvKeplerInstmemDisplayMemory>::make(*config_.allocator, *instmem_);
  if (!display_memory_) [[unlikely]] return S::OutOfMemory;
  NvKeplerDisplayConfig dc;
  dc.allocator = config_.allocator;
  dc.bar0 = config_.bar0;
  dc.time = config_.time;
  dc.memory = display_memory_.get();
  dc.bios = display_bios_.get();
  dc.chipset = identity_.chip.chipset;
  dc.vram_bytes = vram_.size;
  // The scanout area: from the start of the first heap up to the tag RAM (the instance heap and the tag RAM sit at its top).
  dc.scanout_vram = vram_.heaps[0].start;
  dc.scanout_limit = tag_address_;
  dc.name = name_;
  if (!display_) display_ = UniquePointer<NvKeplerDisplay>::make(*config_.allocator, dc);
  if (!display_) [[unlikely]] return S::OutOfMemory;
  display_status_ = display_->start();
  display_step_ = display_->step();
  if (display_status_ == S::DeviceLost) [[unlikely]] return S::DeviceLost;
  if (display_status_ != S::Ok) [[unlikely]] return S::Ok;   // the GPU runs without its display; display_status() says why
  // 14.1: PDISP is handled from here on.
  (void)config_.bar0->update32(reg::kPmcIntrMask0, kNvKeplerPmcPdisp, kNvKeplerPmcPdisp);
  return S::Ok;
}

void NvKeplerDevice::display_off() {
  if (display_ && display_->running()) {
    if (touched_) (void)config_.bar0->update32(reg::kPmcIntrMask0, kNvKeplerPmcPdisp, 0);
    display_->stop();
  }
  display_.reset();
  display_memory_.reset();
  display_bios_.reset();
}

NvKeplerStatus NvKeplerDevice::auxiliary_on() {
  driver::IRegisterSpace& bar0 = *config_.bar0;
  uint32_t enable = 0;
  // 8.3: only with a program (F1: none exists for Kepler today).
  pmu_status_ = S::NoFirmware;
  if (!config_.pmu_code.empty()) {
    if (!pmu_) pmu_ = UniquePointer<NvKeplerPmuEngine>::make(*config_.allocator, bar0, *config_.time, identity_.chip);
    if (!pmu_) [[unlikely]] return S::OutOfMemory;
    pmu_status_ = pmu_->start(config_.pmu_code, config_.pmu_data);
    if (pmu_status_ == S::DeviceLost) [[unlikely]] return S::DeviceLost;
    if (pmu_status_ == S::Ok) enable |= kNvKeplerPmcPmu;
  }
  // 7.9 and 8.4: each video engine PTOP lists, with its PTOP reset bit; a missing firmware leaves that engine off.
  static constexpr NvKeplerEngineKind kKinds[kNvKeplerVideoEngines] = {NvKeplerEngineKind::Msvld, NvKeplerEngineKind::Mspdec,
                                                                       NvKeplerEngineKind::Msppp};
  for (uint32_t i = 0; i < kNvKeplerVideoEngines; ++i) {
    const NvKeplerEngineKind kind = kKinds[i];
    video_missing_[i][0] = '\0';
    if (!engines_[kind].present || !instmem_) {
      video_status_[i] = S::Unsupported;
      continue;
    }
    if (!video_[i]) {
      video_[i] = UniquePointer<NvKeplerVideo>::make(*config_.allocator, *config_.allocator, bar0, *config_.time, identity_.chip,
                                                     static_cast<NvKeplerVideoEngine>(i));
    }
    if (!video_[i]) [[unlikely]] return S::OutOfMemory;
    video_status_[i] = video_[i]->start(config_.firmware, *instmem_, engines_.reset_bit(kind));
    uint32_t at = 0;
    (void)append(video_missing_[i], sizeof(video_missing_[i]), &at, video_[i]->missing());
    if (video_status_[i] == S::DeviceLost) [[unlikely]] return S::DeviceLost;
    if (video_status_[i] == S::Ok) enable |= engines_.interrupt_bit(kind);
  }
  // 14.1: the sources now handled.
  if (enable != 0) (void)bar0.update32(reg::kPmcIntrMask0, enable, enable);
  return S::Ok;
}

void NvKeplerDevice::auxiliary_off() {
  driver::IRegisterSpace& bar0 = *config_.bar0;
  uint32_t disable = 0;
  static constexpr NvKeplerEngineKind kKinds[kNvKeplerVideoEngines] = {NvKeplerEngineKind::Msvld, NvKeplerEngineKind::Mspdec,
                                                                       NvKeplerEngineKind::Msppp};
  for (uint32_t i = 0; i < kNvKeplerVideoEngines; ++i) {
    if (!video_[i]) continue;
    if (video_[i]->started()) disable |= engines_.interrupt_bit(kKinds[i]);
    video_[i]->stop();   // 8.4 shutdown; the bootstrap copy given back while instance memory still runs
    video_[i].reset();
  }
  if (pmu_) {
    if (pmu_->started()) disable |= kNvKeplerPmcPmu;
    pmu_->stop();        // 8.3: 0x10a014 = 0x60
    pmu_.reset();
  }
  if (disable != 0 && touched_) (void)bar0.update32(reg::kPmcIntrMask0, disable, 0);
}

NvKeplerStatus NvKeplerDevice::devinit_and_units() {
  driver::IRegisterSpace& bar0 = *config_.bar0;
  driver::ITimeSource& time = *config_.time;
  // 7.2 step 2: devinit when the posted test says so, or after a suspend when there is an image to run (header).
  const bool force = config_.resumed && vbios_->loaded() &&
                     nv_vbios::resume_action(identity_.chip.chipset, nv_vbios::NvVbiosSleep::Suspend) == nv_vbios::NvVbiosResumeAction::Post;
  S status = nvk_devinit(identity_.chip, bar0, time, *vbios_, force, &devinit_);
  if (status == S::DeviceLost) [[unlikely]] return fail("devinit", status);
  if (status != S::Ok) [[unlikely]] {
    // "devinit: no VBIOS image: no firmware", "devinit: boot scripts: bad firmware" ...
    char step[48] = "devinit: ";
    uint32_t at = 9;
    (void)append(step, sizeof(step), &at, nvk_devinit_step_name(devinit_.step));
    return fail(step, status);
  }
  // 7.3.
  nvk_privring_init(bar0);
  NvKeplerPcieInit pcie;
  status = nvk_pcie_init(bar0, &pcie);
  if (status != S::Ok) [[unlikely]] return fail("PCIe", status);
  (void)nvk_pci_init(bar0);
  status = nvk_ptop_read(bar0, identity_.chip, &engines_);
  if (status != S::Ok) [[unlikely]] return fail("PTOP", status);
  if (!touched_) pmc_enable_before_ = bar0.read32(kPmcEnable);   // (a resume keeps what the first start found)
  touched_ = true;
  status = nvk_mc_init(bar0, nvk_pmc_sources(engines_, kNvKeplerHandledUnits), 0);
  if (status != S::Ok) [[unlikely]] return fail("MC", status);
  nvk_pbus_init(bar0);
  // 7.4 step 1: PTIMER in nanoseconds, from the host's clock.
  status = nvk_timer_init(bar0, identity_.crystal_khz, time.now_us() * 1000);
  if (status != S::Ok) [[unlikely]] return fail("PTIMER", status);
  return S::Ok;
}

void NvKeplerDevice::elcg_on() {
  // 15.5 steps 2-4 (BLCG, step 1, was applied by the FB and PGRAPH init): ELCG on each engine PTOP lists.
  if (!config_.clock_gating) return;
  static constexpr struct { NvKeplerEngineKind kind; uint32_t gate; } kGates[] = {
      {NvKeplerEngineKind::Gr, kGateGr},       {NvKeplerEngineKind::Mspdec, kGateMspdec}, {NvKeplerEngineKind::Msppp, kGateMsppp},
      {NvKeplerEngineKind::Msvld, kGateMsvld}, {NvKeplerEngineKind::Ce0, kGateCe0},       {NvKeplerEngineKind::Ce1, kGateCe1},
      {NvKeplerEngineKind::Msenc, kGateMsenc}, {NvKeplerEngineKind::Ce2, kGateCe2},
  };
  uint32_t gated = 0;
  for (const auto& g : kGates) gated |= engines_[g.kind].present ? g.gate : 0u;
  nvk_elcg_enable(*config_.bar0, gated);
  elcg_engines_ = gated;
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
  // 7.4 step 3.1, with the image (a posted board without one had its RAM initialised by its firmware).
  ram_init_ = NvKeplerRamInitReport{};
  if (vbios_ && vbios_->loaded()) {
    status = nvk_ram_init(chip, bar0, time, *vbios_, &ram_init_);
    if (status != S::Ok) [[unlikely]] return fail("RAM init", status);
  }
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
  heap_bytes_ = heap_bytes;
  status = nvk_ltc_counts(bar0, &ltc_);
  if (status != S::Ok) [[unlikely]] return fail("LTC", status);
  const uint32_t mmu = bar0.read32(0x100c80);
  if (mmu == 0xffffffffu) [[unlikely]] return fail("LTC", S::DeviceLost);
  const Optional<NvKeplerTagRam> tag_ram = nvk_ltc_tag_ram(vram_.size, ltc_.ltcs, (mmu & kSixteenTagBits) != 0);
  if (!tag_ram.has_value() || tag_ram.value().bytes + 0x1000 > heap_address_ - heap.start) [[unlikely]] return fail("tag RAM", S::OutOfMemory);
  tag_ram_ = tag_ram.value();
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

// ---- Suspend and resume (15.8) ----

NvKeplerStatus NvKeplerDevice::engines_idle() {
  driver::IRegisterSpace& bar0 = *config_.bar0;
  driver::ITimeSource& time = *config_.time;
  // nvgpu's step 1: every engine of PTOP with an engine id idle in ENGINE_STATUS (table 5.4a), 2 s in all.
  bool lost = false;
  const bool idle = driver::IRegisterSpace::poll(time, 2000000, kNvKeplerPollIntervalUs, [&] {
    for (const NvKeplerEngine& e : engines_.engine) {
      if (!e.present || !e.has_engine_id) continue;
      const Optional<uint32_t> raw = nvk_engine_status_read(bar0, e.engine_id);
      if (!raw.has_value()) [[unlikely]] {
        lost = true;
        return true;
      }
      if (nvk_engine_status_decode(raw.value(), false).busy) return false;
    }
    return true;
  });
  if (lost) [[unlikely]] return S::DeviceLost;
  if (!idle) [[unlikely]] return S::Timeout;
  // And PGRAPH empty (7.7).
  return nvk_gr_wait_idle(bar0, time, gr_init_.gr_engine);
}

NvKeplerStatus NvKeplerDevice::abandon_suspend(const char* step, NvKeplerStatus status, bool fifo_parked, bool gr_released) {
  driver::IRegisterSpace& bar0 = *config_.bar0;
  // "If any unit fails, the units already stopped are initialised again and the suspend is abandoned."
  if (fifo_parked) (void)fifo_->resume();
  if (gr_released && gr_ && firmware_) (void)gr_->start(*firmware_);
  sensor_ = nvk_therm_sensor_init(bar0, *config_.time) == S::Ok;
  (void)display_on();   // (display_status() reports how that went)
  nvk_mc_rearm(bar0);
  char text[64] = "suspend abandoned: ";
  uint32_t at = 19;
  (void)append(text, sizeof(text), &at, step);
  set_status(text, ": ", nv_kepler_status_name(status));
  return status;
}

NvKeplerStatus NvKeplerDevice::suspend(NvKeplerSuspendReport* out) {
  NvKeplerSuspendReport local;
  NvKeplerSuspendReport& report = out ? *out : local;
  report = NvKeplerSuspendReport{};
  if (!running_ || !instmem_ || !fifo_) [[unlikely]] return S::BadState;
  driver::IRegisterSpace& bar0 = *config_.bar0;
  S status = engines_idle();
  if (status != S::Ok) [[unlikely]] {
    set_status("suspend abandoned: engines busy: ", nv_kepler_status_name(status));
    return status;
  }
  for (uint32_t i = 0; i < sizeof(resume_status_); ++i) resume_status_[i] = status_[i];
  // Step 1: no interrupt handler runs from here on; the FIFO's channels stopped (nvgpu's step 2), PGRAPH's falcons released. The display
  // is stopped first (its objects live in the instance memory saved below) and brought up again from the VBIOS state at resume.
  nvk_mc_disarm(bar0);
  display_off();
  status = fifo_->suspend(&report.fifo);
  if (status != S::Ok) [[unlikely]] return abandon_suspend("channels", status, false, false);
  const bool gr_was_ready = gr_ && gr_->ready();
  if (gr_) {
    status = gr_->suspend();
    if (status != S::Ok) [[unlikely]] return abandon_suspend("PGRAPH", status, true, gr_was_ready);
  }
  // The video falcons shut down (8.4) and the PMU stopped (8.3); both start again at resume.
  auxiliary_off();
  // Step 2: PMU interrupts masked; the PTHERM shutdown writes.
  bar0.write32(kNvKeplerPmuIrqMaskClear, kNvKeplerPmuIrqSuspendMask);
  if (sensor_) nvk_therm_fini(bar0);
  sensor_ = false;
  // Step 3: instance memory, without the PGRAPH global buffers ("contents lost on suspend").
  NvKeplerObject discard[3];
  uint32_t discarded = 0;
  if (gr_) {
    const NvKeplerObject* buffers[] = {&gr_->pagepool(), &gr_->bundle(), &gr_->attrib()};
    for (const NvKeplerObject* object : buffers) {
      if (object->valid()) discard[discarded++] = *object;
    }
  }
  status = instmem_->suspend(ArrayView<const NvKeplerObject>(discard, discarded));
  if (status != S::Ok) [[unlikely]] {
    (void)auxiliary_on();
    return abandon_suspend("instance memory", status, true, gr_was_ready);
  }
  report.saved_bytes = instmem_->saved_bytes();
  report.discarded = discarded;
  // Step 4: the next start runs the VBIOS scripts again.
  config_.resumed = true;
  // Step 5: ELCG back to RUN, both leaves disarmed.
  if (elcg_engines_ != 0) nvk_elcg_disable(bar0, elcg_engines_);
  elcg_engines_ = 0;
  nvk_mc_disarm(bar0);
  pending_count_ = 0;
  pending_bars_ = 0;
  pending_ctxsw_ = false;
  running_ = false;
  suspended_ = true;
  set_status("suspended");
  return S::Ok;
}

NvKeplerStatus NvKeplerDevice::resume_memory() {
  driver::IRegisterSpace& bar0 = *config_.bar0;
  driver::ITimeSource& time = *config_.time;
  const NvKeplerChip& chip = identity_.chip;
  // 7.4 step 2: the same VRAM, so that every object keeps its address.
  nv_memfifo::NvMemFifoVram vram;
  S status = nvk_vram_detect(bar0, chip, &vram);
  if (status != S::Ok) [[unlikely]] return fail("resume: VRAM", status);
  if (vram.size != vram_.size) [[unlikely]] return fail("resume: VRAM", S::BadState);
  // 7.4 step 3: the RAM init and the FB init with the same flush page.
  ram_init_ = NvKeplerRamInitReport{};
  if (vbios_ && vbios_->loaded()) {
    status = nvk_ram_init(chip, bar0, time, *vbios_, &ram_init_);
    if (status != S::Ok) [[unlikely]] return fail("resume: RAM init", status);
  }
  NvKeplerFbConfig fb;
  fb.flush_page = flush_page_.bus();
  fb.clock_gating = config_.clock_gating;
  fb.big_page_64k = false;
  status = nvk_fb_init(bar0, chip, fb);
  if (status != S::Ok) [[unlikely]] return fail("resume: FB", status);
  // 7.4 step 4: the same LTCs, the tag RAM where it was, every tag cleared (what they described was lost with the VRAM).
  NvKeplerLtcCounts ltc;
  status = nvk_ltc_counts(bar0, &ltc);
  if (status != S::Ok) [[unlikely]] return fail("resume: LTC", status);
  if (ltc.ltcs != ltc_.ltcs || ltc.slices != ltc_.slices) [[unlikely]] return fail("resume: LTC", S::BadState);
  const uint32_t mmu = bar0.read32(0x100c80);
  if (mmu == 0xffffffffu) [[unlikely]] return fail("resume: LTC", S::DeviceLost);
  const Optional<uint32_t> tag_base = nvk_ltc_tag_base(tag_address_, tag_ram_);
  if (!tag_base.has_value() || tag_ram_.tags == 0) [[unlikely]] return fail("resume: tag RAM", S::BadState);
  nvk_ltc_init(bar0, ltc_, tag_base.value(), (mmu & kBigPage64k) == 0);
  status = nvk_ltc_cbc_clear(bar0, time, ltc_, 0, tag_ram_.tags - 1);
  if (status != S::Ok) [[unlikely]] return fail("resume: tag RAM", status);
  // 7.4 step 5 from the saved copy, then 7.8 with the channels back.
  status = instmem_->resume();
  if (status != S::Ok) [[unlikely]] return fail("resume: instance memory", status);
  status = fifo_->resume();
  if (status != S::Ok) [[unlikely]] return fail("resume: PFIFO", status);
  return S::Ok;
}

NvKeplerStatus NvKeplerDevice::resume_graphics() {
  driver::IRegisterSpace& bar0 = *config_.bar0;
  driver::ITimeSource& time = *config_.time;
  const NvKeplerChip& chip = identity_.chip;
  NvKeplerPgob pgob;
  S status = nvk_pgob_disable(bar0, time, chip, &pgob);
  if (status != S::Ok) [[unlikely]] return fail("resume: PGOB", status);
  NvKeplerGrTopology topology;
  status = nvk_gr_topology(bar0, chip, &topology);
  if (status != S::Ok) [[unlikely]] return fail("resume: PGRAPH units", status);
  if (topology.gpcs != topology_.gpcs || topology.tpc_total != topology_.tpc_total || topology.rops != topology_.rops) [[unlikely]] {
    return fail("resume: PGRAPH units", S::BadState);
  }
  // 7.5 steps 1-23 in full, with the MMU scratch pages kept.
  status = nvk_gr_init(bar0, time, chip, topology_, gr_init_);
  if (status != S::Ok) [[unlikely]] return fail("resume: PGRAPH init", status);
  // Step 24: the firmware again; the golden image and the global buffers are kept.
  if (gr_ && firmware_) {
    status = gr_->start(*firmware_);
    if (status == S::OutOfMemory || status == S::DeviceLost) [[unlikely]] return fail("resume: PGRAPH contexts", status);
    if (status != S::Ok) [[unlikely]] {
      set_status("running, PGRAPH without contexts: FECS ", nv_kepler_status_name(status));
      for (uint32_t i = 0; i < sizeof(resume_status_); ++i) resume_status_[i] = status_[i];
    }
  }
  return S::Ok;
}

NvKeplerStatus NvKeplerDevice::resume() {
  if (!suspended_) [[unlikely]] return S::BadState;
  driver::IRegisterSpace& bar0 = *config_.bar0;
  // 7.1: the same chip.
  NvKeplerIdentity identity;
  S status = nvk_identify(bar0, &identity);
  if (status != S::Ok) [[unlikely]] return fail("resume: identify", status);
  if (identity.chip.chipset != identity_.chip.chipset) [[unlikely]] return fail("resume: identify", S::BadState);
  identity_.crystal_khz = identity.crystal_khz;
  // 7.2 (devinit forced: config_.resumed was set at suspend) and 7.3, 7.4 step 1.
  config_.resumed = true;
  status = devinit_and_units();
  if (status != S::Ok) [[unlikely]] return status;
  status = resume_memory();
  if (status != S::Ok) [[unlikely]] return status;
  status = resume_graphics();
  if (status != S::Ok) [[unlikely]] return status;
  elcg_on();
  sensor_ = nvk_therm_sensor_init(bar0, *config_.time) == S::Ok;
  status = auxiliary_on();
  if (status != S::Ok) [[unlikely]] return fail("resume: PMU and video", status);
  status = display_on();
  if (status != S::Ok) [[unlikely]] return fail("resume: display", status);
  suspended_ = false;
  running_ = true;
  if (graphics_contexts()) {
    set_status("running");
  } else {
    for (uint32_t i = 0; i < sizeof(status_); ++i) status_[i] = resume_status_[i];
  }
  return S::Ok;
}

void NvKeplerDevice::teardown() {
  if (teardown_hook_ != nullptr) teardown_hook_(teardown_context_);
  driver::IRegisterSpace& bar0 = *config_.bar0;
  display_off();
  auxiliary_off();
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
  volt_.reset();
  volt_config_ = NvKeplerVoltConfig{};
  pll_limits_ = NvKeplerPllLimitSet{};
  vbios_.reset();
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
  suspended_ = false;
}

void NvKeplerDevice::stop() {
  if (!running_ && !touched_ && !instmem_) return;
  teardown();
  set_status("stopped");
}

Optional<uint64_t> NvKeplerDevice::gpu_time_ns() {
  if (!running_) [[unlikely]] return Optional<uint64_t>();
  return nvk_timer_read(*config_.bar0);
}

NvKeplerStatus NvKeplerDevice::clock_khz(NvKeplerClockDomain domain, uint32_t* khz) {
  if (!running_) [[unlikely]] return S::BadState;
  return nvk_clk_read(*config_.bar0, identity_.crystal_khz, domain, khz);
}

NvKeplerStatus NvKeplerDevice::voltage_uv(uint32_t* uv) {
  if (!running_) [[unlikely]] return S::BadState;
  if (!volt_) [[unlikely]] return S::Unsupported;
  return volt_->get(uv);
}

NvKeplerStatus NvKeplerDevice::set_performance_level(uint32_t perf_index, NvKeplerLevelChange* out) {
  NvKeplerLevelChange local;
  NvKeplerLevelChange& change = out ? *out : local;
  change = NvKeplerLevelChange{};
  change.perf_index = perf_index;
  if (!running_ || !vbios_) [[unlikely]] return S::BadState;
  if (!vbios_->loaded() || vbios_->perf_pointers().perf == 0) [[unlikely]] return S::NoFirmware;
  driver::IRegisterSpace& bar0 = *config_.bar0;
  driver::ITimeSource& time = *config_.time;
  namespace vb = nv_vbios;
  using T = vb::NvVbiosTableStatus;
  const vb::NvVbiosRom& rom = vbios_->rom();
  const vb::NvVbiosPerfPointers& pointers = vbios_->perf_pointers();

  // The P-state: the perf entry, its domains clamped by the boost table (VideoBios PerfTables 2).
  vb::NvVbiosPerfHeader perf;
  T t = vb::parse_perf_header(rom, pointers.perf, pointers.perf_is_bmp, &perf);
  if (t != T::Ok) [[unlikely]] return t == T::Absent ? S::NoFirmware : S::BadFirmware;
  vb::NvVbiosBoostHeader boost;
  const bool has_boost = pointers.boost != 0 && vb::parse_boost_header(rom, pointers.boost, &boost) == T::Ok;
  vb::NvVbiosVmapTable vmap;
  const bool has_vmap = pointers.vmap != 0 && vb::parse_vmap_table(rom, pointers.vmap, &vmap) == T::Ok;
  vb::NvVbiosPstateInputs inputs;
  inputs.perf = &perf;
  inputs.chipset = identity_.chip.chipset;
  inputs.core_domains = vb::core_domain_mask(identity_.chip.chipset);
  inputs.boost = has_boost ? &boost : nullptr;
  inputs.vmap = has_vmap ? &vmap : nullptr;
  vb::NvVbiosPstate pstate;
  t = vb::build_pstate(rom, inputs, perf_index, &pstate);
  if (t == T::Absent) [[unlikely]] return S::BadArgument;
  if (t != T::Ok) [[unlikely]] return S::BadFirmware;
  change.pstate = pstate.entry.pstate;
  S status = nvk_clk_level_from_pstate(pstate, change.khz, &change.memory_wanted_khz);
  if (status != S::Ok) [[unlikely]] return status;

  // The level's voltage (vmap with the speedo and the temperature), checked against the regulator before anything is written.
  if (pstate.entry.has_voltage) {
    change.voltage = true;
    if (!volt_ || !volt_->can_set()) [[unlikely]] return S::Unsupported;
    const Optional<uint32_t> speedo = nvk_speedo(bar0);
    if (!speedo.has_value()) [[unlikely]] return S::DeviceLost;
    const Optional<uint32_t> celsius = sensor_ ? nvk_therm_temperature(bar0) : Optional<uint32_t>();
    const int32_t temperature = celsius.has_value() && celsius.value() < 1000 ? static_cast<int32_t>(celsius.value()) : 0;
    t = vb::vmap_voltage(rom, has_vmap ? &vmap : nullptr, pstate.entry.voltage_id, static_cast<int32_t>(speedo.value()), temperature,
                         &change.voltage_uv);
    if (t != T::Ok) [[unlikely]] return S::BadFirmware;
    status = volt_->get(&change.voltage_before_uv);
    if (status != S::Ok) [[unlikely]] return status;
  }
  // The settings of every domain, computed before anything is written.
  status = nvk_clk_calc_level(bar0, identity_.crystal_khz, change.khz, pll_limits_, &change.level);
  if (status != S::Ok) [[unlikely]] return status;

  // 15.1: raise the voltage first, then (memory reclock: kept, K3) the domain clocks, then lower the voltage.
  if (change.voltage && change.voltage_uv > change.voltage_before_uv) {
    status = volt_->set(change.voltage_uv, &change.voltage_set_uv);
    if (status != S::Ok) [[unlikely]] return status;
  }
  status = nvk_clk_read(bar0, identity_.crystal_khz, NvKeplerClockDomain::Mem, &change.memory_khz);
  if (status != S::Ok) [[unlikely]] return status;
  status = nvk_clk_program(bar0, time, change.level);
  if (status != S::Ok) [[unlikely]] return status;
  if (change.voltage && change.voltage_uv < change.voltage_before_uv) {
    status = volt_->set(change.voltage_uv, &change.voltage_set_uv);
    if (status != S::Ok) [[unlikely]] return status;
  }
  // 15.1a: the level's PCIe speed.
  NvKeplerPcieSpeed speed = NvKeplerPcieSpeed::Unknown;
  switch (pstate.entry.pcie) {
    case vb::NvVbiosPcieSpeed::Gen1: speed = NvKeplerPcieSpeed::Gen1; break;
    case vb::NvVbiosPcieSpeed::Gen2: speed = NvKeplerPcieSpeed::Gen2; break;
    case vb::NvVbiosPcieSpeed::Gen3: speed = NvKeplerPcieSpeed::Gen3; break;
    case vb::NvVbiosPcieSpeed::Unknown: break;
  }
  if (speed != NvKeplerPcieSpeed::Unknown) {
    change.pcie = true;
    status = nvk_pcie_set_speed(bar0, time, speed, &change.pcie_change);
    if (status != S::Ok) [[unlikely]] return status;
  }
  return S::Ok;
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
      // 12.13.2: hot plug is the display's (NvKeplerGpio acknowledged the edges, so NvEvoIrq has no GPIO block of its own).
      if (display_ && display_->running()) (void)display_->gpio_edges(r);
      break;
    }
    case NvKeplerPmcUnit::Pdisp: {
      if (!display_ || !display_->running()) return false;
      (void)display_->interrupt();
      counters_.display_interrupts += 1;
      break;
    }
    case NvKeplerPmcUnit::Pmu: {
      if (!pmu()) return false;
      status = pmu_->service();
      break;
    }
    case NvKeplerPmcUnit::Msvld:
    case NvKeplerPmcUnit::Mspdec:
    case NvKeplerPmcUnit::Msppp: {
      const uint32_t i = static_cast<uint32_t>(unit) - static_cast<uint32_t>(NvKeplerPmcUnit::Msvld);
      NvKeplerVideo* engine = video(static_cast<NvKeplerVideoEngine>(i));
      if (!engine) return false;
      NvKeplerVideoIntr r;
      status = engine->intr(&r);
      counters_.video_interrupts[i] += r.pending != 0;
      counters_.video_halts += r.halted;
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

NvKeplerStatus NvKeplerDevice::retire_channel(NvKeplerChannel& channel) {
  const S status = channel.destroy();
  if (status == S::Ok) return S::Ok;
  // Only a wait that ran out (preempt, runlist update, unbind) is a hang recovery can end; anything else is passed up as it is.
  if (status != S::Timeout || !running_ || !fifo_ || fifo_->suspended() || !channel.live()) [[unlikely]] return status;
  queue_recovery(channel.id());
  run_recoveries();
  return channel.destroy();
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
