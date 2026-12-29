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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiMc.hpp"
#include "Kernel/Thread.hpp"

namespace hardware::amd_si {
namespace {

namespace g6 = reg::gfx6;
constexpr uint16_t kPciRevisionOffset = 0x08;   // class code / revision dword; the revision is the low byte

}  // namespace

AmdSiDevice::AmdSiDevice(const driver::DriverBindContext& context) : context_(context) {
  (void)name_.assign("AMD GFX6/GFX7 GPU");
}

void AmdSiDevice::release() {
  // The fast routine stops seeing the engines first, then the line goes, then the engines stop (15.7) and the windows go back.
  __atomic_store_n(&engines_published_, static_cast<AmdSiEngines*>(nullptr), __ATOMIC_RELEASE);
  detach_interrupt();
  if (engines_) engines_->stop();
  engines_ = UniquePointer<AmdSiEngines>();
  firmware_ = UniquePointer<AmdSiFirmware>();
  smc_ = UniquePointer<AmdSiSmc>();
  access_ = UniquePointer<AmdSiRegisterAccess>();
  bar_ = vram_ = doorbells_ = nullptr;
  started_ = false;
}

bool AmdSiDevice::fail(const char* status) {
  release();
  status_ = status;
  return false;
}

bool AmdSiDevice::fail_text(const char* first, const char* second) {
  release();
  status_text_.clear();
  (void)status_text_.append(first);
  if (second && second[0]) {
    (void)status_text_.append(": ");
    (void)status_text_.append(second);
  }
  status_ = status_text_.c_str();
  return false;
}

bool AmdSiDevice::start() {
  if (started_ || access_) release();
  const driver::DriverServices& services = context_.services;
  if (!services.allocator || !services.time || !services.pci) [[unlikely]] return fail("missing services");
  const PciDeviceInfo& pci = context_.pci_device;
  const uint8_t revision = static_cast<uint8_t>(services.pci->read32(pci.address, kPciRevisionOffset) & 0xFF);
  Identity identity;
  if (!identify(pci.vendor_id, pci.device_id, revision, &identity)) [[unlikely]] return fail("not a GFX6/GFX7 device");
  const ChipInfo& info = chip_info(identity.chip);
  const uint64_t base = services.pci->memory_bar(pci.address, register_bar(info.generation));
  if (base == 0) [[unlikely]] return fail("no register BAR");
  bar_ = driver::driver_register_space(services, base, kRegisterWindowBytes, mmio_storage_);
  if (!bar_) [[unlikely]] return fail("cannot map the registers");
  access_ = UniquePointer<AmdSiRegisterAccess>::make(*services.allocator, *bar_, info.generation, *services.time);
  if (!access_) [[unlikely]] return fail("out of memory");
  smc_ = UniquePointer<AmdSiSmc>::make(*services.allocator, *access_, identity.chip);
  if (!smc_) [[unlikely]] return fail("out of memory");
  facts_ = DeviceFacts();
  facts_.identity = identity;
  if (!read_facts()) [[unlikely]] return fail("not answering");
  name_.clear();
  if (!name_.append("AMD ") || !name_.append(info.name) || !name_.append(is_gfx7(info) ? " (Sea Islands)" : " (Southern Islands)")) [[unlikely]] {
    (void)name_.assign(info.name);
  }
  // A probe: no firmware source (a platform without a file system), the engines switched off, or a display engine whose half of the MC
  // stop (7.4 step 3) the unit does not have yet (checklist I1). Nothing is written.
  if (!options_.engines || !services.firmware || (has_display(info) && !options_.display)) {
    status_ = !options_.engines || !services.firmware ? "identified" : "identified (display stop needs DisplayCore)";
    started_ = true;
    return true;
  }
  if (!start_engines()) [[unlikely]] return false;
  status_ = "running";
  started_ = true;
  return true;
}

bool AmdSiDevice::read_facts() {
  AmdSiRegisterAccess& r = *access_;
  // A device that fell off the bus (or never woke) reads all ones everywhere; GRBM_STATUS and CONFIG_MEMSIZE never do on a live chip.
  const uint32_t grbm = r.read(g6::kGrbmStatus);
  const uint32_t memsize = r.read(g6::kConfigMemsize);
  if (grbm == 0xFFFFFFFFu || memsize == 0xFFFFFFFFu) [[unlikely]] return false;
  const ChipInfo& info = chip_info(facts_.identity.chip);
  facts_.internal_revision = internal_revision(r.read(kCcDrmIdStraps));
  facts_.external_revision = external_revision(facts_.identity.chip, facts_.identity.device, facts_.internal_revision);
  facts_.product = product_name(facts_.identity.device, facts_.identity.revision);
  facts_.vram_bytes = amd_si::vram_bytes(info.generation, memsize);
  if (!info.apu) {
    facts_.mc_seq_misc0 = r.read(g6::kMcSeqMisc0);
    facts_.memory = decode_mc_seq_misc0(facts_.mc_seq_misc0);
  }
  facts_.fb_location = r.read(g6::kMcVmFbLocation);
  facts_.fb = decode_fb_location(facts_.fb_location);
  return true;
}

PostAction AmdSiDevice::post_decision() {
  // 7.1 step 2. Whether a CRTC is enabled needs the display registers (DisplayCore, checklist I1): only CONFIG_MEMSIZE is looked at,
  // which the video BIOS's ASIC_Init always sets (status file). Not part of read_facts(): the SMC check writes the SMC index register,
  // and a probe writes nothing.
  const ChipInfo& info = chip_info(facts_.identity.chip);
  PostFacts post;
  post.any_crtc_enabled = false;
  post.config_memsize = access_->read(g6::kConfigMemsize);
  post.smc_running = !info.apu && is_gfx7(info) && smc_->running();
  post.apple = options_.apple;
  post.mc_vm_fb_location = facts_.fb_location;
  facts_.post = post_action(info, post);
  return facts_.post;
}

bool AmdSiDevice::posted_check() {
  if (post_decision() == PostAction::None) return true;
  // ASIC_Init (and the forced reset before it) run the video BIOS's command tables: the AtomBios unit's work (checklist D4b).
  return fail(facts_.post == PostAction::Post ? "not posted (ASIC_Init needs AtomBios)" : "needs a reset and ASIC_Init (AtomBios)");
}

bool AmdSiDevice::start_engines() {
  const driver::DriverServices& services = context_.services;
  const PciDeviceInfo& pci = context_.pci_device;
  const ChipInfo& info = chip_info(facts_.identity.chip);
  if (!posted_check()) [[unlikely]] return false;
  // 8.1: every image before anything is written, so that a machine without them (the first offer, before the file system is mounted:
  // DriverArchitecture.md 12) is left as the firmware set it up.
  firmware_ = UniquePointer<AmdSiFirmware>::make(*services.allocator, *services.allocator);
  if (!firmware_) [[unlikely]] return fail("out of memory");
  FirmwareSelection selection;
  selection.chip = facts_.identity.chip;
  selection.device = facts_.identity.device;
  selection.revision = facts_.identity.revision;
  selection.mc_seq_misc0 = facts_.mc_seq_misc0;
  const bool mc_already = !info.apu && mc_running(*access_);
  const AmdSiFirmware::Result loaded = firmware_->load(*services.firmware, selection, mc_already);
  if (loaded.error != FirmwareError::None) [[unlikely]] return fail_text(firmware_error_name(loaded.error), loaded.name.c_str());
  if (!info.apu && loaded.mc_missing && !mc_already) [[unlikely]] return fail("MC microcode missing");
  // The windows: video memory (BAR 0, or the APU's carve-out in system memory, 9.7) and the GFX7 doorbells (6.5).
  const uint64_t window = facts_.vram_bytes < kVramWindowMaxBytes ? facts_.vram_bytes : kVramWindowMaxBytes;
  const uint64_t vram_base =
      info.apu ? apu_vram_physical(access_->read(reg::gfx7::kMcVmFbOffset)) : services.pci->memory_bar(pci.address, kFramebufferBar);
  if (vram_base == 0 || window == 0) [[unlikely]] return fail("no VRAM window");
  vram_ = driver::driver_register_space(services, vram_base, window, vram_storage_);
  if (!vram_) [[unlikely]] return fail("cannot map VRAM");
  if (is_gfx7(info)) {
    const uint64_t doorbell_base = services.pci->memory_bar(pci.address, doorbell_bar(info.generation));
    if (doorbell_base == 0) [[unlikely]] return fail("no doorbell BAR");
    doorbells_ = driver::driver_register_space(services, doorbell_base, kDoorbellWindowBytes, doorbell_storage_);
    if (!doorbells_) [[unlikely]] return fail("cannot map the doorbells");
  }
  EngineContext context;
  context.access = access_.get();
  context.identity = facts_.identity;
  context.memory = facts_.memory;
  context.mc_seq_misc0 = facts_.mc_seq_misc0;
  context.vram_bytes = facts_.vram_bytes;
  context.fb = facts_.fb;
  context.vram_window = vram_;
  context.doorbells = doorbells_;
  context.pci = services.pci;
  context.address = pci.address;
  context.firmware = firmware_.get();
  context.display = options_.display;
  engines_ = UniquePointer<AmdSiEngines>::make(*services.allocator, *services.allocator, context);
  if (!engines_) [[unlikely]] return fail("out of memory");
  // The line before the IH: the engines publish to the fast routine once the ring is live.
  if (options_.interrupts) attach_interrupt();
  engines_->set_line_attached(line_attached_);
  __atomic_store_n(&engines_published_, engines_.get(), __ATOMIC_RELEASE);
  const EngineStatus status = engines_->start(options_.engine, line_attached_);
  if (status != EngineStatus::Running) [[unlikely]] return fail(engine_status_name(status));
  return true;
}

void AmdSiDevice::stop() {
  if (!access_ && !started_) return;
  release();
  status_ = "stopped";
}

bool AmdSiDevice::suspend() {
  if (!started_ || !engines_ || !engines_->running()) return true;   // a probe keeps nothing in the device
  // 15.7: interrupts off, engines halted, RLC stopped, VM off; every buffer goes back (video memory is assumed lost).
  __atomic_store_n(&engines_published_, static_cast<AmdSiEngines*>(nullptr), __ATOMIC_RELEASE);
  engines_->stop();
  status_ = "suspended";
  return true;
}

bool AmdSiDevice::resume() {
  if (!access_) [[unlikely]] return false;
  // The GPU may have lost power: it must answer again before anything else.
  if (!read_facts()) [[unlikely]] {
    status_ = "not answering";
    return false;
  }
  if (!engines_) {
    status_ = "identified";
    return true;
  }
  // 15.7: ASIC_Init (when the card lost its post) and then all of section 7 from the golden registers.
  if (post_decision() != PostAction::None) [[unlikely]] {
    status_ = "not posted after resume (ASIC_Init needs AtomBios)";
    return false;
  }
  __atomic_store_n(&engines_published_, engines_.get(), __ATOMIC_RELEASE);
  const EngineStatus status = engines_->start(options_.engine, line_attached_);
  if (status != EngineStatus::Running) [[unlikely]] {
    __atomic_store_n(&engines_published_, static_cast<AmdSiEngines*>(nullptr), __ATOMIC_RELEASE);
    status_ = engine_status_name(status);
    return false;
  }
  status_ = "running";
  return true;
}

int32_t AmdSiDevice::temperature_millicelsius() {
  if (!smc_) [[unlikely]] return -1;
  return smc_->temperature_millicelsius();
}

// --- interrupts (4, 14) ---------------------------------------------------------------------------------------------------------------

bool AmdSiDevice::on_interrupt(void* context) {
  AmdSiDevice* device = static_cast<AmdSiDevice*>(context);
  // The message is this device's alone (MSI): the deferred work reads the IH ring. Nothing else happens here.
  AmdSiEngines* engines = __atomic_load_n(&device->engines_published_, __ATOMIC_ACQUIRE);
  return engines && engines->interrupt();
}

void AmdSiDevice::attach_interrupt() {
  driver::IInterruptLines* lines = context_.services.interrupts;
  if (!lines || !context_.services.pci || line_attached_) return;   // the polling path
  const uint64_t destination = options_.msi_destination.has_value() ? options_.msi_destination.value() : kernel::core_hardware_id(0);
  if (destination > kMsiMaxDestination) return;
  const Optional<driver::IInterruptLines::MessageLine> line = lines->allocate_message_line();
  if (!line.has_value() || line.value().vector > 0xFFFF) return;   // no message lines here (AArch64, RISC-V): poll
  msi_.emplace(*context_.services.pci);
  if (!msi_.value().enable(context_.pci_device.address, kMsiAddressBase | (destination << 12), static_cast<uint16_t>(line.value().vector))) {
    msi_.reset();   // no MSI capability: poll (INTx is not routed for units)
    return;
  }
  if (!lines->attach(line.value().number, false, true, &AmdSiDevice::on_interrupt, this, "amd-si")) {
    msi_.reset();
    return;
  }
  line_ = line.value().number;
  line_attached_ = true;
}

void AmdSiDevice::detach_interrupt() {
  if (line_attached_ && context_.services.interrupts) context_.services.interrupts->detach(line_, &AmdSiDevice::on_interrupt, this);
  line_attached_ = false;
  msi_.reset();   // PciMsi's destructor turns MSI off
}

}  // namespace hardware::amd_si
