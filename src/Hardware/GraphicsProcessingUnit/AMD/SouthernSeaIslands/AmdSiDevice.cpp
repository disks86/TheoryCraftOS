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
  stop_dpm();
  kv_dpm_ = UniquePointer<AmdSiKvDpm>();
  dividers_ = UniquePointer<AmdSiAtomClockDividers>();
  if (engines_) engines_->stop();
  engines_ = UniquePointer<AmdSiEngines>();
  audio_ = UniquePointer<AmdSiAudio>();
  display_ = UniquePointer<AmdSiDisplay>();
  firmware_ = UniquePointer<AmdSiFirmware>();
  vbios_ = UniquePointer<AmdSiVbios>();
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
  // The display engine (section 12): the device's own over the DisplayCore register map, unless the caller gave a stop. Building it reads
  // and writes nothing.
  if (has_display(info) && !options_.display) {
    display_ = UniquePointer<AmdSiDisplay>::make(*services.allocator, *access_, info);
    if (!display_) [[unlikely]] return fail("out of memory");
  }
  // A probe: no firmware source (a platform without a file system), the engines switched off, or a display engine whose registers the
  // DisplayCore map does not give (7.4 step 3 cannot be done). Nothing is written.
  const bool display_usable = !has_display(info) || options_.display || display_->ready();
  if (!options_.engines || !services.firmware || !display_usable) {
    status_ = !options_.engines || !services.firmware ? "identified" : "identified (display registers unknown)";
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
  // 7.1 step 2: a CRTC enabled (CRTC_MASTER_EN through the device's display; a caller's own stop cannot be asked, and then only
  // CONFIG_MEMSIZE counts, which ASIC_Init always sets) or CONFIG_MEMSIZE set. Not part of read_facts(): the SMC check writes the SMC
  // index register, and a probe writes nothing.
  const ChipInfo& info = chip_info(facts_.identity.chip);
  PostFacts post;
  post.any_crtc_enabled = display_ && display_->ready() && display_->any_crtc_enabled();
  post.config_memsize = access_->read(g6::kConfigMemsize);
  post.smc_running = !info.apu && is_gfx7(info) && smc_->running();
  post.apple = options_.apple;
  post.mc_vm_fb_location = facts_.fb_location;
  facts_.post = post_action(info, post);
  return facts_.post;
}

// 7.1 steps 1 and 2: the video BIOS, the reset amdgpu forces before init (15.6 step 4), and ASIC_Init when the card is not posted. amdgpu
// refuses a GPU whose video BIOS it cannot find ("Unable to locate a BIOS ROM"); so does this, posted or not.
bool AmdSiDevice::bring_up_vbios() {
  const driver::DriverServices& services = context_.services;
  const PciAddress address = context_.pci_device.address;
  const ChipInfo& info = chip_info(facts_.identity.chip);
  const PostAction action = post_decision();
  vbios_ = UniquePointer<AmdSiVbios>::make(*services.allocator, *services.allocator, *access_, *services.pci, address);
  if (!vbios_) [[unlikely]] return fail("out of memory");
  AmdSiVbiosSources sources(services, address, *access_, info, options_.platform_vbios);
  const bool bar0 = services.pci->memory_bar(address, kFramebufferBar) != 0;
  const VbiosStatus loaded = vbios_->load(sources, info, action == PostAction::None, bar0);
  if (loaded != VbiosStatus::Ok) [[unlikely]] return fail(vbios_status_name(loaded));
  if (action == PostAction::None) return true;
  if (action == PostAction::ResetAndPost && !boot_reset()) [[unlikely]] return false;
  return post_card("not posted after ASIC_Init");
}

bool AmdSiDevice::boot_reset() {
  const driver::DriverServices& services = context_.services;
  const ChipInfo& info = chip_info(facts_.identity.chip);
  FullResetFacts reset;
  // PowerPlay is not running at this point of the bring-up (and DPM is checklist J5): a BACO request would do nothing (15.6 step 2), so
  // the method test sees it inactive and picks the configuration reset.
  reset.powerplay_active = false;
  reset.powerplay_baco_capability = vbios_->facts().powerplay_baco;
  reset.cc_bif_bx_fusestrap0 = info.apu ? 0 : access_->read(kCcBifBxFusestrap0);
  facts_.boot_reset = full_reset_method(info, facts_.identity.chip, reset);
  switch (facts_.boot_reset) {
    case FullResetMethod::None:
      return true;
    case FullResetMethod::Baco: {
      AmdSiBaco baco(*access_, facts_.identity.chip);
      const BacoResult result = baco.reset();
      if (result.status != BacoStatus::Done && result.status != BacoStatus::AlreadyInState) [[unlikely]] {
        return fail_text("BACO reset failed", baco_status_name(result.status));
      }
      return true;
    }
    case FullResetMethod::PciConfig: {
      AmdSiRlc rlc(*access_, facts_.identity.chip);
      AmdSiCp cp(*access_, facts_.identity.chip);
      const PciResetResult result = pci_config_reset(*access_, info, *services.pci, context_.pci_device.address, rlc, cp, display_stop(), nullptr);
      if (result.status != PciResetStatus::Done) [[unlikely]] return fail_text("reset before init failed", pci_reset_status_name(result.status));
      return true;
    }
  }
  return true;
}

