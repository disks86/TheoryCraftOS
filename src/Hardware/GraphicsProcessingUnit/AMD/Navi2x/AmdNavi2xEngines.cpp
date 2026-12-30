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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xEngines.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapiTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xClock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xPcieLink.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xVcn.hpp"

namespace hardware::amd_navi2x {
namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint16_t kConfigBytes = 4096;
constexpr uint16_t kCommandOffset = 0x04;
// FirmwarePspSmu.md 15.4: SMUSVI0_TEL_PLANE0 in SMUIO segment 0.
constexpr uint32_t kSmuSvi0TelPlane0Offset = 0x0004;

// The VCN instances the discovery table lists (identification counts the ones left after harvest; the PSP wants both).
uint8_t listed_vcn_instances(const Navi2xIdentity& id) {
  if (id.vcn_instances == 0) return 0;
  const uint32_t listed = id.vcn_instances + static_cast<uint32_t>(__builtin_popcount(id.vcn_harvest_mask & 3u));
  return static_cast<uint8_t>(listed > 2 ? 2 : listed);
}

}  // namespace

const char* engines_step_name(EnginesStep step) {
  switch (step) {
    case EnginesStep::kNone: return "running";
    case EnginesStep::kBadConfig: return "bad configuration";
    case EnginesStep::kPci: return "PCI function did not enable";
    case EnginesStep::kFwBases: return "no MP0/MP1 in the discovery table";
    case EnginesStep::kVbios: return "no video BIOS";
    case EnginesStep::kPost: return "ASIC_Init failed";
    case EnginesStep::kSmuSetup: return "SMU not usable";
    case EnginesStep::kReset: return "reset before init failed";
    case EnginesStep::kSmuFirmware: return "no SMU firmware";
    case EnginesStep::kPowerPlay: return "bad power-play table";
    case EnginesStep::kOutOfMemory: return "out of memory";
    case EnginesStep::kBringUp: return "bring-up failed";
    case EnginesStep::kLateInit: return "late init failed";
    case EnginesStep::kNotRunning: return "not running";
    case EnginesStep::kSuspend: return "suspend failed";
    case EnginesStep::kResume: return "resume failed";
    case EnginesStep::kInfo: return "INFO facts refused";
    case EnginesStep::kPreOsFb: return "display registers unreadable";
    case EnginesStep::kDisplay: return "display tables refused";
  }
  return "?";
}

AmdNavi2xEngines::AmdNavi2xEngines(amd_core::AmdCoreMmio& mmio, const Navi2xIdentity& id, const IPciBus& pci,
                                   allocators::IAllocator& allocator, driver::ITimeSource& time, const EnginesConfig& config)
    : mmio_(mmio),
      id_(id),
      bus_(pci),
      allocator_(allocator),
      time_(time),
      config_(config),
      pci_(pci, config.address),
      gfx_(mmio, *id.info, id.gc_bases),
      up_(mmio, id, pci_, allocator),
      fw_(mmio, up_.memory()),
      vbios_(allocator),
      power_play_(allocator) {}

bool AmdNavi2xEngines::fail(EnginesStep step) {
  step_ = step;
  status_text_.clear();
  bool ok = status_text_.append(engines_step_name(step));
  // The boot log names what is missing or what refused (contract 8: a missing image is named in status()).
  FixedString<64> missing;
  if (step == EnginesStep::kBringUp) {
    const BringUpError e = up_.error();
    if (e == BringUpError::kPsp && psp_ && !psp_->missing_file().empty()) {
      status_text_.clear();
      ok = status_text_.append("no firmware: ") && status_text_.append(psp_->missing_file());
    } else {
      ok = ok && status_text_.append(": ") && status_text_.append(bring_up_error_name(e));
      // The VCN block says which of its steps refused (a ring outside the bus window, a start, a ring test ...).
      if (e == BringUpError::kVcn && vcn_) ok = ok && status_text_.append(": ") && status_text_.append(vcn_block_step_name(vcn_->step()));
      if (e == BringUpError::kDisplay && display_) {
        ok = ok && status_text_.append(": ") && status_text_.append(display_block_step_name(display_->step()));
        // The engine's start names the step of its own that refused (DMCUB start, DCN bring-up, HPD pins ...).
        const DisplayBlockStep d = display_->step();
        if (d == DisplayBlockStep::kStart || d == DisplayBlockStep::kResume) {
          ok = ok && status_text_.append(": ") && status_text_.append(display_step_name(display_->engine_report().failed));
        }
      }
    }
  } else if (step == EnginesStep::kSmuFirmware && id_.info->smu_firmware && firmware_path(id_.info->smu_firmware, &missing)) {
    status_text_.clear();
    ok = status_text_.append("no firmware: ") && status_text_.append(missing.view());
  }
  if (!ok) [[unlikely]] (void)status_text_.assign(engines_step_name(step));
  stop();
  // The function's decoding and bus mastering go back to what the firmware left (the status half is write-one-to-clear: not written).
  if (command_saved_) {
    bus_.write32(config_.address, kCommandOffset, saved_command_);
    command_saved_ = false;
  }
  step_ = step;
  return false;
}

