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
    case Nv30Step::Channel: return "kernel channel";
    case Nv30Step::Buffers: return "buffer manager";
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
  if (!evo.has_value() || nv_evo::nv_evo_nv04_config(evo.value(), config_.pci_device, display_config_) != nv_evo::NvEvoStatus::Ok) [[unlikely]] {
    return fail(Nv30Step::Display, Nv30Status::Unsupported);
  }

  // Step 4, and the card's AGP state reset on an AGP board (section 4).
  nv30_pmc_init(chip_, bar0);
  agp_ = config_.pci && nv30_agp_mode(*config_.pci, config_.function, config_.pci_device) != Nv30AgpMode::NotAgp;
  if (agp_) nv30_agp_reset(chip_, bar0);

  // Step 5.
  vga_.emplace(bar0, time, display_config_);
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
  const Nv30PostStatus post = nv30_post(chip_, bar0, time, vbios_, display_config_, framebuffer.has_value() ? &framebuffer.value() : nullptr,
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
  // Step 11 before step 10: the PFB step writes 0x100800 = 1 on NV41-NV4x, the register the NV41 and NV44 GARTs are enabled through
  // (section 9), so in the document's order it would switch the GART off again (status file, open gaps).
  nv30_pfb_init(chip_, bar0);
  s = e.gart.initialize(chip_, e.instmem, bar0, time, config_.pcie);
  if (s != Nv30Status::Ok) [[unlikely]] return fail(Nv30Step::Gart, s);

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

  // The kernel channel needs the handler first: the software object's bind traps to it (section 14).
  s = open_kernel_channel(e);
  if (s != Nv30Status::Ok) [[unlikely]] return fail(Nv30Step::Channel, s);
  s = start_buffers(e);
  if (s != Nv30Status::Ok) [[unlikely]] return fail(Nv30Step::Buffers, s);
  start_display(e);
  return Nv30Status::Ok;
}

void Nv30Device::start_display(Engines& e) {
  display_status_ = Nv30Status::Unsupported;
  const vb::NvVbiosDcb* dcb = vbios_.dcb();
  if (!vga_.has_value() || dcb == nullptr) return;   // no image or no DCB: nothing says which outputs the board has
  driver::IRegisterSpace& bar0 = *config_.bar0;
  driver::ITimeSource& time = *config_.time;
  vb::NvVbiosPciIds ids;
  ids.vendor = kNv30PciVendorNvidia;
  ids.device = config_.pci_device;
  ids.subsystem_vendor = config_.subsystem_vendor;
  ids.subsystem_device = config_.subsystem_device;
  display_bios_.emplace(vbios_, bar0, time, chip_, display_config_, ids);
  if (const vb::NvVbiosGpioTable* table = vbios_.gpio_table()) {
    Nv30GpioTables tables;
    tables.rom = &vbios_.rom();
    tables.dcb = dcb->header();
    tables.table = *table;
    tables.ids = ids;
    display_gpio_.emplace(bar0, tables);
  }
  Nv30DisplayBios& bios = display_bios_.value();
  Nv30DisplaySetup setup;
  setup.allocator = &allocator_;
  setup.vga = &vga_.value();
  setup.bios = &bios;
  setup.scripts = &bios;
  setup.buses = &bios;
  setup.gpio = display_gpio_.has_value() ? &display_gpio_.value() : nullptr;
  setup.chip = &chip_;
  setup.pci_device = config_.pci_device;
  setup.vram_bytes = memory_.vram_bytes;
  setup.dac_load_value = bios.dac_load_value();
  setup.tv_dac_load_value = bios.tv_dac_load_value();
  setup.dcb = bios.dcb_outputs();
  display_status_ = display_.init(setup);
  if (display_status_ != Nv30Status::Ok) [[unlikely]] {
    stop_display();
    return;
  }
  // Page flips go through the kernel channel (section 12, "Vblank and page flip"); without it the display still sets modes.
  if (e.channel.is_open()) {
    e.flip_channel.emplace(e.channel);
    if (display_.attach_channel(&e.flip_channel.value()) != Nv30Status::Ok) [[unlikely]] e.flip_channel.reset();
  }
}

void Nv30Device::stop_display() {
  display_.detach_channel();
  display_.fini();   // the heads back to the state the VBIOS left
  display_gpio_.reset();
  display_bios_.reset();
}

