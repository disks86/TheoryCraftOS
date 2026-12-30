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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringInstance.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspPrepare.hpp"
#include "Kernel/Thread.hpp"

namespace hardware::nv_turing {

namespace {

// Appends `text` to `buffer` at `*used`, keeping the terminating zero; what does not fit is cut.
void append(char* buffer, uint32_t capacity, uint32_t* used, const char* text) {
  for (const char* c = text; *c != '\0' && *used + 1 < capacity; ++c) buffer[(*used)++] = *c;
  buffer[*used] = '\0';
}

const char* boot_status_text(NvTuringBringUpStatus status, bool fsp) {
  switch (status) {
    case NvTuringBringUpStatus::Timeout: return fsp ? "the FSP did not finish the secure boot (7.1)" : "the GFW boot did not finish within 4 s (7.1)";
    case NvTuringBringUpStatus::Dead: return "the GPU does not answer";
    default: return "the firmware boot wait failed";
  }
}

}  // namespace

void NvTuringInstance::compose_name() {
  uint32_t used = 0;
  append(name_buffer_, sizeof(name_buffer_), &used, "NVIDIA ");
  append(name_buffer_, sizeof(name_buffer_), &used, identity_.chip->name);
  append(name_buffer_, sizeof(name_buffer_), &used, " (");
  append(name_buffer_, sizeof(name_buffer_), &used, nv_turing_family_name(identity_.chip->family));
  append(name_buffer_, sizeof(name_buffer_), &used, ")");
  name_ = name_buffer_;
}

bool NvTuringInstance::refuse(const char* text) {
  tear_down();
  status_ = text;
  return false;
}

bool NvTuringInstance::start() {
  if (running_) return true;
  return bring_up();
}

void NvTuringInstance::stop() {
  tear_down();
  status_ = "stopped";
}

bool NvTuringInstance::suspend() {
  if (!running_) return true;
  suspended_chipset_ = identity_.decoded42.chipset;
  // 15.2. When GSP-RM cannot be suspended it is unloaded instead (or reset, when it could not be brought down): resume() then boots it
  // cold.
  // The display first: it uses the host's VRAM, BAR1 and interrupt path (resume() brings it up again with the host).
  display_.reset();
  display_bios_.reset();
  // The host without GSP-RM: the kernel channels finish what they were given, then it stops (its channels do not survive: K2).
  if (host_ && host_->running()) (void)host_->suspend();
  bool keep = false;
  if (gsp_ && gsp_->running()) {
    const NvTuringGspResult suspended = gsp_->suspend();
    keep = suspended.ok() && gsp_->suspended();
    if (!keep && gsp_->running()) (void)gsp_->stop();
  }
  tear_down(keep);
  status_ = "suspended";
  return true;
}

bool NvTuringInstance::resume() {
  if (running_) return true;
  const bool ok = bring_up();
  if (ok) suspended_chipset_ = 0;
  return ok;
}

void NvTuringInstance::poll() {
  if (irq_.has_value()) irq_.value().poll();
  if (gsp_display_) gsp_display_->service();
}

// 15: function level reset, then the GPU's own boot again (7.1). MSI is programmed only later in start(), so nothing is lost here.
bool NvTuringInstance::reset_and_wait() {
  const NvTuringPciStatus reset = nv_turing_pci_function_reset(config_, *context_.services.time);
  if (reset != NvTuringPciStatus::Ok) [[unlikely]] return refuse(nv_turing_pci_status_name(reset));
  ++function_resets_;
  const NvTuringBringUpStatus boot = nv_turing_wait_firmware_boot(*identity_.chip, *bar0_, *context_.services.time);
  if (boot != NvTuringBringUpStatus::Ok) [[unlikely]] return refuse(boot_status_text(boot, identity_.chip->fsp_boot));
  return true;
}

bool NvTuringInstance::bring_up() {
  const driver::DriverServices& services = context_.services;
  if (!context_.is_pci() || services.pci == nullptr || services.time == nullptr) [[unlikely]] return refuse("pci: no PCI bus");
  config_ = NvTuringPciConfig(*services.pci, context_.pci_device.address);

  // 1. 4.1: BARs and their sizes, then decoding.
  const NvTuringPciStatus found = nv_turing_pci_find_bars(config_, &bars_);
  if (found != NvTuringPciStatus::Ok) [[unlikely]] return refuse(nv_turing_pci_status_name(found));
  if (!nv_turing_pci_enable(config_, &command_)) [[unlikely]] return refuse("pci: memory decoding or bus mastering stays off");
  command_saved_ = true;

  // 2. BAR0.
  bar0_ = driver::driver_register_space(services, bars_.bar0.base, kNvTuringBar0Bytes, bar0_storage_);
  if (bar0_ == nullptr) [[unlikely]] return refuse("pci: BAR0 not mapped");

  // 3. 1.2: which chip.
  const NvTuringIdentifyStatus identified = nv_turing_identify(*bar0_, &identity_);
  if (identified != NvTuringIdentifyStatus::Ok) [[unlikely]] return refuse(nv_turing_identify_status_name(identified));
  if (suspended_chipset_ != 0 && identity_.decoded42.chipset != suspended_chipset_) [[unlikely]]
    return refuse("resume: another chip answers than before the suspend");
  const NvTuringChip& chip = *identity_.chip;
  dma_bits_ = nv_turing_platform(chip).dma_bits;
  // The SM 7.x compiler of this chip (ShaderIsa unit, DriverArchitecture.md 4.4), made once: a resume refuses another chip (above).
  if (!backend_.has_value() && services.allocator != nullptr) {
    nv_isa::Generation generation;
    if (nv_isa::generation_for_chipset(identity_.decoded42.chipset, &generation) && generation.encoder == nv_isa::Encoder::Sm70) {
      backend_.emplace(*services.allocator, generation);
    }
  }

  // 4. 7.1: the GPU's own boot.
  const NvTuringBringUpStatus boot = nv_turing_wait_firmware_boot(chip, *bar0_, *services.time);
  if (boot != NvTuringBringUpStatus::Ok) [[unlikely]] return refuse(boot_status_text(boot, chip.fsp_boot));

  // 5. Booter chips: WPR2 left set by a previous driver needs the whole-GPU reset of 15 (GspRm.md 7.2 step 1).
  if (!chip.fsp_boot) {
    nv_gsp::NvGspPrepareStatus wpr2 = nv_gsp::nv_gsp_check_wpr2_clear(*bar0_);
    if (wpr2 == nv_gsp::NvGspPrepareStatus::Wpr2Set) {
      if (!reset_and_wait()) [[unlikely]] return false;
      wpr2 = nv_gsp::nv_gsp_check_wpr2_clear(*bar0_);
      if (wpr2 == nv_gsp::NvGspPrepareStatus::Wpr2Set) [[unlikely]] return refuse("WPR2 is still set after the function level reset");
    }
    if (wpr2 != nv_gsp::NvGspPrepareStatus::Ok) [[unlikely]] return refuse("the GPU does not answer");
  }

  // 6. 5.5, 5.6, 4.4.
  const Optional<uint64_t> vram = nv_turing_vram_bytes(chip, *bar0_);
  if (!vram.has_value()) [[unlikely]] return refuse("the VRAM size registers read nothing usable (5.5)");
  vram_bytes_ = vram.value();
  display_fused_off_ = nv_turing_display_fused_off(chip, *bar0_);
  // Checklist step 5: the table, or, where MemoryAndFifo leaves it to the firmware (its gsp_only chips: Hopper and Blackwell), the
  // engines GSP-RM reports once it runs; the list then stays empty here.
  engines_ = NvTuringEngines{};
  engines_listed_ = false;
  const Optional<nv_memfifo::NvMemFifoChip> memfifo = nv_turing_memfifo_chip(chip);
  if (!memfifo.has_value()) [[unlikely]] return refuse("MemoryAndFifo does not know this chip");
  if (!memfifo.value().gsp_only) {
    const NvTuringBringUpStatus listed = nv_turing_read_engines(chip, *bar0_, &engines_);
    if (listed == NvTuringBringUpStatus::Mismatch) [[unlikely]] return refuse("the device information table names engines the chip cannot have (4.4)");
    if (listed != NvTuringBringUpStatus::Ok) [[unlikely]] return refuse("the device information table cannot be read (4.4)");
    engines_listed_ = true;
  }

  // 7. 14.1: the interrupt path. MSI where the platform hands out message lines; otherwise the tree is polled.
  irq_.emplace(*bar0_);
  INvTuringMessageTarget* target = nullptr;
  if (services.interrupts != nullptr) {
    msi_.emplace(*services.pci, context_.pci_device.address, kernel::core_hardware_id(0));
    target = &msi_.value();
  }
  // Message or Polled: either way the interrupt path works (polled from poll()), so the result only says which.
  (void)irq_.value().start(services.interrupts, target, "nv-turing", &message_line_);

  compose_name();
  status_ = "identified";
  // 8. 7.4: GSP-RM.
  if (!start_gsp()) [[unlikely]] return false;
  // 9. Without GSP-RM: the host of 7.2.
  if (!gsp_running()) start_host();
  running_ = true;
  return true;
}

void NvTuringInstance::set_host_status(const char* step, const char* text) {
  uint32_t used = 0;
  append(host_status_buffer_, sizeof(host_status_buffer_), &used, status_);
  append(host_status_buffer_, sizeof(host_status_buffer_), &used, "; host: ");
  if (step != nullptr) {
    append(host_status_buffer_, sizeof(host_status_buffer_), &used, step);
    append(host_status_buffer_, sizeof(host_status_buffer_), &used, ": ");
  }
  append(host_status_buffer_, sizeof(host_status_buffer_), &used, text);
  status_ = host_status_buffer_;
}

void NvTuringInstance::start_host() {
  const driver::DriverServices& services = context_.services;
  const NvTuringChip& chip = *identity_.chip;
  if (chip.gsp_only() || services.allocator == nullptr || !engines_listed_ || !bars_.bar1.valid() || !bars_.bar2.valid()) return;
  // A GSP-RM boot that failed after the booter ran leaves WPR2 set: the host does not start on a GPU in that state (GspRm.md 7.2).
  if (!chip.fsp_boot && nv_gsp::nv_gsp_check_wpr2_clear(*bar0_) != nv_gsp::NvGspPrepareStatus::Ok) {
    set_host_status(nullptr, "not started: WPR2 is set");
    return;
  }
  // The boot display: a VGA-class function whose I/O decoding the firmware left on is the one its console draws on (the same test as the
  // primary-display check of the PCI layer). The host would take the framebuffer's memory controller set-up away from it.
  const bool vga = context_.pci_device.class_code == 0x03 && context_.pci_device.subclass == 0x00;
  if (vga && (command_ & 0x1u) != 0) {
    set_host_status(nullptr, "not started on the boot display (the firmware console keeps it)");
    return;
  }
  driver::IRegisterSpace* bar2 = driver::driver_register_space(services, bars_.bar2.base, bars_.bar2.bytes, bar2_storage_);
  if (bar2 == nullptr) return;   // the platform does not map the instance aperture: the probe only
  host_ = UniquePointer<NvTuringHost>::make(*services.allocator, *services.allocator);
  if (!host_) [[unlikely]] {
    set_host_status(nullptr, "out of memory");
    return;
  }
  NvTuringHostSetup setup;
  setup.chip = &chip;
  setup.bar0 = bar0_;
  setup.bar2 = bar2;
  setup.bar1_bytes = bars_.bar1.bytes;
  setup.bar2_bytes = bars_.bar2.bytes;
  setup.time = services.time;
  setup.allocator = services.allocator;
  setup.irq = &irq_.value();
  setup.engines = &engines_;
  const NvTuringHostResult started = host_->start(setup);
  if (!started.ok()) [[unlikely]] {
    set_host_status(nv_turing_host_step_name(started.step), started.text);
    return;   // host_ stays (stopped) until tear_down, for the flush page
  }
  const NvTuringVprResult& vpr = host_->vpr();
  set_host_status(nullptr, vpr.locked && vpr.image_missing ? "running; VRAM partly locked by VPR (no scrubber image)" : "running");
  start_display();
}

void NvTuringInstance::add_display_status(const char* step, const char* text) {
  uint32_t used = 0;
  append(display_status_buffer_, sizeof(display_status_buffer_), &used, status_);
  append(display_status_buffer_, sizeof(display_status_buffer_), &used, "; display: ");
  if (step != nullptr) {
    append(display_status_buffer_, sizeof(display_status_buffer_), &used, step);
    append(display_status_buffer_, sizeof(display_status_buffer_), &used, ": ");
  }
  append(display_status_buffer_, sizeof(display_status_buffer_), &used, text);
  status_ = display_status_buffer_;
}

void NvTuringInstance::add_gsp_display_status() {
  if (!gsp_display_ || !gsp_) return;
  if (gsp_display_->running()) {
    add_display_status(nullptr, gsp_display_->lit() ? "running through GSP-RM" : "running through GSP-RM; no monitor lit");
    return;
  }
  add_display_status(nv_turing_gsp_display_step_name(gsp_display_->step()), nv_evo::nv_evo_status_name(gsp_->display_result()));
}

void NvTuringInstance::start_display() {
  const driver::DriverServices& services = context_.services;
  const NvTuringChip& chip = *identity_.chip;
  // Section 12: no display (GA100), or one only GSP-RM drives; 5.6: fused off.
  if (!nv_turing_host_display_classes(chip).has_value()) return;
  if (display_fused_off_) {
    add_display_status(nullptr, "fused off");
    return;
  }
  if (services.registers == nullptr || !bars_.bar1.valid()) {
    add_display_status(nullptr, "not started: no CPU mapping of BAR1");
    return;
  }
  allocators::IAllocator& allocator = *services.allocator;
  // VideoBios.md 6: the image the GPU shadowed (PRAMIN) or the PROM.
  ByteBuffer rom(allocator);
  const NvTuringGspStatus shadowed = nv_turing_shadow_vbios(*bar0_, identity_.decoded42.chipset, allocator, rom);
  if (shadowed != NvTuringGspStatus::Ok) [[unlikely]] {
    add_display_status("VBIOS", nv_turing_gsp_status_name(shadowed));
    return;
  }
  display_bios_ = UniquePointer<NvTuringDisplayBios>::make(allocator, allocator, chip, *bar0_, *services.time);
  if (!display_bios_) [[unlikely]] {
    add_display_status(nullptr, "out of memory");
    return;
  }
  nv_vbios::NvVbiosPciIds ids;
  ids.vendor = context_.pci_device.vendor_id;
  ids.device = context_.pci_device.device_id;
  const uint32_t subsystem = config_.read32(0x2c);   // PCI subsystem vendor 15:0, device 31:16 (the DCB quirks match on them)
  ids.subsystem_vendor = static_cast<uint16_t>(subsystem);
  ids.subsystem_device = static_cast<uint16_t>(subsystem >> 16);
  const NvTuringVbiosStatus loaded = display_bios_->load(rom.view(), ids);
  if (loaded != NvTuringVbiosStatus::Ok) [[unlikely]] {
    add_display_status("VBIOS", nv_turing_vbios_status_name(loaded));
    display_bios_.reset();
    return;
  }
  bar1_aperture_.set(services.registers, bars_.bar1.base, bars_.bar1.bytes);
  display_ = UniquePointer<NvTuringHostDisplay>::make(allocator, *host_, bar1_aperture_);
  if (!display_) [[unlikely]] {
    add_display_status(nullptr, "out of memory");
    display_bios_.reset();
    return;
  }
  NvTuringDisplayConfig config;
  config.allocator = &allocator;
  config.bar0 = bar0_;
  config.time = services.time;
  config.irq = &irq_.value();
  config.bios = display_bios_.get();
  config.chip = &chip;
  config.vram_bytes = host_->vram().size;
  config.name = name_;
  const nv_evo::NvEvoStatus started = display_->start(config);
  if (started != nv_evo::NvEvoStatus::Ok) [[unlikely]] {
    add_display_status(nv_turing_display_step_name(display_->step()), nv_evo::nv_evo_status_name(started));
    display_.reset();
    display_bios_.reset();
    return;
  }
  add_display_status(nullptr, display_->display()->lit() ? "running" : "running; no monitor lit");
}

void NvTuringInstance::set_gsp_status(const char* reason) {
  uint32_t used = 0;
  append(status_buffer_, sizeof(status_buffer_), &used, "identified; GSP-RM: ");
  append(status_buffer_, sizeof(status_buffer_), &used, reason);
  status_ = status_buffer_;
}

bool NvTuringInstance::reset_and_discard_gsp() {
  if (!gsp_) return false;
  const bool reset = gsp_->needs_reset();
  if (reset) {
    // GSP may still reach the memory it was given until the GPU is reset (GspRm R3). If the reset itself fails there is nothing better
    // left: the instance is going away and cannot keep the memory.
    (void)nv_turing_pci_function_reset(config_, *context_.services.time);
    ++function_resets_;
  }
  gsp_->discard();
  gsp_.reset();
  return reset;
}

void NvTuringInstance::make_video() {
  allocators::IAllocator& allocator = *context_.services.allocator;
  if (!video_engine_) video_engine_ = UniquePointer<NvTuringGspVideoEngine>::make(allocator, allocator);
  if (!video_engine_ || codec_) return;
  // The method groups are written in the host's push buffer format (10.5), the chip's own.
  nv_memfifo::NvMemFifoChip chip;
  if (!nv_memfifo::nvmf_describe_chip(identity_.decoded42.chipset, &chip)) [[unlikely]] return;
  codec_ = UniquePointer<NvTuringVideoCodec>::make(allocator, allocator, *video_engine_, chip, context_.pci_device.address, vram_bytes_);
  if (codec_) (void)codec_->initialize();
}

bool NvTuringInstance::start_gsp() {
  const driver::DriverServices& services = context_.services;
  // A suspended GSP-RM from suspend(): 15.3 on the same BAR0 view, or a cold boot when that fails.
  if (gsp_ && gsp_->suspended()) {
    if (gsp_->bar0() == bar0_) {
      const NvTuringGspResult resumed = gsp_->resume(irq_.value());
      if (resumed.ok()) {
        status_ = "running GSP-RM";
        add_gsp_display_status();
        return true;
      }
      if (gsp_->running()) (void)gsp_->stop();
    }
    if (reset_and_discard_gsp()) {
      const NvTuringBringUpStatus boot = nv_turing_wait_firmware_boot(*identity_.chip, *bar0_, *services.time);
      if (boot != NvTuringBringUpStatus::Ok) [[unlikely]] return refuse(boot_status_text(boot, identity_.chip->fsp_boot));
    }
  }
  (void)reset_and_discard_gsp();
  if (services.firmware == nullptr || services.allocator == nullptr) return true;   // no firmware source: the probe only ("identified")

  NvTuringGspSetup setup;
  setup.chip = identity_.chip;
  setup.chipset = identity_.decoded42.chipset;
  setup.bar0 = bar0_;
  setup.time = services.time;
  setup.allocator = services.allocator;
  setup.firmware = services.firmware;
  setup.pci_config = &config_;
  if (!nv_turing_gsp_system_info(bars_, context_.pci_device, config_, command_, &setup.system)) [[unlikely]] {
    set_gsp_status("the PCI location cannot be encoded (GspRm.md 7.6)");
    return true;
  }
  gsp_ = UniquePointer<NvTuringGsp>::make(*services.allocator, setup);
  if (!gsp_) [[unlikely]] {
    set_gsp_status("out of memory");
    return true;
  }
  make_video();
  gsp_->set_video(video_engine_ ? video_engine_.get() : nullptr);
  // 5.6 and section 12: the display through GSP-RM only where there is one (not GA100, not fused off).
  if (identity_.chip->display && !display_fused_off_ && !gsp_display_) gsp_display_ = UniquePointer<NvTuringGspDisplay>::make(*services.allocator);
  gsp_->set_display(identity_.chip->display && !display_fused_off_ && gsp_display_ ? gsp_display_.get() : nullptr);
  const NvTuringGspResult started = gsp_->start(irq_.value());
  if (started.ok()) {
    status_ = "running GSP-RM";
    add_gsp_display_status();
    return true;
  }
  if (started.status == NvTuringGspStatus::Boot && gsp_->device() == nullptr) {
    // The device is gone with its status text: name the failure from the result.
    set_gsp_status(nv_gsp::nv_gsp_device_status_name(started.device.status));
  } else if (started.status == NvTuringGspStatus::Boot) {
    set_gsp_status(gsp_->device()->status_text());
  } else {
    set_gsp_status(nv_turing_gsp_status_name(started.status));
  }
  if (reset_and_discard_gsp()) {
    // After the reset the GPU boots its own firmware again (7.1) before anything else touches it.
    const NvTuringBringUpStatus boot = nv_turing_wait_firmware_boot(*identity_.chip, *bar0_, *services.time);
    if (boot != NvTuringBringUpStatus::Ok) [[unlikely]] return refuse(boot_status_text(boot, identity_.chip->fsp_boot));
  }
  return true;
}

void NvTuringInstance::tear_down(bool keep_suspended_gsp) {
  running_ = false;
  // The display first: it uses the host's VRAM and BAR1 and the interrupt path.
  display_.reset();
  display_bios_.reset();
  // The host next: it needs BAR0, BAR2 and the interrupt path.
  if (host_) host_->stop();
  // GSP-RM next: it needs BAR0 and takes its vector off the interrupt path.
  if (gsp_) {
    // A suspended device is kept as it is (suspend() already took its vector off); anything else is unloaded and given back.
    if (!(keep_suspended_gsp && gsp_->suspended())) {
      if (gsp_->running()) (void)gsp_->stop();
      (void)reset_and_discard_gsp();
    }
  }
  irq_.reset();    // (its destructor disables the vectors, disarms the tree, clears the message and detaches the line)
  msi_.reset();
  if (command_saved_) nv_turing_pci_restore(config_, command_);
  command_saved_ = false;
  // Bus mastering is back as the firmware left it: the GPU can no longer write the host's flush page, so it may go.
  host_.reset();
  bar0_ = nullptr;
}

}  // namespace hardware::nv_turing