const char* AmdNavi2xEngines::status() const {
  if (step_ == EnginesStep::kNone) return running_ ? (suspended_ ? "suspended" : "running") : "stopped";
  return status_text_.c_str();
}

bool AmdNavi2xEngines::start() {
  preos_status_ = PreOsFbStatus::kOk;
  preos_ = PreOsFbReport{};
  stop();
  step_ = EnginesStep::kNone;
  if (!config_.table || !config_.firmware || !config_.services || !config_.doorbells || config_.vram_cpu.empty() ||
      config_.vram_bytes == 0 || !config_.table->gc.present || id_.info == nullptr) [[unlikely]] {
    return fail(EnginesStep::kBadConfig);
  }
  const uint32_t command = bus_.read32(config_.address, kCommandOffset);
  if (command == kAllOnes) [[unlikely]] return fail(EnginesStep::kPci);
  saved_command_ = command & 0xFFFFu;
  command_saved_ = true;
  // 1. AmdgpuCore.md 4.3: memory decoding (BAR 0, 2, 5) and bus mastering (the IH and the engines write system memory).
  if (pci_.enable_device() != amd_core::PciStatus::kOk) [[unlikely]] return fail(EnginesStep::kPci);
  // 2. The firmware unit's segment bases.
  if (!fw_.load_bases(*config_.table)) [[unlikely]] return fail(EnginesStep::kFwBases);
  // 3. The video BIOS and 4. the post (discrete chips; the APUs are posted by the system firmware, 7.1 step 3).
  if (!read_vbios()) [[unlikely]] return fail(EnginesStep::kVbios);
  if (!post(false)) [[unlikely]] return fail(EnginesStep::kPost);
  // 5. The SMU's back end and mailboxes, with the VBIOS's scratch base for the BACO exit (FirmwarePspSmu 15.9).
  SmuSetup setup;
  smu_setup_ = prepare_smu(fw_, id_.gc, id_.mp1, id_.thm, id_.info->apu, false, scratch_.scratch_base, &setup);
  if (smu_setup_ != SmuSetupStatus::kOk) [[unlikely]] return fail(EnginesStep::kSmuSetup);
  smu_ = UniquePointer<AmdNavi2xSmu>::make(allocator_, fw_, time_, allocator_, setup);
  if (!smu_) [[unlikely]] return fail(EnginesStep::kOutOfMemory);
  // 6. A discrete chip a previous driver left running is reset first.
  if (!reset_if_needed()) [[unlikely]] return fail(reset_status_ == Navi2xResetStatus::kOk ? EnginesStep::kPost : EnginesStep::kReset);
  // 7. The power-play table (discrete chips).
  if (!build_power_play()) [[unlikely]] return fail(step_ == EnginesStep::kSmuFirmware ? EnginesStep::kSmuFirmware : EnginesStep::kPowerPlay);
  // The pre-OS frame buffer (9.1): read after the post and the reset, as the GMC's software init does, and kept from VRAM offset 0.
  uint64_t reserved_low = config_.reserved_low;
  if (config_.measure_preos) {
    preos_status_ = measure_preos_framebuffer(mmio_, id_, false, config_.vram_bytes, &preos_);
    if (preos_status_ != PreOsFbStatus::kOk) [[unlikely]] return fail(EnginesStep::kPreOsFb);
    reserved_low = preos_.stolen.total();
  }
  // 8. The PSP, the GC and SDMA blocks, the display block, and the bring-up.
  if (!build_blocks()) [[unlikely]] return fail(EnginesStep::kOutOfMemory);
  if (!build_display()) [[unlikely]] return fail(step_);

  BringUpConfig c;
  c.vram_bytes = config_.vram_bytes;
  c.vram_cpu = config_.vram_cpu;
  c.reserved_low = reserved_low;
  c.shader_arrays = config_.table->gc.num_se * config_.table->gc.num_sa_per_se;
  c.doorbells = config_.doorbells;
  c.doorbell_bar_physical = config_.doorbell_bar_physical;
  // 14.2: no message interrupt is delivered to the unit yet (status file, L4), so the IH takes the dummy-read path of a legacy line.
  c.msi = false;
  c.firmware.psp = &psp_->block();
  c.firmware.smu = smu_.get();
  if (power_play_.ready()) {
    c.firmware.smu_inputs = power_play_.smu_inputs();
    c.firmware.smu_table_bytes = power_play_.pptable().size();
  }
  c.gc = gc_.get();
  c.sdma = sdma_.get();
  // 13, 18 item 10: the VCN / JPEG block after SDMA, its rings reached through the bus window of the GMC's software init.
  c.vcn = vcn_ ? vcn_.get() : nullptr;
  c.bus_window = c.vcn != nullptr;
  // 7.1 step 4: the display between the SMU and the graphics core.
  c.display = display_ ? display_.get() : nullptr;
  if (!up_.init(c)) [[unlikely]] return fail(EnginesStep::kBringUp);
  if (!up_.late_init()) [[unlikely]] return fail(EnginesStep::kLateInit);
  // 17: the render node's INFO answers from here on.
  if (!attach_info()) [[unlikely]] return fail(EnginesStep::kInfo);
  running_ = true;
  suspended_ = false;
  command_saved_ = false;
  return true;
}