Nv30Status Nv30Device::open_kernel_channel(Engines& e) {
  if (!e.gart.ready()) [[unlikely]] return Nv30Status::Unsupported;
  if (!e.push.allocate(allocator_, kNv30PushBytes, kNv30PageBytes, driver::DmaZone::Below4G)) [[unlikely]] return Nv30Status::OutOfMemory;
  uint64_t pages[kNv30PushBytes / kNv30PageBytes];
  for (uint64_t i = 0; i < kNv30PushBytes / kNv30PageBytes; ++i) pages[i] = e.push.bus() + i * kNv30PageBytes;
  e.push.clean();
  const Optional<uint64_t> at = e.gart.map(ArrayView<const uint64_t>(pages));
  if (!at.has_value()) [[unlikely]] return Nv30Status::OutOfMemory;
  e.push_gart = at.value();
  e.push_mapped = true;
  Nv30ChannelSetup setup;
  setup.chip = &chip_;
  setup.bar0 = config_.bar0;
  setup.time = config_.time;
  setup.fifo = &e.fifo;
  setup.objects = &e.objects;
  setup.software = &e.software;
  setup.gart = &e.gart;
  setup.graph = &e.graph;
  setup.channel = kNv30KernelChannelId;
  setup.push = nv30_push_words(e.push);
  setup.push_offset = e.push_gart;
  setup.push_in_gart = true;
  setup.vram_bytes = memory_.vram_bytes;
  setup.clean_push = kNv30CleanPush;
  setup.big_endian = config_.host_big_endian;
  return e.channel.open(setup);
}

Nv30Status Nv30Device::start_buffers(Engines& e) {
  e.backend.emplace(e.graph, e.fifo, e.gart, e.channel, *config_.time, config_.host_big_endian);
  if (buffers_.ready()) {
    // Resume: the buffers kept their system pages; the GART ones are mapped into the new table, the VRAM ones moved back.
    buffers_.set_backend(&e.backend.value());
    restore_status_ = buffers_.restore();
    return Nv30Status::Ok;
  }
  const uint64_t vram = memory_.vram_bytes;
  const uint64_t quarter = (vram / 4) & ~(kNv30PageBytes - 1);
  Nv30BufferConfig config;
  config.chip = &chip_;
  config.backend = &e.backend.value();
  config.vram_start = kNv30FirmwareScanoutBytes < quarter ? kNv30FirmwareScanoutBytes : quarter;
  const uint64_t instance = e.instmem.bytes();
  if (instance >= vram) [[unlikely]] return Nv30Status::BadArgument;
  config.vram_end = (vram - instance) & ~(kNv30PageBytes - 1);
  config.bar1 = config_.bar1;
  const uint64_t bar1 = config_.bar1 != nullptr ? config_.bar1->length() : 0;
  config.bar1_bytes = config_.bar1_bytes < bar1 ? config_.bar1_bytes : bar1;
  config.gart_bytes = e.gart.aperture_bytes();
  restore_status_ = Nv30Status::Ok;
  return buffers_.initialize(config);
}

void Nv30Device::on_interrupt(void* context, const Nv30InterruptReport& report) {
  Nv30Device* device = static_cast<Nv30Device*>(context);
  __atomic_fetch_add(&device->interrupts_seen_, 1, __ATOMIC_RELAXED);
  // The handler's thread half; the sink is detached (interrupts.uninstall) before the display or the engines go away.
  Nv30Device::Engines* e = device->engines_.get();
  if (e == nullptr || !device->display_.initialized()) return;
  // PAGE_FLIP methods first (they write START), then the vblanks that latch it.
  uint32_t data = 0;
  const uint32_t flips = e->software.take_page_flips(kNv30KernelChannelId, &data);
  if (flips != 0) device->display_.page_flips(flips);
  for (uint32_t head = 0; head < 2; ++head) {
    if (report.vblank[head]) device->display_.vblank(head);
  }
}

void Nv30Device::tear_down() {
  driver::IRegisterSpace* bar0 = config_.bar0;
  if (engines_) {
    Engines& e = *engines_;
    display_.detach_channel();                // no flip reaches the channel that closes below
    buffers_.set_backend(nullptr);            // the buffers stay (suspend) or go with stop(); no GPU work reaches these engines again
    e.channel.close();                        // the channel stopped, its context unloaded, its objects removed
    if (e.push_mapped) (void)e.gart.unmap(e.push_gart);
    e.push_mapped = false;
    e.interrupts.uninstall();                 // PMC INTR_EN 0, the line detached, the thread stopped
    if (e.fifo.ready() && e.fifo.pause(*config_.time) == Nv30Status::Ok) (void)e.fifo.resume();
    e.gart.shutdown();
    engines_ = UniquePointer<Engines>();
  }
  if (bar0) {
    bar0->write32(kPmcIntrEnable, 0);
    nv30_timer_disarm(*bar0);
  }
  stop_display();                             // after the handler stopped; before the VGA state it uses goes
  if (vga_saved_ && vga_.has_value()) nv30_vga_restore(vga_.value(), check_.saved);
  vga_saved_ = false;
  vga_.reset();
  vbios_.clear();
  sensor_ready_ = false;
}