// ASIC_Init, then the facts again (CONFIG_MEMSIZE, the FB range and the memory type are what the post set up).
bool AmdSiDevice::post_card(const char* when) {
  amd_atom::AtomRun run;
  const VbiosStatus posted = vbios_->post(&run);
  if (posted != VbiosStatus::Ok) [[unlikely]] {
    return fail_text(vbios_status_name(posted), posted == VbiosStatus::PostFailed ? amd_atom::atom_error_name(run.error) : "");
  }
  if (!read_facts()) [[unlikely]] return fail("not answering after ASIC_Init");
  if (amd_atom::needs_post_memsize(access_->read(g6::kConfigMemsize))) [[unlikely]] return fail(when);
  facts_.posted_by_driver = true;
  return true;
}

bool AmdSiDevice::start_engines() {
  const driver::DriverServices& services = context_.services;
  const PciDeviceInfo& pci = context_.pci_device;
  const ChipInfo& info = chip_info(facts_.identity.chip);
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
  if (!bring_up_vbios()) [[unlikely]] return false;
  // A card the driver posted shows its memory vendor only now (MC_SEQ_MISC0, 8.1's si58 variant): the files are chosen again when it changed.
  if (facts_.posted_by_driver && facts_.mc_seq_misc0 != selection.mc_seq_misc0) {
    selection.mc_seq_misc0 = facts_.mc_seq_misc0;
    const AmdSiFirmware::Result again = firmware_->load(*services.firmware, selection, !info.apu && mc_running(*access_));
    if (again.error != FirmwareError::None) [[unlikely]] return fail_text(firmware_error_name(again.error), again.name.c_str());
  }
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
  context.display = display_stop();
  context.display_engine = display_ && display_->ready() ? display_.get() : nullptr;
  engines_ = UniquePointer<AmdSiEngines>::make(*services.allocator, *services.allocator, context);
  if (!engines_) [[unlikely]] return fail("out of memory");
  // The line before the IH: the engines publish to the fast routine once the ring is live.
  if (options_.interrupts) attach_interrupt();
  engines_->set_line_attached(line_attached_);
  __atomic_store_n(&engines_published_, engines_.get(), __ATOMIC_RELEASE);
  const EngineStatus status = engines_->start(options_.engine, line_attached_);
  if (status != EngineStatus::Running) [[unlikely]] return fail(engine_status_name(status));
  // 12.2: the audio endpoints of a usable display engine, every one off until a sink with audio is attached.
  if (display_ && display_->ready()) {
    audio_ = UniquePointer<AmdSiAudio>::make(*services.allocator, *access_, *display_, info);
    if (!audio_) [[unlikely]] return fail("out of memory");
    if (!audio_->ready()) {
      audio_ = UniquePointer<AmdSiAudio>();
    } else if (audio_->init() != AudioStatus::Ok) [[unlikely]] {
      return fail("audio endpoints refused");
    }
  }
  start_dpm();
  return true;
}