bool AmdNavi2xEngines::read_vbios() {
  // AtomBios.md 7.1.1: the VRAM copy only on a posted chip (CONFIG_MEMSIZE set by the post).
  const uint32_t memsize = mmio_.read(0x0378C / 4);
  const bool posted = !amd_atom::needs_post_memsize(memsize);
  VbiosSourceInputs in;
  in.mmio = &mmio_;
  in.services = config_.services;
  in.function = config_.address;
  in.identity = &id_;
  in.apu = id_.info->apu;
  AmdNavi2xVbiosSources sources(in);
  vbios_status_ = vbios_.read(sources, posted, config_.removable, id_.info->apu);
  if (vbios_status_ != VbiosStatus::kOk) [[unlikely]] return false;
  atom_error_ = amd_atom::plan_scratch(vbios_.image(), amd_atom::kAmdgpuLegacyScratchBase, false, &scratch_);
  if (atom_error_ != amd_atom::AtomError::None) [[unlikely]] {
    vbios_status_ = VbiosStatus::kNotAtomfirmware;
    return false;
  }
  return true;
}

bool AmdNavi2xEngines::post(bool after_reset) {
  if (id_.info->apu) return true;
  if (!after_reset && !amd_atom::needs_post_scratch(*this, scratch_.scratch_base)) return true;
  // AtomBios.md 7.6 v2.1 step 1: the PSP bootloader must be ready before ASIC_Init (FirmwarePspSmu 6.2).
  ResetContext ctx;
  ctx.mmio = &mmio_;
  ctx.fw_device = &fw_;
  ctx.mp0 = id_.mp0;
  AmdNavi2xReset waiter(ctx);
  if (!waiter.wait_psp_bootloader()) [[unlikely]] {
    atom_error_ = amd_atom::AtomError::Timeout;
    return false;
  }
  if (!ensure_interpreter()) [[unlikely]] return false;
  amd_atom::AtomPostPlan plan;
  plan.form = amd_atom::AtomPostForm::V2_1;
  plan.test = amd_atom::AtomPostTest::Scratch7;
  plan.scratch_base = scratch_.scratch_base;
  if (after_reset) {
    const amd_atom::AtomPostResult r = amd_atom::post_after_reset(*atom_, vbios_.image(), *this, plan);
    atom_error_ = r.error;
  } else {
    atom_error_ = amd_atom::asic_init_v2_1(*atom_, vbios_.image(), 0);   // memflag 0: VRAM is not kept (amdgpu's post)
  }
  if (atom_error_ != amd_atom::AtomError::None) [[unlikely]] return false;
  ++posts_;
  return true;
}

