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

#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomFirmwareInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiLeakage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiMc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiPcie.hpp"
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
  info_ = UniquePointer<AmdSiInfo>();
  vram_lost_ = 0;
  recoveries_ = 0;
  detach_interrupt();
  stop_dpm();
  stop_video();
  kv_dpm_ = UniquePointer<AmdSiKvDpm>();
  ci_power_ = UniquePointer<AmdSiCiPower>();
  ci_bios_ = UniquePointer<AmdSiAtomCiPmBios>();
  si_power_ = UniquePointer<AmdSiSiPower>();
  si_bios_ = UniquePointer<AmdSiAtomSiPmBios>();
  dividers_ = UniquePointer<AmdSiAtomClockDividers>();
  if (engines_) engines_->stop();
  // The engines no longer process interrupts: the video sink can go (a VCE block kept for a busy engine is given back with it, bus
  // mastering being off now).
  if (engines_) engines_->set_video_interrupts(nullptr);
  video_ = UniquePointer<AmdSiVideo>();
  video_clocks_ = UniquePointer<AmdSiVideoClocks>();
  video_dividers_ = UniquePointer<AmdSiAtomClockDividers>();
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
  // PowerPlay is not running at this point of the bring-up: a BACO request would do nothing (15.6 step 2), so the method test sees it
  // inactive and picks the configuration reset.
  facts_.boot_reset = choose_full_reset(false);
  const char* first = nullptr;
  const char* second = nullptr;
  if (!run_full_reset(facts_.boot_reset, &first, &second)) [[unlikely]] return fail_text(first, second);
  return true;
}

FullResetMethod AmdSiDevice::choose_full_reset(bool powerplay_active) {
  const ChipInfo& info = chip_info(facts_.identity.chip);
  FullResetFacts reset;
  reset.powerplay_active = powerplay_active;
  reset.powerplay_baco_capability = vbios_ && vbios_->loaded() && vbios_->facts().powerplay_baco;
  reset.cc_bif_bx_fusestrap0 = info.apu ? 0 : access_->read(kCcBifBxFusestrap0);
  return full_reset_method(info, facts_.identity.chip, reset);
}