// 15.4 / Dpm.md 6: the APUs' DPM from the video BIOS tables, then the performance state.
void AmdSiDevice::start_dpm() {
  const ChipInfo& info = chip_info(facts_.identity.chip);
  if (!options_.dpm) return;
  if (!info.apu) {
    // The discrete parts' DPM (J5d / J5e2) is not implemented: they stay at the firmware's clocks, and the status says so rather than "off".
    dpm_status_ = "not implemented on discrete parts (firmware clocks)";
    return;
  }
  if (!vbios_ || !vbios_->loaded()) [[unlikely]] {
    dpm_status_ = "no video BIOS";
    return;
  }
  allocators::IAllocator& allocator = *context_.services.allocator;
  if (!kv_dpm_) {
    dividers_ = UniquePointer<AmdSiAtomClockDividers>::make(allocator, vbios_->interpreter(), vbios_->atom_image());
    if (!dividers_) [[unlikely]] {
      dpm_status_ = "out of memory";
      return;
    }
    kv_dpm_ = UniquePointer<AmdSiKvDpm>::make(allocator, *access_, *smc_, facts_.identity.chip, *dividers_, nullptr);
    if (!kv_dpm_) [[unlikely]] {
      dpm_status_ = "out of memory";
      return;
    }
  }
  // The BIOS tables are large: off the stack.
  UniquePointer<amd_atom::AtomLegacyIntegratedInfo> system = UniquePointer<amd_atom::AtomLegacyIntegratedInfo>::make(allocator);
  UniquePointer<KvTables> tables = UniquePointer<KvTables>::make(allocator);
  UniquePointer<amd_atom::AmdAtomPowerPlay> powerplay = UniquePointer<amd_atom::AmdAtomPowerPlay>::make(allocator);
  if (!system || !tables || !powerplay) [[unlikely]] {
    dpm_status_ = "out of memory";
    return;
  }
  if (amd_atom::read_legacy_integrated_info(vbios_->atom_image(), system.get()) != amd_atom::AtomError::None) [[unlikely]] {
    dpm_status_ = "no IntegratedSystemInfo";
    return;
  }
  KvPlatform platform;
  KvDpmStatus s = kv_platform_from_info(*system, &platform);
  if (s != KvDpmStatus::Ok) [[unlikely]] {
    dpm_status_ = kv_dpm_status_name(s);
    return;
  }
  if (powerplay->open(vbios_->atom_image()) != amd_atom::AtomError::None) [[unlikely]] {
    dpm_status_ = "no PowerPlay table";
    return;
  }
  s = kv_tables_from_powerplay(*powerplay, allocator, tables.get());
  KvStateRequest state;
  if (s == KvDpmStatus::Ok) s = kv_state_from_powerplay(*powerplay, kKvUiPerformance, &state);
  if (s != KvDpmStatus::Ok) [[unlikely]] {
    dpm_status_ = kv_dpm_status_name(s);
    return;
  }
  const PciDeviceInfo& pci = context_.pci_device;
  const uint16_t subsystem_vendor = context_.services.pci ? static_cast<uint16_t>(context_.services.pci->read32(pci.address, 0x2C)) : 0;
  KvDpmOptions options = kv_default_options(facts_.identity.chip, subsystem_vendor, options_.bapm);
  // No handler takes the thermal interrupt sources of 14 yet: the SMU's own HTC limits protect the chip, the range is not programmed.
  options.thermal_interrupt = false;
  s = kv_dpm_->enable(platform, *tables, options);
  if (s == KvDpmStatus::Ok) s = kv_dpm_->late_enable();
  if (s == KvDpmStatus::Ok) s = kv_dpm_->set_power_state(state);
  if (s != KvDpmStatus::Ok) [[unlikely]] {
    (void)kv_dpm_->disable();
    dpm_status_ = kv_dpm_status_name(s);
    return;
  }
  dpm_status_ = "running";
}

BandwidthClockStatus AmdSiDevice::watermark_clocks(WatermarkClocks* out) {
  if (AmdSiKvDpm* dpm = kv_dpm()) {
    KvAdjustedState state;
    KvPlatform platform;
    if (dpm->snapshot(&state, &platform)) return watermark_clocks_kv(state, platform, out);
  }
  const VbiosFacts facts = vbios() ? vbios()->facts() : VbiosFacts();
  return watermark_clocks_current(facts.default_sclk_10khz, facts.default_mclk_10khz, out);
}

void AmdSiDevice::stop_dpm() {
  if (kv_dpm_ && kv_dpm_->enabled()) (void)kv_dpm_->disable();
  if (kv_dpm_) dpm_status_ = "off";
}

void AmdSiDevice::stop() {
  if (!access_ && !started_) return;
  if (audio_) audio_->shutdown();
  release();
  status_ = "stopped";
}

bool AmdSiDevice::suspend() {
  if (!started_ || !engines_ || !engines_->running()) return true;   // a probe keeps nothing in the device
  // 15.7: interrupts off, engines halted, RLC stopped, VM off; every buffer goes back (video memory is assumed lost).
  if (audio_) audio_->shutdown();
  stop_dpm();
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
  // 15.7: ASIC_Init when the card lost its post (amdgpu tests first, AtomBios.md 15.7; the reset before init is a load-time rule), and then
  // all of section 7 from the golden registers.
  facts_.posted_by_driver = false;
  if (post_decision() != PostAction::None) [[unlikely]] {
    if (!vbios_ || !vbios_->loaded()) [[unlikely]] {
      status_ = "not posted after resume (no video BIOS)";
      return false;
    }
    amd_atom::AtomRun run;
    const VbiosStatus posted = vbios_->post(&run);
    if (posted != VbiosStatus::Ok || !read_facts() || amd_atom::needs_post_memsize(access_->read(g6::kConfigMemsize))) [[unlikely]] {
      status_ = "not posted after resume (ASIC_Init failed)";
      return false;
    }
    facts_.posted_by_driver = true;
  }
  __atomic_store_n(&engines_published_, engines_.get(), __ATOMIC_RELEASE);
  const EngineStatus status = engines_->start(options_.engine, line_attached_);
  if (status != EngineStatus::Running) [[unlikely]] {
    __atomic_store_n(&engines_published_, static_cast<AmdSiEngines*>(nullptr), __ATOMIC_RELEASE);
    status_ = engine_status_name(status);
    return false;
  }
  if (audio_ && audio_->init() != AudioStatus::Ok) [[unlikely]] {
    status_ = "audio endpoints refused";
    return false;
  }
  start_dpm();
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
