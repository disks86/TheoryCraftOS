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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Device.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Pbus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Pci.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Timer.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPower.hpp"

namespace hardware::nv_nv30 {

namespace vb = nv_vbios;

namespace {

// BAR1 as the VBIOS memory-sizing routines want it: every write read back, so that it has reached VRAM before the next access.
class Bar1Framebuffer final : public vb::INvVbiosFramebuffer {
 public:
  explicit Bar1Framebuffer(driver::IRegisterSpace& bar1) : bar1_(bar1) {}
  uint32_t read32(uint32_t offset) override {
    if (offset > bar1_.length() || bar1_.length() - offset < 4) [[unlikely]] return 0;
    return bar1_.read32(offset);
  }
  void write32(uint32_t offset, uint32_t value) override {
    if (offset > bar1_.length() || bar1_.length() - offset < 4) [[unlikely]] return;
    bar1_.write32(offset, value);
    (void)bar1_.read32(offset);
  }

 private:
  driver::IRegisterSpace& bar1_;
};

constexpr uint32_t kPmcIntrEnable = 0x000140;

}  // namespace

const char* nv30_step_name(Nv30Step step) {
  switch (step) {
    case Nv30Step::None: return "none";
    case Nv30Step::Services: return "services";
    case Nv30Step::Endian: return "MMIO endian switch";
    case Nv30Step::Identify: return "identification";
    case Nv30Step::Display: return "display configuration";
    case Nv30Step::PrePost: return "pre-POST check";
    case Nv30Step::Vbios: return "VBIOS";
    case Nv30Step::Post: return "POST";
    case Nv30Step::Memory: return "memory";
    case Nv30Step::Instmem: return "instance memory";
    case Nv30Step::Objects: return "RAMHT";
    case Nv30Step::Gart: return "GART";
    case Nv30Step::Fifo: return "PFIFO";
    case Nv30Step::Graph: return "PGRAPH";
    case Nv30Step::Mpeg: return "PMPEG";
    case Nv30Step::OutOfMemory: return "out of memory";
  }
  return "?";
}

Nv30Status Nv30Device::fail(Nv30Step step, Nv30Status status) {
  failed_ = step;
  failed_status_ = status;
  tear_down();
  return status;
}

Nv30Status Nv30Device::start(const Nv30DeviceConfig& config, bool force_post) {
  if (running_) [[unlikely]] return Nv30Status::Busy;
  failed_ = Nv30Step::None;
  failed_status_ = Nv30Status::Ok;
  if (!config.allocator || !config.bar0 || !config.time || &allocator_ != config.allocator) [[unlikely]] {
    failed_ = Nv30Step::Services;
    failed_status_ = Nv30Status::BadArgument;
    return Nv30Status::BadArgument;
  }
  config_ = config;
  const Nv30Status status = bring_up(force_post);
  if (status != Nv30Status::Ok) [[unlikely]] return status;
  running_ = true;
  suspended_ = false;
  return Nv30Status::Ok;
}

Nv30Status Nv30Device::bring_up(bool force_post) {
  driver::IRegisterSpace& bar0 = *config_.bar0;
  driver::ITimeSource& time = *config_.time;

  // Steps 2-3.
  Nv30Status s = nv30_set_endianness(bar0, config_.host_big_endian, &endian_);
  if (s != Nv30Status::Ok) [[unlikely]] return fail(Nv30Step::Endian, s);
  s = nv30_identify(bar0, &identity_);
  if (s != Nv30Status::Ok) [[unlikely]] return fail(Nv30Step::Identify, s);
  const Optional<Nv30Chip> chip = nv30_describe_chip(identity_.chipset);
  if (!chip.has_value()) [[unlikely]] return fail(Nv30Step::Identify, Nv30Status::Unsupported);
  chip_ = chip.value();
  const Optional<nv_evo::NvEvoChip> evo = nv_evo::nv_evo_identify_chipset(identity_.chipset);
  if (!evo.has_value() || nv_evo::nv_evo_nv04_config(evo.value(), config_.pci_device, display_) != nv_evo::NvEvoStatus::Ok) [[unlikely]] {
    return fail(Nv30Step::Display, Nv30Status::Unsupported);
  }

  // Step 4, and the card's AGP state reset on an AGP board (section 4).
  nv30_pmc_init(chip_, bar0);
  if (config_.pci && nv30_agp_mode(*config_.pci, config_.function, config_.pci_device) != Nv30AgpMode::NotAgp) nv30_agp_reset(chip_, bar0);

  // Step 5.
  vga_.emplace(bar0, time, display_);
  s = nv30_pre_post_check(bar0, vga_.value(), &check_);
  if (s != Nv30Status::Ok) [[unlikely]] return fail(Nv30Step::PrePost, s);
  vga_saved_ = true;

  // Step 6. A POSTed board runs without an image (only the PLL limits fall back); one that needs a POST cannot.
  vb::NvVbiosPciIds ids;
  ids.vendor = kNv30PciVendorNvidia;
  ids.device = config_.pci_device;
  ids.subsystem_vendor = config_.subsystem_vendor;
  ids.subsystem_device = config_.subsystem_device;
  const Nv30VbiosStatus image = vbios_.load(bar0, chip_, identity_, config_.vbios, ids);
  if (image == Nv30VbiosStatus::OutOfMemory) [[unlikely]] return fail(Nv30Step::OutOfMemory, Nv30Status::OutOfMemory);
  if (image == Nv30VbiosStatus::DeviceLost) [[unlikely]] return fail(Nv30Step::Vbios, Nv30Status::NoDevice);
  Optional<Bar1Framebuffer> framebuffer;
  if (config_.bar1) framebuffer.emplace(*config_.bar1);
  const Nv30PostStatus post = nv30_post(chip_, bar0, time, vbios_, display_, framebuffer.has_value() ? &framebuffer.value() : nullptr,
                                        check_.posted, force_post, &post_report_);
  if (post != Nv30PostStatus::Ok) [[unlikely]] return fail(Nv30Step::Post, Nv30Status::Unsupported);

  // Steps 7-8.
  s = nv30_detect_memory(chip_, bar0, &memory_);
  if (s != Nv30Status::Ok) [[unlikely]] return fail(Nv30Step::Memory, s);
  (void)nv30_timer_init(chip_, bar0, identity_.crystal_khz, time.now_us() * 1000);
  (void)nv30_pbus_init(chip_, bar0);

  // Steps 9-11.
  engines_ = UniquePointer<Engines>::make(allocator_, allocator_);
  if (!engines_) [[unlikely]] return fail(Nv30Step::OutOfMemory, Nv30Status::OutOfMemory);
  Engines& e = *engines_;
  Nv30InstmemConfig instmem;
  instmem.vram_bytes = memory_.vram_bytes;
  instmem.pbus_units = nv30_read_hw_units(bar0).raw;
  instmem.aperture = chip_.has_bar2 ? config_.bar2 : nullptr;
  s = e.instmem.initialize(chip_, bar0, instmem);
  if (s != Nv30Status::Ok) [[unlikely]] return fail(Nv30Step::Instmem, s);
  s = e.objects.initialize(chip_, e.instmem);
  if (s != Nv30Status::Ok) [[unlikely]] return fail(Nv30Step::Objects, s);
  s = e.gart.initialize(chip_, e.instmem, bar0, time, config_.pcie);
  if (s != Nv30Status::Ok) [[unlikely]] return fail(Nv30Step::Gart, s);
  nv30_pfb_init(chip_, bar0);

  // Steps 12-14.
  s = e.fifo.initialize(chip_, bar0, e.instmem, e.objects);
  if (s != Nv30Status::Ok) [[unlikely]] return fail(Nv30Step::Fifo, s);
  Nv30GraphConfig graph;
  graph.bar1_bytes = config_.bar1_bytes;
  graph.partitions = memory_.partitions;
  s = e.graph.initialize(chip_, bar0, e.instmem, graph);
  if (s != Nv30Status::Ok) [[unlikely]] return fail(Nv30Step::Graph, s);
  if (chip_.has_mpeg) {
    s = e.mpeg.initialize(chip_, bar0, e.instmem, time);
    if (s != Nv30Status::Ok) [[unlikely]] return fail(Nv30Step::Mpeg, s);
    e.mpeg_ready = true;
  }

  // The on-die sensor (section 15), calibrated by the VBIOS thermal table when there is one.
  sensor_ready_ = false;
  calibration_ = vb::NvVbiosThermalSensor{};
  if (chip_.therm != Nv30ThermLayout::None) {
    if (vbios_.loaded() && vbios_.perf().thermal != 0) {
      vb::NvVbiosThermalSensor parsed;
      if (vb::parse_thermal_sensor(vbios_.rom(), vbios_.perf().thermal, &parsed) == vb::NvVbiosTableStatus::Ok) calibration_ = parsed;
    }
    Nv30OnDieSensor sensor(bar0, time, chip_);
    sensor_ready_ = sensor.setup() == Nv30Status::Ok;
  }

  // Steps 15-16: the display is not driven by this device yet (status file, I2); interrupts last.
  Nv30InterruptUnits units;
  units.fifo = &e.fifo;
  units.software = &e.software;
  units.graph = &e.graph;
  units.mpeg = e.mpeg_ready ? &e.mpeg : nullptr;
  e.interrupts.configure(chip_, bar0, units, &Nv30Device::on_interrupt, this);
  e.interrupts.install(config_.lines, config_.message, config_.pci, config_.function, config_.pci_device, config_.host_big_endian);
  e.interrupts.enable();
  return Nv30Status::Ok;
}

void Nv30Device::on_interrupt(void* context, const Nv30InterruptReport& report) {
  (void)report;
  Nv30Device* device = static_cast<Nv30Device*>(context);
  __atomic_fetch_add(&device->interrupts_seen_, 1, __ATOMIC_RELAXED);
}

void Nv30Device::tear_down() {
  driver::IRegisterSpace* bar0 = config_.bar0;
  if (engines_) {
    Engines& e = *engines_;
    e.interrupts.uninstall();                 // PMC INTR_EN 0, the line detached, the thread stopped
    if (e.fifo.ready() && e.fifo.pause(*config_.time) == Nv30Status::Ok) (void)e.fifo.resume();
    e.gart.shutdown();
    engines_ = UniquePointer<Engines>();
  }
  if (bar0) {
    bar0->write32(kPmcIntrEnable, 0);
    nv30_timer_disarm(*bar0);
  }
  if (vga_saved_ && vga_.has_value()) nv30_vga_restore(vga_.value(), check_.saved);
  vga_saved_ = false;
  vga_.reset();
  vbios_.clear();
  sensor_ready_ = false;
}

void Nv30Device::stop() {
  if (!running_ && !suspended_) return;
  tear_down();
  running_ = false;
  suspended_ = false;
}

Nv30Status Nv30Device::suspend() {
  if (suspended_) return Nv30Status::Ok;
  if (!running_ || !engines_) [[unlikely]] return Nv30Status::BadArgument;
  Engines& e = *engines_;
  driver::ITimeSource& time = *config_.time;
  // Section 15 step 4: the engines stop. PGRAPH must be idle before PFIFO is paused and its state taken away.
  if (e.graph.wait_idle(time) != Nv30Status::Ok) [[unlikely]] return Nv30Status::Busy;
  if (e.mpeg_ready && e.mpeg.suspend(time) != Nv30Status::Ok) [[unlikely]] return Nv30Status::Busy;
  if (e.fifo.pause(time) != Nv30Status::Ok) [[unlikely]] {
    (void)e.fifo.resume();
    return Nv30Status::Busy;
  }
  // Nothing of a client lives in VRAM or instance memory (header comment): the device is rebuilt at resume, so everything goes now.
  tear_down();
  running_ = false;
  suspended_ = true;
  return Nv30Status::Ok;
}

Nv30Status Nv30Device::resume() {
  if (!suspended_) return running_ ? Nv30Status::Ok : Nv30Status::BadArgument;
  suspended_ = false;
  // The VBIOS rule after a suspend: re-POST (VRAM timings and PLLs are gone), then the whole bring-up.
  const Nv30Status status = bring_up(true);
  if (status != Nv30Status::Ok) [[unlikely]] return status;
  running_ = true;
  return Nv30Status::Ok;
}

Optional<int32_t> Nv30Device::temperature_millicelsius() {
  if (!running_ || !sensor_ready_ || !calibration_.calibrated()) return {};
  Nv30OnDieSensor sensor(*config_.bar0, *config_.time, chip_);
  int32_t celsius = 0;
  if (sensor.read_celsius(calibration_, &celsius) != Nv30Status::Ok) [[unlikely]] return {};
  return celsius * 1000;
}

}  // namespace hardware::nv_nv30