bool AmdNavi2xEngines::ensure_interpreter() {
  if (atom_) return true;
  atom_ = UniquePointer<amd_atom::AmdAtomInterpreter>::make(allocator_, vbios_.image(), atom_host(), time_, allocator_);
  if (!atom_) [[unlikely]] {
    atom_error_ = amd_atom::AtomError::OutOfMemory;
    return false;
  }
  amd_atom::AmdAtomInterpreter::Config ac;
  ac.scratch_bytes = scratch_.scratch_bytes;
  atom_error_ = atom_->initialize(ac);
  if (atom_error_ != amd_atom::AtomError::None) [[unlikely]] {
    atom_ = UniquePointer<amd_atom::AmdAtomInterpreter>();
    return false;
  }
  return true;
}

bool AmdNavi2xEngines::reset_if_needed() {
  if (id_.info->apu) return true;   // 15.1: the test is for discrete chips (the APUs' PSP always runs)
  uint32_t mp0 = 0;
  if (!fw_.segment_base(amd_fw::Ip::Mp0, 0, 0, &mp0)) [[unlikely]] {
    reset_status_ = Navi2xResetStatus::kNotSupported;
    return false;
  }
  if (!reset_needed_before_init(mmio_, mp0, false)) return true;
  ResetContext ctx;
  ctx.mmio = &mmio_;
  ctx.fw_device = &fw_;
  ctx.platform = this;
  ctx.smu = smu_.get();
  ctx.mp0 = id_.mp0;
  // Nothing of the driver runs yet: no PSP ring (mode 1 goes through the SMU), no hub to halt.
  AmdNavi2xReset reset(ctx);
  ResetReport report;
  reset_status_ = reset.reset(choose_reset_method(id_.reset, ResetOption::kAuto, false), &report);
  if (reset_status_ != Navi2xResetStatus::kOk) [[unlikely]] return false;
  reset_before_init_ = true;
  // The reset lost the post (AtomBios.md 7.6: ASIC_Init after a full reset, then the hung flag cleared).
  return post(true);
}

bool AmdNavi2xEngines::build_power_play() {
  if (pptable_layout(id_.mp1) == nullptr) return true;   // the APUs: the firmware owns its tables
  ByteBuffer smc(allocator_);
  FixedString<64> path;
  if (!id_.info->smu_firmware || !firmware_path(id_.info->smu_firmware, &path) || !config_.firmware->read(path.view(), smc)) [[unlikely]] {
    step_ = EnginesStep::kSmuFirmware;
    return false;
  }
  power_play_error_ = power_play_.build_from(vbios_.image(), vbios_.pptable_id(), smc.view(), false, id_.mp1);
  return power_play_error_ == PowerPlayError::kNone;
}

PspFirmwareRequest AmdNavi2xEngines::psp_request() const {
  PspFirmwareRequest r;
  r.mp0 = id_.mp0;
  r.gc = id_.gc;
  r.vcn = id_.vcn;
  r.dcn = id_.dcn;
  r.display = id_.display_pipes != 0;
  r.vcn_instances = listed_vcn_instances(id_);
  r.vcn_harvest = static_cast<uint8_t>(id_.vcn_harvest_mask & 3u);
  // Memory training needs the training data area, whose place the documents do not give (AmdNavi2xPspOwner.cpp); RAS is not enabled.
  r.memory_training = false;
  r.ras = false;
  return r;
}