void Nv30Device::stop() {
  kernel::ScopedMutex guard(lock_);   // no uAPI client is inside the channel, the objects or the buffers while they go
  if (!running_ && !suspended_) return;
  tear_down();
  buffers_.shutdown();
  running_ = false;
  suspended_ = false;
}

Nv30Status Nv30Device::suspend() {
  kernel::ScopedMutex guard(lock_);   // the uAPI clients' calls finish before the engines stop, and wait for the resume
  if (suspended_) return Nv30Status::Ok;
  if (!running_ || !engines_) [[unlikely]] return Nv30Status::BadArgument;
  // A user channel lives in instance memory and PFIFO state that the resume rebuilds from nothing: it would not come back.
  if (user_channels_ != 0) [[unlikely]] return Nv30Status::Busy;
  Engines& e = *engines_;
  driver::ITimeSource& time = *config_.time;
  // Section 15 step 2: every VRAM buffer to system memory with M2MF copies (each move fenced and waited for).
  if (buffers_.ready() && buffers_.evict_all() != Nv30Status::Ok) [[unlikely]] return Nv30Status::Busy;
  // Step 3: the kernel channel goes idle.
  if (e.channel.is_open()) {
    uint32_t sequence = 0;
    if (e.channel.fence(&sequence) != Nv30Status::Ok || e.channel.wait(sequence) != Nv30Status::Ok) [[unlikely]] return Nv30Status::Busy;
  }
  // Step 4: the engines stop. PGRAPH must be idle before PFIFO is paused and its state taken away.
  if (e.graph.wait_idle(time) != Nv30Status::Ok) [[unlikely]] return Nv30Status::Busy;
  if (e.mpeg_ready && e.mpeg.suspend(time) != Nv30Status::Ok) [[unlikely]] return Nv30Status::Busy;
  if (e.fifo.pause(time) != Nv30Status::Ok) [[unlikely]] {
    (void)e.fifo.resume();
    return Nv30Status::Busy;
  }
  // The objects are rebuilt at resume (header comment), so everything goes now; the buffers stay in their system pages.
  (void)e.fifo.resume();   // the channel's stop below runs the documented sequence on a running PFIFO
  tear_down();
  buffers_.lose_gart();
  running_ = false;
  suspended_ = true;
  return Nv30Status::Ok;
}

Nv30Status Nv30Device::resume() {
  kernel::ScopedMutex guard(lock_);
  if (!suspended_) return running_ ? Nv30Status::Ok : Nv30Status::BadArgument;
  suspended_ = false;
  // The VBIOS rule after a suspend: re-POST (VRAM timings and PLLs are gone), then the whole bring-up.
  const Nv30Status status = bring_up(true);
  if (status != Nv30Status::Ok) [[unlikely]] return status;
  running_ = true;
  return Nv30Status::Ok;
}

Optional<uint32_t> Nv30Device::allocate_channel_id() {
  if (!running_) [[unlikely]] return {};
  for (uint32_t c = 1; c < kNv30Channels - 1; ++c) {
    if ((user_channels_ >> c & 1u) == 0 && chip_fifo_usable(c)) {
      user_channels_ |= 1u << c;
      return c;
    }
  }
  return {};
}

void Nv30Device::free_channel_id(uint32_t channel) {
  if (channel < kNv30Channels) user_channels_ &= ~(1u << channel);
}

bool Nv30Device::chip_fifo_usable(uint32_t channel) const { return engines_ && engines_->fifo.channel_usable(channel); }

Optional<int32_t> Nv30Device::temperature_millicelsius() {
  if (!running_ || !sensor_ready_ || !calibration_.calibrated()) return {};
  Nv30OnDieSensor sensor(*config_.bar0, *config_.time, chip_);
  int32_t celsius = 0;
  if (sensor.read_celsius(calibration_, &celsius) != Nv30Status::Ok) [[unlikely]] return {};
  return celsius * 1000;
}

}  // namespace hardware::nv_nv30
