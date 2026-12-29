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
  running_ = true;
  return true;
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

bool NvTuringInstance::start_gsp() {
  const driver::DriverServices& services = context_.services;
  // A suspended GSP-RM from suspend(): 15.3 on the same BAR0 view, or a cold boot when that fails.
  if (gsp_ && gsp_->suspended()) {
    if (gsp_->bar0() == bar0_) {
      const NvTuringGspResult resumed = gsp_->resume(irq_.value());
      if (resumed.ok()) {
        status_ = "running GSP-RM";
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
  const NvTuringGspResult started = gsp_->start(irq_.value());
  if (started.ok()) {
    status_ = "running GSP-RM";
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
  // GSP-RM first: it needs BAR0 and takes its vector off the interrupt path.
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
  bar0_ = nullptr;
}

}  // namespace hardware::nv_turing