bool AmdNavi2xEngines::build_blocks() {
  psp_ = make_navi2x_psp(allocator_, *config_.firmware, fw_, time_, *id_.info, psp_request(), this);
  if (!psp_) [[unlikely]] return false;
  GcBlockConfig gc;
  gc.cg_flags = effective_cg_flags(id_, false);
  gc.topology = GfxTopologyInput::from_discovery(config_.table->gc);
  gc.compute_rings = config_.compute_rings;
  gc.gfxoff = smu_.get();
  gc_ = UniquePointer<AmdNavi2xGcBlock>::make(allocator_, gfx_, up_.memory(), allocator_, config_.doorbells, gc);
  SdmaBlockConfig sdma;
  sdma.cg_flags = gc.cg_flags;
  sdma_ = UniquePointer<AmdNavi2xSdmaBlock>::make(allocator_, gfx_, id_, up_.memory(), up_.sdma_platform(), config_.doorbells, sdma);
  if (!gc_ || !sdma_) [[unlikely]] return false;
  if (!config_.video || id_.vcn_present_mask == 0) return true;
  VcnBlockConfig vcn;
  vcn.cg_flags = gc.cg_flags;
  vcn.pg_flags = effective_pg_flags(id_, false);
  // GB_ADDR_CONFIG is read at each engine start: the GC block's golden registers (7.4) run between this point and the VCN start.
  vcn.gb_addr_config_from_register = true;
  vcn.indirect_sram = vcn_indirect_sram(id_.chip, id_.vcn, config_.system_firmware_version);
  vcn_ = UniquePointer<AmdNavi2xVcnBlock>::make(allocator_, id_, mmio_.space(), time_, up_.memory(), allocator_, up_.vcn_platform(), vcn);
  return static_cast<bool>(vcn_);
}

bool AmdNavi2xEngines::build_display() {
  display_atom_error_ = amd_atom::AtomError::None;
  display_status_ = amd_display::AmdDisplayStatus::Ok;
  // A headless part, or the display turned off by the caller.
  if (!config_.display || id_.display_pipes == 0) return true;
  // The APUs' display (DCN 3.0.1 / 3.1.x) goes through the APU display mailbox and another watermark table: not written yet (status
  // file, open gaps); the rest of the device starts without it.
  if (id_.info->apu) return true;
  display_status_ = display_identity(id_, config_.device_id, static_cast<uint8_t>(config_.strap_revision), &display_identity_);
  if (display_status_ != amd_display::AmdDisplayStatus::Ok) [[unlikely]] {
    step_ = EnginesStep::kDisplay;
    return false;
  }
  // DCN 3.0.2 / 3.0.3: DisplayCore's bring-up refuses them on its own register tables (status file, R13); the display stays as the
  // firmware left it and the other blocks start.
  if (display_identity_.identity.version != amd_display::AmdDisplayVersion::Dcn30) return true;
  // 12.16: the display clocks; 12.5 / 12.15: the board's links with their HPD pins (DC_GPIO_HPD_A in the display's segment 2).
  DisplayVbiosClocks clocks;
  display_atom_error_ = display_vbios_clocks(vbios_.image(), &clocks);
  if (display_atom_error_ != amd_atom::AtomError::None) [[unlikely]] {
    step_ = EnginesStep::kDisplay;
    return false;
  }
  UniquePointer<amd_atom::AtomFwDisplayInfo> info = UniquePointer<amd_atom::AtomFwDisplayInfo>::make(allocator_);
  if (!info) [[unlikely]] {
    step_ = EnginesStep::kOutOfMemory;
    return false;
  }
  DisplayBlockConfig dc;
  const uint32_t phys = display_identity_.resources.dig_link_encoders;
  const uint32_t hpd_a = display_identity_.segments.base[kDcGpioHpdASegment] + kDcGpioHpdADword;
  display_atom_error_ = display_links(vbios_.image(), phys, hpd_a, *info, &dc.links);
  if (display_atom_error_ != amd_atom::AtomError::None) [[unlikely]] {
    step_ = EnginesStep::kDisplay;
    return false;
  }
  dc.crystal_khz = clocks.crystal_khz;
  dc.dentist_vco_khz = clocks.dentist_vco_khz;
  dc.vbios = vbios_.bytes();
  dc.seamless_boot = config_.seamless_boot;
  // The command tables DisplayCore's sequences call run on the interpreter ASIC_Init uses.
  if (!ensure_interpreter()) [[unlikely]] {
    display_atom_error_ = atom_error_;
    step_ = atom_error_ == amd_atom::AtomError::OutOfMemory ? EnginesStep::kOutOfMemory : EnginesStep::kDisplay;
    return false;
  }
  display_vbios_ = UniquePointer<AmdNavi2xDisplayVbios>::make(allocator_, *atom_, atom_host(), vbios_.image(), scratch_.scratch_base);
  if (!display_vbios_) [[unlikely]] {
    step_ = EnginesStep::kOutOfMemory;
    return false;
  }
  display_engine_ = UniquePointer<AmdNavi2xDisplayEngine>::make(allocator_, mmio_.space(), time_, display_identity_, *display_vbios_);
  if (!display_engine_) [[unlikely]] {
    step_ = EnginesStep::kOutOfMemory;
    return false;
  }
  display_ = UniquePointer<AmdNavi2xDisplayBlock>::make(allocator_, *display_engine_, up_.memory(), up_.display_platform(), dc);
  if (!display_) [[unlikely]] {
    step_ = EnginesStep::kOutOfMemory;
    return false;
  }
  return true;
}