bool AmdSiDevice::run_full_reset(FullResetMethod method, const char** first, const char** second) {
  const ChipInfo& info = chip_info(facts_.identity.chip);
  switch (method) {
    case FullResetMethod::None:
      return true;
    case FullResetMethod::Baco: {
      AmdSiBaco baco(*access_, facts_.identity.chip);
      const BacoResult result = baco.reset();
      if (result.status != BacoStatus::Done && result.status != BacoStatus::AlreadyInState) [[unlikely]] {
        *first = "BACO reset failed";
        *second = baco_status_name(result.status);
        return false;
      }
      return true;
    }
    case FullResetMethod::PciConfig: {
      AmdSiRlc rlc(*access_, facts_.identity.chip);
      AmdSiCp cp(*access_, facts_.identity.chip);
      const PciResetResult result =
          pci_config_reset(*access_, info, *context_.services.pci, context_.pci_device.address, rlc, cp, display_stop(), nullptr);
      if (result.status != PciResetStatus::Done) [[unlikely]] {
        *first = "reset before init failed";
        *second = pci_reset_status_name(result.status);
        return false;
      }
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
  start_video();
  start_dpm();
  if (!publish_info()) [[unlikely]] return fail("out of memory");
  return true;
}

// 13.1: UVD and VCE after the engines (they need the GART and the IH), with I2a's clocks. An engine that cannot run (no firmware file,
// a failed test) is reported by AmdSiVideo and leaves the rest of the device running.
void AmdSiDevice::start_video() {
  if (!options_.video || !engines_ || !engines_->running()) return;
  const ChipInfo& info = chip_info(facts_.identity.chip);
  if (!has_uvd(info) && !has_vce(info)) return;
  allocators::IAllocator& allocator = *context_.services.allocator;
  if (!video_) {
    // GFX7 divides the video clocks with the video BIOS's post dividers (13.3); GFX6 searches the PLL dividers itself (13.2).
    if (is_gfx7(info) && vbios_) {
      video_dividers_ = UniquePointer<AmdSiAtomClockDividers>::make(allocator, vbios_->interpreter(), vbios_->atom_image());
      if (!video_dividers_) [[unlikely]] return;
    }
    const uint32_t reference = vbios_ ? vbios_->facts().reference_10khz : 0;
    video_clocks_ = UniquePointer<AmdSiVideoClocks>::make(allocator, *access_, info, reference, video_dividers_ ? video_dividers_.get() : nullptr);
    if (!video_clocks_) [[unlikely]] return;
    VideoSetup setup;
    setup.access = access_.get();
    setup.info = &info;
    setup.chip = facts_.identity.chip;
    setup.allocator = &allocator;
    setup.gart = &engines_->gart();
    setup.firmware = context_.services.firmware;
    setup.clocks = video_clocks_.get();
    setup.gating = &engines_->gating();
    setup.engines = engines_.get();
    setup.gb_addr_config = engines_->gfx_config().gb_addr_config;
    video_ = UniquePointer<AmdSiVideo>::make(allocator, setup);
    if (!video_) [[unlikely]] return;
    engines_->set_video_interrupts(video_.get());
  }
  (void)video_->start();   // each engine's report says how it went
}

void AmdSiDevice::stop_video() {
  if (video_) video_->stop();
}

// 15.4 / Dpm.md 6: the APUs' DPM from the video BIOS tables, then the performance state; Dpm.md 5.9 on Bonaire and Hawaii.
void AmdSiDevice::start_dpm() {
  const ChipInfo& info = chip_info(facts_.identity.chip);
  if (!options_.dpm) return;
  if (!info.apu && is_gfx7(info)) {
    start_ci_dpm();
    return;
  }
  if (!info.apu) {
    start_si_dpm();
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

// Dpm.md 5.9 and 5.1 on Bonaire and Hawaii: the inputs of every table from the video BIOS and the registers, the start-up, then the
// PowerPlay performance state (the battery state on a board without one).
void AmdSiDevice::start_ci_dpm() {
  if (!vbios_ || !vbios_->loaded()) [[unlikely]] {
    dpm_status_ = "no video BIOS";
    return;
  }
  if (!firmware_ || !firmware_->image(FirmwareKind::Smc).present()) [[unlikely]] {
    dpm_status_ = "no SMC firmware";
    return;
  }
  const ChipInfo& info = chip_info(facts_.identity.chip);
  allocators::IAllocator& allocator = *context_.services.allocator;
  const amd_atom::AmdAtomImage& image = vbios_->atom_image();
  amd_atom::AtomFirmwareInfo firmware_info;
  if (amd_atom::read_firmware_info(image, &firmware_info) != amd_atom::AtomError::None) [[unlikely]] {
    dpm_status_ = "no FirmwareInfo";
    return;
  }
  if (!dividers_) dividers_ = UniquePointer<AmdSiAtomClockDividers>::make(allocator, vbios_->interpreter(), image);
  if (!ci_bios_) ci_bios_ = UniquePointer<AmdSiAtomCiPmBios>::make(allocator, vbios_->interpreter(), image, *access_, firmware_info.capability);
  if (!ci_power_) ci_power_ = UniquePointer<AmdSiCiPower>::make(allocator, *access_, *smc_, facts_.identity.chip, nullptr);
  // The setup and the PowerPlay reader are several KB each: off the stack.
  UniquePointer<CiPowerSetup> setup = UniquePointer<CiPowerSetup>::make(allocator);
  UniquePointer<amd_atom::AmdAtomPowerPlay> powerplay = UniquePointer<amd_atom::AmdAtomPowerPlay>::make(allocator);
  if (!dividers_ || !ci_bios_ || !ci_power_ || !setup || !powerplay) [[unlikely]] {
    dpm_status_ = "out of memory";
    return;
  }
  if (powerplay->open(image) != amd_atom::AtomError::None) [[unlikely]] {
    dpm_status_ = "no PowerPlay table";
    return;
  }
  CiDpmInputs& in = setup->inputs;
  in.chip = facts_.identity.chip;
  in.device_id = facts_.identity.device;
  in.revision = facts_.identity.revision;
  if (const CiDpmStatus s = ci_powerplay_from_bios(*powerplay, allocator, &in.powerplay); s != CiDpmStatus::Ok) [[unlikely]] {
    dpm_status_ = ci_dpm_status_name(s);
    return;
  }
  // 5.5: the leakage voltages into the dependency tables.
  AmdSiAtomLeakageBios leakage(vbios_->interpreter(), image);
  ci_patch_leakage(&in.powerplay,
                   ci_leakage_voltages(leakage, in.powerplay, (in.powerplay.platform_caps & amd_atom::pplib::ATOM_PP_PLATFORM_CAP_EVV) != 0));
  // The options of 2.1 / 5.1 (memory-clock DPM off on 0x6658 with the older MC microcode), then the rails and pins the BIOS gives.
  const AmdSiFirmwareImage& mc = firmware_->image(FirmwareKind::Mc);
  const bool old_mc = mc.present() && mc.legacy() && mc.word_count() == legacy_words(in.chip, FirmwareKind::Mc);
  in.options = ci_default_options(in.chip, in.device_id, old_mc);
  in.options.sclk_spread = in.options.mclk_spread = image.data_table(amd_atom::data::kASIC_InternalSS_Info).present();
  CiVoltageSetup voltages;
  if (const CiPowerStatus s = ci_voltage_setup(image, in.powerplay, &voltages); s != CiPowerStatus::Ok) [[unlikely]] {
    dpm_status_ = ci_power_status_name(s);
    return;
  }
  ci_apply_voltage_setup(voltages, &in);
  if (const CiPowerStatus s = ci_gpio_pins(image, in.powerplay.platform_caps, &setup->pins); s != CiPowerStatus::Ok) [[unlikely]] {
    dpm_status_ = ci_power_status_name(s);
    return;
  }
  ci_apply_gpio_pins(setup->pins, &in);
  // The boot clocks and voltages (FirmwareInfo) and link (PCIE_LC_SPEED_CNTL / PCIE_LC_LINK_WIDTH_CNTL), the system's PCIe generations.
  const VbiosFacts facts = vbios_->facts();
  in.boot = CiBootState{firmware_info.boot_sclk_10khz, firmware_info.boot_mclk_10khz, firmware_info.boot_vddc_mv, firmware_info.boot_vddci_mv,
                        firmware_info.boot_mvddc_mv, 0, 0};
  uint32_t speed = 0, width = 0;
  (void)access_->indirect_read(IndirectSpace::Pcie, reg::gfx7::kPcieLcSpeedCntl, &speed);
  (void)access_->indirect_read(IndirectSpace::Pcie, reg::gfx7::kPcieLcLinkWidthCntl, &width);
  CiBootLink link;
  link.sclk_10khz = in.boot.sclk_10khz;
  link.mclk_10khz = in.boot.mclk_10khz;
  link.pcie_gen = static_cast<uint8_t>(reg::gfx7::kPcieLcSpeedCntl_LcCurrentDataRate.take(speed));
  link.pcie_lanes = ci_lanes_from_link_width((width & reg::gfx7::kPcieLcLinkWidthCntl_LcLinkWidthRdMask) >>
                                             reg::gfx7::kPcieLcLinkWidthCntl_LcLinkWidthRdShift);
  uint32_t max_speed = 1;
  if (context_.services.pci) {
    AmdSiPcie pcie(*access_, info, *context_.services.pci, context_.pci_device.address);
    const uint32_t gpu = pcie.max_link_speed(context_.pci_device.address);
    const Optional<PciAddress> bridge = pcie.upstream_bridge();
    const uint32_t upstream = bridge ? pcie.max_link_speed(*bridge) : gpu;
    max_speed = gpu < upstream ? gpu : upstream;
  }
  if (const CiPowerStatus s = ci_power_states(*powerplay, link, ci_system_gen_mask(max_speed), &setup->states); s != CiPowerStatus::Ok)
      [[unlikely]] {
    dpm_status_ = ci_power_status_name(s);
    return;
  }
  const CiPowerStates& states = setup->states;
  in.pcie = states.pcie;
  if (states.has_boot && states.boot.level_count != 0) {
    in.boot.state_sclk_10khz = states.boot.levels[0].sclk_10khz;
    in.boot.state_mclk_10khz = states.boot.levels[0].mclk_10khz;
  }
  in.spll_reference_10khz = facts.reference_10khz;
  in.mpll_reference_10khz = facts.memory_reference_10khz != 0 ? facts.memory_reference_10khz : facts.reference_10khz;
  // The clock registers the levels start from.
  namespace g7 = reg::gfx7;
  CiClockRegisters& r = in.clocks;
  r.spll_func_cntl = access_->smc_read(g7::kCgSpllFuncCntl);
  r.spll_func_cntl_2 = access_->smc_read(g7::kCgSpllFuncCntl2);
  r.spll_func_cntl_3 = access_->smc_read(g7::kCgSpllFuncCntl3);
  r.spll_func_cntl_4 = access_->smc_read(g7::kCgSpllFuncCntl4);
  r.spll_spread = access_->smc_read(g7::kCgSpllSpreadSpectrum);
  r.spll_spread_2 = access_->smc_read(g7::kCgSpllSpreadSpectrum2);
  r.dll_cntl = access_->read(g7::kDllCntl);
  r.mclk_pwrmgt_cntl = access_->read(g7::kMclkPwrmgtCntl);
  r.mpll_ad_func_cntl = access_->read(g7::kMpllAdFuncCntl);
  r.mpll_dq_func_cntl = access_->read(g7::kMpllDqFuncCntl);
  r.mpll_func_cntl = access_->read(g7::kMpllFuncCntl);
  r.mpll_func_cntl_1 = access_->read(g7::kMpllFuncCntl1);
  r.mpll_func_cntl_2 = access_->read(g7::kMpllFuncCntl2);
  r.mpll_ss1 = access_->read(g7::kMpllSs1);
  r.mpll_ss2 = access_->read(g7::kMpllSs2);
  in.memory.mc_seq_misc0 = facts_.mc_seq_misc0;
  in.memory.mc_seq_misc5 = access_->read(g7::kMcSeqMisc5);
  in.memory.mc_seq_misc6 = access_->read(g7::kMcSeqMisc6);
  in.memory.mc_seq_misc7 = access_->read(g7::kMcSeqMisc7);
  in.memory.dpg_pipe_stutter_control = access_->read(g7::kDpgPipeStutterControl);
  // No display configuration reaches DPM yet (I1d): the start-up assumes none, as the drivers' NoDisplay does.
  in.memory.active_crtcs = 0;
  // 5.6: the MC register table; a failure turns dynamic AC timing off.
  const McBoard board{Generation::Gfx7, in.device_id, in.revision};
  setup->dynamic_ac_timing = mc_prepare_register_table(*access_, image, board, allocator, &setup->mc) == McRegisterStatus::Ok;
  // 5.11: the internal thermal sensor and the fan.
  const uint8_t thermal = powerplay->header().thermal.type;
  setup->thermal_protection = thermal == amd_atom::pplib::ATOM_PP_THERMALCONTROLLER_CISLANDS ||
                              thermal == amd_atom::pplib::ATOM_PP_THERMALCONTROLLER_EMC2103_WITH_INTERNAL ||
                              thermal == amd_atom::pplib::ATOM_PP_THERMALCONTROLLER_ADT7473_WITH_INTERNAL;
  if (const ThermalStatus s = fan_parameters_from_powerplay(*powerplay, &setup->fan); s != ThermalStatus::Ok) [[unlikely]] {
    dpm_status_ = thermal_status_name(s);
    return;
  }
  setup->xclk_10khz = smc_->timer_reference_khz(facts.reference_khz()) / 10;
  CiPowerStatus s = ci_power_->enable(*setup, firmware_->image(FirmwareKind::Smc), *ci_bios_, *dividers_);
  if (s == CiPowerStatus::Ok) {
    const CiPowerState& run = states.has_performance ? states.performance : states.battery;
    CiAdjustInputs adjust;
    adjust.ac_power = true;
    adjust.dc_max_sclk_10khz = in.powerplay.dc_max_sclk_10khz;
    adjust.dc_max_mclk_10khz = in.powerplay.dc_max_mclk_10khz;
    s = ci_power_->set_power_state(run, adjust);
    if (s != CiPowerStatus::Ok) [[unlikely]] (void)ci_power_->disable();
  }
  if (s != CiPowerStatus::Ok) [[unlikely]] {
    dpm_status_ = s == CiPowerStatus::DpmFailed      ? ci_dpm_status_name(ci_power_->dpm_error())
                  : s == CiPowerStatus::ThermalFailed ? thermal_status_name(ci_power_->thermal_error())
                                                      : ci_power_status_name(s);
    return;
  }
  dpm_status_ = "running";
}

// SouthernSeaIslands.md 15.4 and Dpm.md 1.3 / 4.8 on Tahiti, Pitcairn, Cape Verde, Oland and Hainan: the facts of the SMC tables from the
// video BIOS (PowerPlay with the leakage patch of 4.9, VOLTAGE_OBJECT_INFO, FirmwareInfo's boot values, the MC register table of 4.10) and
// the registers, the start-up, then the PowerPlay performance state (the battery state on a board without one).
void AmdSiDevice::start_si_dpm() {
  if (!vbios_ || !vbios_->loaded()) [[unlikely]] {
    dpm_status_ = "no video BIOS";
    return;
  }
  if (!firmware_ || !firmware_->image(FirmwareKind::Smc).present()) [[unlikely]] {
    dpm_status_ = "no SMC firmware";
    return;
  }
  const ChipInfo& info = chip_info(facts_.identity.chip);
  allocators::IAllocator& allocator = *context_.services.allocator;
  const amd_atom::AmdAtomImage& image = vbios_->atom_image();
  amd_atom::AtomFirmwareInfo firmware_info;
  if (amd_atom::read_firmware_info(image, &firmware_info) != amd_atom::AtomError::None) [[unlikely]] {
    dpm_status_ = "no FirmwareInfo";
    return;
  }
  if (!si_bios_) si_bios_ = UniquePointer<AmdSiAtomSiPmBios>::make(allocator, vbios_->interpreter(), image, *access_, firmware_info.capability);
  if (!si_power_) si_power_ = UniquePointer<AmdSiSiPower>::make(allocator, *access_, *smc_, facts_.identity.chip, facts_.identity.device, nullptr);
  // The setup (with the MC register table), the states and the PowerPlay reader are several KB each: off the stack.
  UniquePointer<SiPowerSetup> setup = UniquePointer<SiPowerSetup>::make(allocator);
  UniquePointer<SiPowerStates> states = UniquePointer<SiPowerStates>::make(allocator);
  UniquePointer<amd_atom::AmdAtomPowerPlay> powerplay = UniquePointer<amd_atom::AmdAtomPowerPlay>::make(allocator);
  if (!si_bios_ || !si_power_ || !setup || !states || !powerplay) [[unlikely]] {
    dpm_status_ = "out of memory";
    return;
  }
  if (powerplay->open(image) != amd_atom::AtomError::None) [[unlikely]] {
    dpm_status_ = "no PowerPlay table";
    return;
  }
  SiDpmFacts& f = setup->facts;
  f.chip = facts_.identity.chip;
  f.device_id = facts_.identity.device;
  f.revision = facts_.identity.revision;
  if (const CiDpmStatus s = ci_powerplay_from_bios(*powerplay, allocator, &f.powerplay); s != CiDpmStatus::Ok) [[unlikely]] {
    dpm_status_ = ci_dpm_status_name(s);
    return;
  }
  // 4.9: the leakage voltages of ids 0xFF01..0xFF04 into the dependency tables and the DC limit.
  AmdSiAtomLeakageBios leakage_bios(vbios_->interpreter(), image);
  const LeakageList leakage = si_leakage_vddc(leakage_bios);
  (void)si_patch_dependency_table(&f.powerplay.vddc_on_sclk, leakage);
  (void)si_patch_dependency_table(&f.powerplay.vddc_on_mclk, leakage);
  f.powerplay.dc_max_vddc = si_level_vddc(f.powerplay.dc_max_vddc, leakage);
  // The voltage tables.
  SiVoltageSetup voltages;
  if (const SiPowerStatus s = si_voltage_setup(image, f.powerplay, &voltages); s != SiPowerStatus::Ok) [[unlikely]] {
    dpm_status_ = si_power_status_name(s);
    return;
  }
  si_apply_voltage_setup(voltages, &f);
  f.options.sclk_spread = f.options.mclk_spread = image.data_table(amd_atom::data::kASIC_InternalSS_Info).present();
  // The boot link (PCIE_LC_SPEED_CNTL / PCIE_LC_LINK_WIDTH_CNTL through the PCIe port space) and the system's PCIe generations.
  namespace g6 = reg::gfx6;
  uint32_t speed = 0, width = 0;
  (void)access_->indirect_read(IndirectSpace::PciePort, g6::kPcieLcSpeedCntl, &speed);
  (void)access_->indirect_read(IndirectSpace::PciePort, g6::kPcieLcLinkWidthCntl, &width);
  const uint8_t boot_gen = static_cast<uint8_t>(g6::kPcieLcSpeedCntl_LcCurrentDataRate.take(speed));
  f.pcie_lanes = ci_lanes_from_link_width((width & g6::kPcieLcLinkWidthCntl_LcLinkWidthRdMask) >> g6::kPcieLcLinkWidthCntl_LcLinkWidthRdShift);
  uint32_t max_speed = 1;
  if (context_.services.pci) {
    AmdSiPcie pcie(*access_, info, *context_.services.pci, context_.pci_device.address);
    const uint32_t gpu = pcie.max_link_speed(context_.pci_device.address);
    const Optional<PciAddress> bridge = pcie.upstream_bridge();
    const uint32_t upstream = bridge ? pcie.max_link_speed(*bridge) : gpu;
    max_speed = gpu < upstream ? gpu : upstream;
  }
  f.system_gen_mask = ci_system_gen_mask(max_speed);
  // The PowerPlay states with the boot values of FirmwareInfo.
  const SiBootValues boot{firmware_info.boot_sclk_10khz, firmware_info.boot_mclk_10khz, firmware_info.boot_vddc_mv, firmware_info.boot_vddci_mv,
                          firmware_info.boot_mvddc_mv, boot_gen};
  if (const SiPowerStatus s = si_power_states(*powerplay, boot, f.system_gen_mask, leakage, states.get()); s != SiPowerStatus::Ok) [[unlikely]] {
    dpm_status_ = si_power_status_name(s);
    return;
  }
  if (const SiPowerStatus s = si_apply_power_states(*states, boot_gen, &f); s != SiPowerStatus::Ok) [[unlikely]] {
    dpm_status_ = si_power_status_name(s);
    return;
  }
  // The references and the clock registers the levels start from.
  const VbiosFacts facts = vbios_->facts();
  f.spll_reference_10khz = facts.reference_10khz;
  f.mpll_reference_10khz = facts.memory_reference_10khz != 0 ? facts.memory_reference_10khz : facts.reference_10khz;
  CiClockRegisters& r = f.clocks;
  r.spll_func_cntl = access_->read(g6::kCgSpllFuncCntl);
  r.spll_func_cntl_2 = access_->read(g6::kCgSpllFuncCntl2);
  r.spll_func_cntl_3 = access_->read(g6::kCgSpllFuncCntl3);
  r.spll_func_cntl_4 = access_->read(g6::kCgSpllFuncCntl4);
  r.spll_spread = access_->read(g6::kCgSpllSpreadSpectrum);
  r.spll_spread_2 = access_->read(g6::kCgSpllSpreadSpectrum2);
  r.dll_cntl = access_->read(g6::kDllCntl);
  r.mclk_pwrmgt_cntl = access_->read(g6::kMclkPwrmgtCntl);
  r.mpll_ad_func_cntl = access_->read(g6::kMpllAdFuncCntl);
  r.mpll_dq_func_cntl = access_->read(g6::kMpllDqFuncCntl);
  r.mpll_func_cntl = access_->read(g6::kMpllFuncCntl);
  r.mpll_func_cntl_1 = access_->read(g6::kMpllFuncCntl1);
  r.mpll_func_cntl_2 = access_->read(g6::kMpllFuncCntl2);
  r.mpll_ss1 = access_->read(g6::kMpllSs1);
  r.mpll_ss2 = access_->read(g6::kMpllSs2);
  f.mc_seq_misc0 = facts_.mc_seq_misc0;
  f.memory = dpm_memory_type(f.mc_seq_misc0);
  f.mc_seq_misc5 = access_->read(g6::kMcSeqMisc5);
  f.mc_seq_misc6 = access_->read(g6::kMcSeqMisc6);
  f.mc_seq_misc7 = access_->read(g6::kMcSeqMisc7);
  f.mc_arb_ramcfg = access_->read(g6::kMcArbRamcfg);
  uint32_t density = 0;
  f.stutter_threshold = mclk_stutter_threshold(f.device_id, f.mc_seq_misc0, read_memory_density(*access_, &density) ? density : 0, true);
  f.max_cu = si_max_cu(f.chip, f.device_id);
  const amd_atom::AtomPplibHeader& header = powerplay->header();
  f.backbias_response_time = header.backbias_time != 0 ? header.backbias_time : kSiBackbiasResponseDefault;
  // The thermal controller of the board (4.11) and the fan.
  const uint8_t thermal = header.thermal.type;
  setup->thermal_protection = thermal == amd_atom::pplib::ATOM_PP_THERMALCONTROLLER_SISLANDS ||
                              thermal == amd_atom::pplib::ATOM_PP_THERMALCONTROLLER_EMC2103_WITH_INTERNAL ||
                              thermal == amd_atom::pplib::ATOM_PP_THERMALCONTROLLER_ADT7473_WITH_INTERNAL;
  f.thermal_protect = setup->thermal_protection ? SiThermalProtect::Internal : SiThermalProtect::None;
  if (const ThermalStatus s = fan_parameters_from_powerplay(*powerplay, &setup->fan); s != ThermalStatus::Ok) [[unlikely]] {
    dpm_status_ = thermal_status_name(s);
    return;
  }
  // PowerTune from the PowerPlay header and the CAC leakage table's voltages.
  SiPowerTunePowerPlay& tune = setup->powertune;
  tune.tdp_limit = header.tdp_limit;
  tune.near_tdp_limit = header.near_tdp_limit;
  tune.sq_ramping_threshold = header.sq_ramping_threshold;
  tune.cac_leakage = header.cac_leakage;
  tune.tdp_od_limit = header.tdp_od_limit;
  tune.load_line_slope = header.load_line_slope;
  setup->leakage_vddc_count = f.powerplay.cac_count < kCiDependencyEntries ? f.powerplay.cac_count : kCiDependencyEntries;
  for (uint32_t i = 0; i < setup->leakage_vddc_count; ++i) setup->leakage_vddc[i] = f.powerplay.cac[i].vddc;
  setup->voltage_response_time_us = header.voltage_time;
  // 4.10: the MC register table; a failure turns dynamic AC timing off.
  const McBoard board{Generation::Gfx6, f.device_id, f.revision};
  setup->dynamic_ac_timing = mc_prepare_register_table(*access_, image, board, allocator, &setup->mc) == McRegisterStatus::Ok;
  setup->xclk_10khz = smc_->timer_reference_khz(facts.reference_khz()) / 10;
  setup->boot = states->boot;
  SiPowerStatus s = si_power_->enable(*setup, firmware_->image(FirmwareKind::Smc), *si_bios_);
  if (s == SiPowerStatus::Ok) {
    // No display configuration reaches DPM yet (I1d): the change assumes none, as the start-up's NoDisplay does.
    const SiStateRequest& run = states->has_performance ? states->performance : states->battery;
    SiChangeInputs inputs;
    inputs.adjust.ac_power = true;
    s = si_power_->set_power_state(run, inputs);
    if (s != SiPowerStatus::Ok) [[unlikely]] (void)si_power_->disable();
  }
  if (s != SiPowerStatus::Ok) [[unlikely]] {
    dpm_status_ = s == SiPowerStatus::DpmFailed      ? si_dpm_status_name(si_power_->dpm_error())
                  : s == SiPowerStatus::ThermalFailed ? thermal_status_name(si_power_->thermal_error())
                                                      : si_power_status_name(s);
    return;
  }
  dpm_status_ = "running";
}

BandwidthClockStatus AmdSiDevice::watermark_clocks(WatermarkClocks* out) {
  if (AmdSiSiPower* power = si_power()) {
    SiPowerState state;
    if (power->snapshot(&state)) {
      DpmLevelClocks levels[kSiMaxPerformanceLevels];
      for (uint32_t i = 0; i < state.level_count; ++i) levels[i] = DpmLevelClocks{state.levels[i].sclk_10khz, state.levels[i].mclk_10khz};
      return watermark_clocks_from_levels(ArrayView<const DpmLevelClocks>(levels, state.level_count), out);
    }
  }
  if (AmdSiCiPower* power = ci_power()) {
    CiPowerState state;
    if (power->snapshot(&state)) {
      DpmLevelClocks levels[kCiStateLevels];
      for (uint32_t i = 0; i < state.level_count; ++i) levels[i] = DpmLevelClocks{state.levels[i].sclk_10khz, state.levels[i].mclk_10khz};
      return watermark_clocks_from_levels(ArrayView<const DpmLevelClocks>(levels, state.level_count), out);
    }
  }
  if (AmdSiKvDpm* dpm = kv_dpm()) {
    KvAdjustedState state;
    KvPlatform platform;
    if (dpm->snapshot(&state, &platform)) return watermark_clocks_kv(state, platform, out);
  }
  const VbiosFacts facts = vbios() ? vbios()->facts() : VbiosFacts();
  return watermark_clocks_current(facts.default_sclk_10khz, facts.default_mclk_10khz, out);
}

IAmdSiDpmSensors* AmdSiDevice::running_sensors() {
  if (AmdSiKvDpm* dpm = kv_dpm()) return dpm;
  if (AmdSiCiPower* power = ci_power()) return power;
  if (AmdSiSiPower* power = si_power()) return power;
  return nullptr;
}

// Section 17's facts of the running engines.
InfoFacts AmdSiDevice::info_facts() {
  namespace g7 = reg::gfx7;
  const ChipInfo& info = chip_info(facts_.identity.chip);
  InfoFacts f;
  f.identity = facts_.identity;
  f.internal_revision = facts_.internal_revision;
  f.external_revision = facts_.external_revision;
  f.memory = facts_.memory;
  f.vram_bytes = facts_.vram_bytes;
  f.vram_lost = vram_lost_;
  // 9.1: the layout the engines were started with (the options were accepted, so the size is a valid one).
  (void)vm_space_layout(options_.engine.vm_size_gib, &f.vm);
  // 15.5: the reference clock and the registers the timer rule reads.
  if (vbios_ && vbios_->loaded()) {
    const VbiosFacts& v = vbios_->facts();
    f.reference_khz = v.reference_khz();
    f.default_sclk_10khz = v.default_sclk_10khz;
    f.default_mclk_10khz = v.default_mclk_10khz;
  }
  if (info.generation == Generation::Gfx6) {
    f.cg_clkpin_cntl = access_->read(g6::kCgClkpinCntl);
    f.cg_clkpin_cntl_2 = access_->read(g6::kCgClkpinCntl2);
  } else if (info.apu) {
    f.general_pwrmgt = access_->smc_read(g7::kGeneralPwrmgt);
  } else {
    f.cg_clkpin_cntl = access_->smc_read(g7::kCgClkpinCntl);
  }
  if (engines_ && engines_->running()) {
    const EngineReport& report = engines_->report();
    f.mc_arb_ramcfg = report.mc_arb_ramcfg;
    f.mc_shared_chmap = report.mc_shared_chmap;
    f.gfx = engines_->gfx_config();
    // What the kernel's own buffers hold: the CPU-visible window less its free space (the firmware's reservation included), and the GART
    // range less what map_buffer() has not handed out.
    AmdSiVram& vram = engines_->vram();
    const uint64_t visible = vram.visible_bytes();
    const uint64_t free = vram.free_bytes();
    f.visible_vram_bytes = visible;
    f.vram_pinned = f.visible_pinned = free < visible ? visible - free : 0;
    AmdSiGart& gart = engines_->gart();
    const uint64_t gart_free = gart.free_bytes();
    f.gtt_bytes = gart.bytes();
    f.gtt_pinned = gart_free < f.gtt_bytes ? f.gtt_bytes - gart_free : 0;
    // start() succeeded only with every ring and IB test passed (7.11): the graphics ring, two compute rings (GFX6 CP rings 1 and 2, GFX7
    // the two MEC queues) and both DMA engines.
    f.engines_running = true;
    f.gfx_ring_ready = true;
    f.compute_rings_ready = 2;
    f.dma_rings_ready = kDmaEngineCount;
  }
  return f;
}

// After a start or a resume: the facts, the VBIOS and the running DPM's sensors handed to the INFO device (made at the first call).
bool AmdSiDevice::publish_info() {
  if (!info_) {
    info_ = UniquePointer<AmdSiInfo>::make(*context_.services.allocator, *access_, firmware_.get());
    if (!info_) [[unlikely]] return false;
  }
  info_->set_facts(info_facts());
  if (vbios_ && vbios_->loaded()) {
    info_->set_vbios(vbios_->image(), &vbios_->strings(), vbios_->facts().firmware_revision);
  } else {
    info_->set_vbios(ConstByteView(), nullptr, 0);
  }
  info_->set_dpm_sensors(running_sensors());
  return true;
}

void AmdSiDevice::stop_dpm() {
  // The INFO device stops reading the sensors before DPM goes.
  if (info_) info_->set_dpm_sensors(nullptr);
  if (kv_dpm_ && kv_dpm_->enabled()) (void)kv_dpm_->disable();
  if (ci_power_ && ci_power_->enabled()) (void)ci_power_->disable();
  if (si_power_ && si_power_->enabled()) (void)si_power_->disable();
  if (kv_dpm_ || ci_power_ || si_power_) dpm_status_ = "off";
}

void AmdSiDevice::stop() {
  if (!access_ && !started_) return;
  if (audio_) audio_->shutdown();
  release();
  status_ = "stopped";
}

void AmdSiDevice::quiesce() {
  if (audio_) audio_->shutdown();
  stop_dpm();
  stop_video();
  __atomic_store_n(&engines_published_, static_cast<AmdSiEngines*>(nullptr), __ATOMIC_RELEASE);
}

bool AmdSiDevice::suspend() {
  if (!started_ || !engines_ || !engines_->running()) return true;   // a probe keeps nothing in the device
  // 15.7: interrupts off, engines halted, RLC stopped, VM off; every buffer goes back (video memory is assumed lost).
  quiesce();
  engines_->stop();
  // The INFO device answers "not running" (no rings, no acceleration) until the resume.
  if (info_) info_->set_facts(info_facts());
  status_ = "suspended";
  return true;
}

const char* recovery_status_name(RecoveryStatus status) {
  switch (status) {
    case RecoveryStatus::NotRunning: return "not running";
    case RecoveryStatus::NotHung: return "not hung";
    case RecoveryStatus::SoftReset: return "soft reset";
    case RecoveryStatus::FullReset: return "full reset";
    case RecoveryStatus::Failed: return "failed";
  }
  return "unknown";
}

uint32_t AmdSiDevice::current_hangs() {
  return detect_hangs(chip_info(facts_.identity.chip).generation, read_hang_status(*access_));
}

RecoveryResult AmdSiDevice::recover(uint32_t extra_hangs) {
  RecoveryResult result;
  if (!started_ || !engines_ || !engines_->running()) return result;
  const ChipInfo& info = chip_info(facts_.identity.chip);
  result.hangs = current_hangs() | (extra_hangs & kHangAll);
  if (result.hangs == 0) {
    result.status = RecoveryStatus::NotHung;
    return result;
  }
  ++recoveries_;
  // Nothing above the engines may touch them while they are reset, and the fast routine stops seeing them. The soft reset runs while the
  // engines' memory is still mapped (a stuck engine's last accesses land in it); the engines then give it back and start again.
  quiesce();
  {
    AmdSiRlc rlc(*access_, facts_.identity.chip);
    AmdSiCp cp(*access_, facts_.identity.chip);
    result.soft = soft_reset(*access_, info, result.hangs, rlc, cp, display_stop(), &engines_->gating());
  }
  engines_->stop();
  if (result.soft.reset_done && resume()) {
    result.hangs_after = current_hangs();
    if (result.hangs_after == 0) {
      result.status = RecoveryStatus::SoftReset;
      return result;
    }
    quiesce();
    engines_->stop();
  }
  // 15.6: the soft reset did not help. DPM is stopped, so BACO is not "supported" (15.6 step 1): the configuration reset, or none on the
  // APUs (amdgpu performs no full reset there and initialises again).
  engines_->stop();
  result.full_reset = true;
  result.full = choose_full_reset(false);
  const char* first = nullptr;
  const char* second = nullptr;
  if (!run_full_reset(result.full, &first, &second)) [[unlikely]] {
    status_text_.clear();
    (void)status_text_.append(first);
    (void)status_text_.append(": ");
    (void)status_text_.append(second);
    status_ = status_text_.c_str();
    if (info_) info_->set_facts(info_facts());
    result.status = RecoveryStatus::Failed;
    return result;
  }
  if (!resume()) [[unlikely]] {
    if (info_) info_->set_facts(info_facts());
    result.status = RecoveryStatus::Failed;
    return result;
  }
  result.hangs_after = current_hangs();
  if (result.hangs_after != 0) [[unlikely]] {
    quiesce();
    engines_->stop();
    if (info_) info_->set_facts(info_facts());
    status_ = "still hung after a full reset";
    result.status = RecoveryStatus::Failed;
    return result;
  }
  result.status = RecoveryStatus::FullReset;
  return result;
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
  start_video();
  start_dpm();
  // 15.7: video memory was lost with the suspend; the INFO device counts it.
  ++vram_lost_;
  if (!publish_info()) [[unlikely]] {
    status_ = "out of memory";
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