void AmdNavi2xEngines::firmware_read(const PspFileVersions& versions) {
  file_versions_ = versions;
  if (gc_) gc_->set_firmware(versions.cp);
  if (sdma_) sdma_->set_firmware_version(versions.sdma_version);
}

void AmdNavi2xEngines::set_engine_hung_flag(bool hung) {
  if (scratch_.scratch_base != 0) amd_atom::mark_engine_hung(*this, scratch_.scratch_base, hung);
}

bool AmdNavi2xEngines::read_config(uint32_t offset, uint8_t bytes, uint32_t* value) {
  *value = 0;
  const uint32_t shift = (offset & 3u) * 8;
  if (offset >= kConfigBytes || (bytes != 1 && bytes != 2 && bytes != 4) || (offset & 3u) + bytes > 4) [[unlikely]] return false;
  const uint32_t word = bus_.read32(config_.address, static_cast<uint16_t>(offset & ~3u));
  const uint32_t mask = bytes == 4 ? kAllOnes : (1u << (8 * bytes)) - 1;
  *value = (word >> shift) & mask;
  return true;
}

bool AmdNavi2xEngines::write_config(uint32_t offset, uint8_t bytes, uint32_t value) {
  const uint32_t shift = (offset & 3u) * 8;
  if (offset >= kConfigBytes || (bytes != 1 && bytes != 2 && bytes != 4) || (offset & 3u) + bytes > 4) [[unlikely]] return false;
  const uint16_t at = static_cast<uint16_t>(offset & ~3u);
  uint32_t word = value;
  if (bytes != 4) {
    word = bus_.read32(config_.address, at);
    // The status half of the command dword is write-one-to-clear: a write to the command half must not clear it.
    if (at == 0x04 && shift < 16) word &= 0xFFFFu;
    const uint32_t mask = ((1u << (8 * bytes)) - 1) << shift;
    word = (word & ~mask) | ((value << shift) & mask);
  }
  bus_.write32(config_.address, at, word);
  return true;
}

int32_t AmdNavi2xEngines::temperature_millicelsius() {
  if (!running_ || suspended_ || !smu_ || !up_.smu_started()) return -1;
  return smu_->temperature_millicelsius();
}

bool AmdNavi2xEngines::suspend(bool s0ix) {
  if (!running_ || suspended_) [[unlikely]] {
    step_ = EnginesStep::kNotRunning;
    (void)status_text_.assign(engines_step_name(step_));
    return false;
  }
  // INFO must not reach the engines while they go down: the answers in progress finish first.
  info_.detach();
  if (!up_.suspend(s0ix)) [[unlikely]] {
    // The engines still run: INFO answers again.
    (void)attach_info();
    step_ = EnginesStep::kSuspend;
    (void)status_text_.assign(engines_step_name(step_));
    (void)(status_text_.append(": ") && status_text_.append(bring_up_error_name(up_.error())));
    return false;
  }
  suspended_ = true;
  step_ = EnginesStep::kNone;
  return true;
}

bool AmdNavi2xEngines::resume(bool s0ix) {
  if (!running_ || !suspended_) [[unlikely]] {
    step_ = EnginesStep::kNotRunning;
    (void)status_text_.assign(engines_step_name(step_));
    return false;
  }
  // AtomBios.md 7.4 on resume: a chip that lost power through S3 lost its post too (not in S0ix, where the SoC keeps the GPU powered).
  if (!s0ix && !post(false)) [[unlikely]] {
    step_ = EnginesStep::kPost;
    (void)status_text_.assign(engines_step_name(step_));
    return false;
  }
  // 15.4: VRAM lost its contents through S3 when the reset magic of the GART table changed (the GMC's resume writes the table again).
  if (!s0ix && !up_.reset_magic_intact()) ++vram_lost_;
  if (!up_.resume(s0ix, false)) [[unlikely]] {
    step_ = EnginesStep::kResume;
    (void)status_text_.assign(engines_step_name(step_));
    (void)(status_text_.append(": ") && status_text_.append(bring_up_error_name(up_.error())));
    return false;
  }
  if (!attach_info()) [[unlikely]] {
    step_ = EnginesStep::kInfo;
    (void)status_text_.assign(engines_step_name(step_));
    return false;
  }
  suspended_ = false;
  step_ = EnginesStep::kNone;
  return true;
}

void AmdNavi2xEngines::stop() {
  // INFO first (it waits for the answers in progress), then the bring-up's teardown (it stops the engines and frees their memory), then the objects it used.
  info_.detach();
  up_.fini();
  // The display block first (its destructor stops the engine), then the engine and the command tables it called.
  display_ = UniquePointer<AmdNavi2xDisplayBlock>();
  display_engine_ = UniquePointer<AmdNavi2xDisplayEngine>();
  display_vbios_ = UniquePointer<AmdNavi2xDisplayVbios>();
  vcn_ = UniquePointer<AmdNavi2xVcnBlock>();
  sdma_ = UniquePointer<AmdNavi2xSdmaBlock>();
  gc_ = UniquePointer<AmdNavi2xGcBlock>();
  psp_ = UniquePointer<IAmdNavi2xPspOwner>();
  smu_ = UniquePointer<AmdNavi2xSmu>();
  atom_ = UniquePointer<amd_atom::AmdAtomInterpreter>();
  power_play_.clear();
  running_ = false;
  suspended_ = false;
}

// --- 17: INFO

bool AmdNavi2xEngines::attach_info() {
  info_.detach();
  if (!gc_ || !sdma_ || !config_.table) [[unlikely]] {
    info_status_ = InfoStatus::kBadInput;
    return false;
  }
  InfoFactsInput in;
  in.id = &id_;
  in.gc = &config_.table->gc;
  in.topology = &gc_->topology();
  in.device_id = config_.device_id;
  in.pci_revision = config_.pci_revision;
  in.strap_revision = config_.strap_revision;
  in.gfx_ready = gc_->running();
  in.sdma_ready = sdma_->running();
  in.vcn_ready = vcn_ && vcn_->running();
  in.cp = gc_->firmware();
  in.sdma_firmware = sdma_->firmware_version();
  in.files = &file_versions_;
  uint32_t vcn_bytes = 0, vcn_version = 0;
  if (psp_ && psp_->block().vcn_image(&vcn_bytes, &vcn_version)) in.vcn_firmware = vcn_version;
  if (smu_ && up_.smu_started()) {
    in.smc_version = smu_->smu_version();
    in.gfx_dpm = &smu_->dpm_table(amd_fw::swsmu::Clock::Gfxclk);
    in.uclk_dpm = &smu_->dpm_table(amd_fw::swsmu::Clock::Uclk);
  }
  in.atom = &vbios_.image();
  in.firmware_info = &vbios_.firmware_info();
  // BIOS_SCRATCH_4 follows BIOS_SCRATCH_0 (AtomBios.md 7.5).
  in.bios_scratch4 = scratch_.scratch_base != 0 ? mmio_.read(scratch_.scratch_base + 4) : 0;
  const PcieMasks pcie = pcie_masks(bus_, config_.address);
  in.pcie_gen_mask = pcie.gen_mask;
  in.pcie_mlw_mask = pcie.mlw_mask;
  InfoDeviceFacts facts;
  info_status_ = build_info_facts(in, &facts);
  if (info_status_ != InfoStatus::kOk) [[unlikely]] return false;
  info_attach_ = info_.attach(id_, facts, info_host_);
  return info_attach_ == InfoAttachStatus::kOk;
}

Optional<uint64_t> AmdNavi2xEngines::InfoHost::timestamp() {
  uint64_t ticks = 0;
  if (!read_gpu_clock(e_.mmio_, e_.id_, &ticks)) [[unlikely]] return {};
  return ticks;
}

uint32_t AmdNavi2xEngines::InfoHost::ready_rings(uint32_t hw_ip) {
  namespace d = amd_core::uapi::drm;
  AmdNavi2xGcBlock* gc = e_.gc();
  AmdNavi2xSdmaBlock* sdma = e_.sdma();
  AmdNavi2xVcnBlock* vcn = e_.vcn();
  const bool gc_up = gc && gc->running();
  const bool vcn_up = vcn && vcn->running();
  switch (hw_ip) {
    case d::kAmdgpuHwIpGfx: return gc_up ? kGfxRings : 0;   // 17: graphics pipes 0 and 1
    case d::kAmdgpuHwIpCompute: return gc_up ? gc->compute_rings() : 0;
    case d::kAmdgpuHwIpDma: return sdma && sdma->running() ? sdma->instances() : 0;
    case d::kAmdgpuHwIpVcnDec: return vcn_up ? vcn->instances() : 0;
    case d::kAmdgpuHwIpVcnEnc: {
      if (!vcn_up) return 0;
      uint32_t rings = 0;
      for (uint32_t i = 0; i < vcn->instances(); ++i) {
        if (AmdNavi2xVcnInstance* inst = vcn->instance(i)) rings += inst->encode_rings();
      }
      return rings;
    }
    case d::kAmdgpuHwIpVcnJpeg: {
      if (!vcn_up) return 0;
      AmdNavi2xVcnInstance* first = vcn->instance(0);
      return first && first->has_jpeg() ? 1u : 0u;
    }
    default: return 0;   // no UVD, VCE or VPE on GC 10.3
  }
}

amd_core::AmdInfoMemory AmdNavi2xEngines::InfoHost::memory() {
  // Every buffer the kernel holds is pinned (nothing moves memory), so pinned = in use: VRAM and GART pages not free.
  AmdNavi2xGpuMemory& m = e_.up_.memory();
  amd_core::AmdInfoMemory r;
  r.real_vram = e_.config_.vram_bytes;
  r.visible_vram = e_.config_.vram_cpu.size() < r.real_vram ? e_.config_.vram_cpu.size() : r.real_vram;
  const uint64_t free_vram = m.free_vram_bytes();
  r.vram_pinned = free_vram < r.real_vram ? r.real_vram - free_vram : 0;
  r.visible_pinned = r.vram_pinned < r.visible_vram ? r.vram_pinned : r.visible_vram;
  r.gtt_size = m.gart_pages() * 4096;
  const uint64_t free_gart = m.free_gart_bytes();
  r.gart_pinned = free_gart < r.gtt_size ? r.gtt_size - free_gart : 0;
  r.vram_usage = r.vram_pinned;
  r.visible_vram_usage = r.visible_pinned;
  r.gtt_usage = r.gart_pinned;
  return r;
}

bool AmdNavi2xEngines::InfoHost::hold_gfxoff(bool hold) {
  AmdNavi2xSmu* smu = e_.smu();
  if (!smu || !e_.up_.smu_started()) [[unlikely]] return false;
  return hold ? smu->hold_gfxoff() : smu->release_gfxoff();
}

amd_fw::SmuStatus AmdNavi2xEngines::InfoHost::read_metrics(ByteView out, uint32_t* bytes, amd_fw::MetricsLayout* layout) {
  AmdNavi2xSmu* smu = e_.smu();
  *bytes = 0;
  if (!smu || !e_.up_.smu_started()) [[unlikely]] return amd_fw::SmuStatus::InvalidArgument;
  return smu->copy_metrics(out, bytes, layout);
}

Optional<uint32_t> AmdNavi2xEngines::InfoHost::svi_telemetry() {
  // FirmwarePspSmu.md 15.4: SMUSVI0_TEL_PLANE0 at SMUIO segment 0 offset 0x0004 on the SMU 11 discrete chips; the APUs report their
  // voltages in the metrics table instead (not read here: status file).
  if (e_.id_.info->apu || e_.id_.smuio_segment0 == 0) return {};
  const uint32_t value = e_.mmio_.read(e_.id_.smuio_segment0 + kSmuSvi0TelPlane0Offset);
  if (value == kAllOnes) [[unlikely]] return {};
  return value;
}

}  // namespace hardware::amd_navi2x
