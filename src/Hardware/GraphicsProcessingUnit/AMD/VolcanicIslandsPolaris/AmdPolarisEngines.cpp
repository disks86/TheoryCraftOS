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
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisEngines.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGprInit.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisMcFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisReset.hpp"

namespace hardware::amd_polaris {
namespace {

constexpr uint64_t kKernelVramAlign = 64 * 1024;

uint64_t round_up(uint64_t value, uint64_t align) { return (value + align - 1) & ~(align - 1); }

uint64_t gart_table_bytes(const ChipInfo& info) { return gart_bytes(info) / kGpuPageBytes * 8; }

}  // namespace

const char* engine_stage_name(EngineStage stage) {
  switch (stage) {
    case EngineStage::None: return "not started";
    case EngineStage::Memory: return "memory controller";
    case EngineStage::McFirmware: return "memory controller firmware";
    case EngineStage::Gart: return "GART";
    case EngineStage::Interrupts: return "interrupt ring";
    case EngineStage::SmcStart: return "SMC start";
    case EngineStage::FirmwareLoad: return "firmware load";
    case EngineStage::Graphics: return "graphics block";
    case EngineStage::CommandProcessor: return "command processor";
    case EngineStage::Sdma: return "SDMA";
    case EngineStage::IbTests: return "IB tests";
    case EngineStage::LateInit: return "late init";
    case EngineStage::Running: return "running";
  }
  return "unknown";
}

uint64_t kernel_vram_bytes(const ChipInfo& info) { return round_up(gart_table_bytes(info) + kGpuPageBytes, kKernelVramAlign); }

AmdPolarisEngines::AmdPolarisEngines(allocators::IAllocator& allocator, AmdPolarisAccess& access, driver::IRegisterSpace* doorbells,
                                     driver::IFirmwareSource* firmware)
    : allocator_(allocator),
      access_(access),
      doorbells_(doorbells),
      firmware_source_(firmware),
      firmware_(allocator),
      saved_table_(allocator),
      virt_(access),
      ih_(access, access.info().ih == IhKind::Tonga ? doorbells : nullptr),
      rlc_format_(allocator),
      cp_(access, doorbells),
      sdma_(access, doorbells),
      acp_(access, AcpConfig{}) {}

FirmwareSetStatus AmdPolarisEngines::load_firmware(const Variants& variants) {
  if (!firmware_source_) [[unlikely]] return FirmwareSetStatus::Missing;
  uint32_t up159 = 0;
  if (needs_mc_io_debug_probe(access_.info(), variants)) up159 = access_.indirect_read(IndirectSpace::McIoDebug, reg::kMcIoDebugUp159);
  return firmware_.load(*firmware_source_, access_.info(), variants, up159);
}

bool AmdPolarisEngines::fail(EngineStage stage, const char* detail) {
  stage_ = stage;
  detail_ = detail;
  shutdown_blocks();
  release_memory();
  // 13.5: a failed bring-up gives the exclusive access back (the host would otherwise wait for the release).
  if (virt_.state() == VirtState::InitAccess) (void)virt_.release_init_access();
  stage_ = stage;   // shutdown and release keep the failed step for the status
  return false;
}

bool AmdPolarisEngines::start(const EngineConfig& config) {
  if (stage_ != EngineStage::None) stop();
  if (!firmware_.loaded()) [[unlikely]] return fail(EngineStage::FirmwareLoad, "firmware not read");
  config_ = config;
  return bring_up(false);
}

bool AmdPolarisEngines::bring_up(bool resume) {
  detail_ = "";
  // 13.5 step 1: the guest initialises with exclusive access (after a host or guest reset the state is Idle again).
  if (virt_.active()) {
    const VirtStatus access = virt_.request_init_access();
    if (access != VirtStatus::Done) [[unlikely]] return fail(EngineStage::Memory, virt_status_name(access));
  }
  if (!start_memory(resume)) [[unlikely]] return false;
  if (!start_interrupts(resume)) [[unlikely]] return false;
  if (!start_firmware(resume)) [[unlikely]] return false;
  if (!start_graphics(resume)) [[unlikely]] return false;
  if (!start_sdma(resume)) [[unlikely]] return false;
  if (config_.ib_tests && !run_ib_tests()) [[unlikely]] return false;
  if (!late_init()) [[unlikely]] return false;
  apply_gating(true);
  start_acp(resume);
  if (virt_.active()) {
    const VirtStatus released = virt_.release_init_access();
    if (released != VirtStatus::Done) [[unlikely]] return fail(EngineStage::LateInit, virt_status_name(released));
  }
  stage_ = EngineStage::Running;
  return true;
}

// ------------------------------------------------------------------------------------------------------------------- 7.2, 9

bool AmdPolarisEngines::start_memory(bool resume) {
  const ChipInfo& info = access_.info();
  if (!resume) {
    if (config_.vram == nullptr || (config_.kernel_vram_offset & (kKernelVramAlign - 1)) != 0) [[unlikely]] {
      return fail(EngineStage::Gart, "no VRAM window");
    }
    const uint64_t kernel = kernel_vram_bytes(info);
    const uint64_t window = config_.vram->length();
    if (config_.kernel_vram_offset > window || kernel > window - config_.kernel_vram_offset) [[unlikely]] {
      return fail(EngineStage::Gart, "VRAM window too small");
    }
    if (config_.fb.top <= config_.fb.base || config_.kernel_vram_offset + kernel > config_.fb.top - config_.fb.base + 1) [[unlikely]] {
      return fail(EngineStage::Gart, "kernel VRAM outside the frame buffer");
    }
    if (!place_gart(config_.fb.base, config_.fb.top, gart_bytes(info), &placement_)) [[unlikely]] return fail(EngineStage::Gart, "no room for the GART");
    vm_ = vm_layout(config_.ram_bytes);
    if (!dummy_page_.allocate(allocator_, kGpuPageBytes, kGpuPageBytes, driver::DmaZone::Anywhere)) [[unlikely]] {
      return fail(EngineStage::Gart, "out of memory (dummy page)");
    }
    table_window_.emplace(*config_.vram, config_.kernel_vram_offset, gart_table_bytes(info));
    gart_.emplace(access_, table_window_.value(), config_.fb.base + config_.kernel_vram_offset, placement_, dummy_page_.bus());
  }
  // 7.2 steps 1 and 2.
  gmc_golden_init(access_);
  McAddressMap map;
  map.vram_start = config_.fb.base;
  map.vram_end = config_.fb.top;
  map.scratch_page = config_.fb.base + config_.kernel_vram_offset + round_up(gart_table_bytes(info), kGpuPageBytes);
  map.sriov = virt_.active();
  const McProgramResult programmed = mc_program(access_, map);
  if (programmed != McProgramResult::Ok) [[unlikely]] return fail(EngineStage::Memory, mc_program_result_name(programmed));
  // Step 3 (8.4).
  if (firmware_.has_mc() && !virt_.active()) {
    const McFirmwareResult mc = load_mc_firmware(access_, firmware_.mc(), config_.sriov_capable_bios);
    if (!mc_firmware_ok(mc)) [[unlikely]] return fail(EngineStage::McFirmware, mc_firmware_result_name(mc));
  }
  // Step 4 (9.2): the table first (every entry the dummy entry, or on resume the table as it was), then the contexts.
  if (!resume) {
    if (!gart_.value().initialize()) [[unlikely]] return fail(EngineStage::Gart, "GART table");
  } else if (saved_table_.size() == table_window_.value().length()) {
    driver::RegisterWindow& table = table_window_.value();
    const ConstByteView saved = saved_table_.view();
    for (uint64_t offset = 0; offset + 8 <= saved.size(); offset += 8) {
      uint64_t entry = 0;
      for (uint32_t b = 0; b < 8; ++b) entry |= uint64_t{saved[offset + b]} << (8 * b);
      table.write64(offset, entry);
    }
    hdp_flush(access_);
  }
  GartEnableConfig gart;
  gart.gart = placement_;
  gart.table_mc = gart_.value().table_mc();
  gart.dummy_page = dummy_page_.bus();
  gart.vm = vm_;
  if (!gart_enable(access_, gart)) [[unlikely]] return fail(EngineStage::Gart, "GART enable");
  gart_enabled_ = true;
  set_vm_fault_interrupts(access_, true);
  return true;
}

// ------------------------------------------------------------------------------------------------------------------- 14

void AmdPolarisEngines::on_vm_fault(void* context, const IhEntry& entry) {
  AmdPolarisEngines& self = *static_cast<AmdPolarisEngines*>(context);
  self.counters_.last_fault = read_and_ack_vm_fault(self.access_, entry.source);
  self.counters_.last_fault.vmid = self.counters_.last_fault.vmid != 0 ? self.counters_.last_fault.vmid : entry.vmid;
  ++self.counters_.vm_faults;
}

bool AmdPolarisEngines::start_interrupts(bool resume) {
  if (!resume) {
    const bool carrizo_form = ih_.carrizo_form();
    if (carrizo_form) {
      if (ih_memory_.allocate_carrizo(allocator_, gart_.value(), dummy_page_.bus()) != VmResult::Done) [[unlikely]] {
        return fail(EngineStage::Interrupts, "interrupt ring memory");
      }
    } else if (!ih_memory_.allocate_tonga(allocator_, dummy_page_.bus())) [[unlikely]] {
      return fail(EngineStage::Interrupts, "interrupt ring memory");
    }
  }
  ih_memory_.config().msi = config_.msi;
  ih_memory_.config().doorbell = !ih_.carrizo_form() && doorbells_ != nullptr;
  // The handlers are registered while the ring is off (AmdPolarisIhSources).
  if (!sources_attached_) {
    if (!sdma_.attach_interrupts(sources_)) [[unlikely]] return fail(EngineStage::Interrupts, "SDMA sources");
    if (!cp_.attach_interrupts(sources_)) [[unlikely]] {
      sdma_.detach_interrupts(sources_);
      return fail(EngineStage::Interrupts, "CP sources");
    }
    if (!sources_.add(reg::kSrcGfxPageInvFault, &vm_fault_handler_) || !sources_.add(reg::kSrcGfxMemProtFault, &vm_fault_handler_)) [[unlikely]] {
      sources_.remove(reg::kSrcGfxPageInvFault);
      cp_.detach_interrupts(sources_);
      sdma_.detach_interrupts(sources_);
      return fail(EngineStage::Interrupts, "VM fault sources");
    }
    sources_attached_ = true;
  }
  if (acp_wanted() && !acp_attached_) {
    if (!sources_.add(reg::kSrcAcp, &acp_handler_)) [[unlikely]] return fail(EngineStage::Interrupts, "ACP source");
    acp_attached_ = true;
  }
  if (display_wanted() && !display_attached_ && !attach_display_sources()) [[unlikely]] return fail(EngineStage::Interrupts, "display sources");
  if (virt_.active() && !virt_attached_) {
    if (!virt_.attach_interrupts(sources_)) [[unlikely]] return fail(EngineStage::Interrupts, "SR-IOV mailbox sources");
    virt_attached_ = true;
    virt_.set_interrupts(true);
  }
  if (!ih_.program(ih_memory_.config())) [[unlikely]] return fail(EngineStage::Interrupts, "interrupt ring configuration");
  ih_.enable();
  ih_ready_ = true;
  return true;
}

uint32_t AmdPolarisEngines::process_interrupts() {
  kernel::ScopedMutex guard(interrupt_mutex_);
  if (!ih_ready_) return 0;
  const uint32_t entries = ih_.process(sources_);
  counters_.interrupts += entries;
  // 13.5 step 4: the host announced a function-level reset; the guest waits for it and initialises again.
  if (virt_.flr_pending() && running()) {
    ++counters_.recoveries;
    cp_.graphics().abandon_pending();
    for (uint32_t i = 0; i < cp_.compute_count(); ++i) cp_.compute(i).abandon_pending();
    (void)recover_virtual_locked(true);   // a failure leaves stage() naming the step
    return entries;
  }
  // 14.3: a privileged register or instruction fault stops the offending ring; it is recovered by the 15.6 soft reset.
  const uint64_t faults = cp_.privileged_faults();
  if (faults != faults_seen_ && running()) {
    faults_seen_ = faults;
    (void)recover_graphics_locked();   // a failure leaves stage() naming the step; the rings stay stopped
  }
  return entries;
}

// ------------------------------------------------------------------------------------------------------------------- 8.3

bool AmdPolarisEngines::start_smc() {
  // FirmwarePspSmu.md 7.4: probe; when the SMC does not run, upload and start the image of its key. The pair lock keeps every other user of
  // the SMC index/data pair out while that unit's AmdFwSmc drives it.
  const ChipInfo& info = access_.info();
  amd_fw::AmdFwSmc smc(access_.bar(), amd_fw::smu7_access_layout());
  amd_fw::Smu7State state;
  {
    kernel::ScopedMutex guard(access_.smc_pair_mutex());
    state = amd_fw::smu7_probe(smc);
  }
  if (state.running) return true;
  amd_fw::FirmwareName name;
  if (!amd_fw::smu_file_name(info.fw_chip, amd_fw::IpVersion{}, amd_fw::DeviceId{config_.identity.device, config_.identity.revision},
                             state.hard_key, amd_fw::SigningSuffix::None, &name)) [[unlikely]] {
    return fail(EngineStage::SmcStart, "no SMC image name");
  }
  if (!firmware_.has_smc()) {
    if (!firmware_source_) [[unlikely]] return fail(EngineStage::SmcStart, "no firmware source");
    const FirmwareSetStatus loaded = firmware_.load_smc(*firmware_source_, info, name.view());
    if (loaded != FirmwareSetStatus::Done) [[unlikely]] return fail(EngineStage::SmcStart, firmware_.failed_name());
  }
  amd_fw::SmcStatus status;
  {
    kernel::ScopedMutex guard(access_.smc_pair_mutex());
    status = amd_fw::smu7_start(smc, access_.mailbox(), access_.time(), state, firmware_.smc().payload);
  }
  if (status != amd_fw::SmcStatus::Ok) [[unlikely]] return fail(EngineStage::SmcStart, amd_fw::smc_status_name(status));
  return true;
}

bool AmdPolarisEngines::start_firmware(bool resume) {
  const ChipInfo& info = access_.info();
  if (info.smu == 8) {
    if (!resume || !smu8_.prepared()) {
      const Smu8LoadStatus prepared = smu8_.prepare(allocator_, gart_.value(), firmware_.smu8_images(), info.chip);
      if (prepared != Smu8LoadStatus::Done) [[unlikely]] return fail(EngineStage::FirmwareLoad, smu8_load_status_name(prepared));
    }
    const Smu8LoadStatus loaded = smu8_.load(access_);
    if (loaded != Smu8LoadStatus::Done) [[unlikely]] return fail(EngineStage::FirmwareLoad, smu8_load_status_name(loaded));
    return true;
  }
  if (!start_smc()) [[unlikely]] return false;
  if (!resume || !smu7_.prepared()) {
    Smu7UcodeSet set;
    if (!smu7_ucode_set(firmware_.smu7_images(), virt_.active(), &set)) [[unlikely]] {
      return fail(EngineStage::FirmwareLoad, "CP, RLC or SDMA image");
    }
    const Smu7LoadStatus prepared = smu7_.prepare(allocator_, gart_.value(), set, info.chip, virt_.active());
    if (prepared != Smu7LoadStatus::Done) [[unlikely]] return fail(EngineStage::FirmwareLoad, smu7_load_status_name(prepared));
  }
  const Smu7LoadStatus loaded = smu7_.load(access_);
  if (loaded != Smu7LoadStatus::Done) [[unlikely]] return fail(EngineStage::FirmwareLoad, smu7_load_status_name(loaded));
  return true;
}

// ------------------------------------------------------------------------------------------------------------------- 7.4

bool AmdPolarisEngines::start_graphics(bool restore_mqds) {
  const ChipInfo& info = access_.info();
  const Chip chip = info.chip;
  const bool first = !clear_state_.valid();
  // 7.4.1, 7.4.2.
  apply_gfx_golden(access_, virt_.active());
  const GfxStatus constants = gfx_constants_init(access_, config_.gfx, GfxConstantsOptions{}, &constants_);
  if (constants != GfxStatus::Done) [[unlikely]] return fail(EngineStage::Graphics, gfx_status_name(constants));
  rlc_set_spm_vmid(access_);
  // 7.4.6: the clear-state buffer the RLC points at (power-gating chips) holds the same stream the graphics ring runs.
  const uint32_t cs_dwords = clear_state_dwords();
  if (cs_dwords > sizeof(staging_) / sizeof(staging_[0])) [[unlikely]] return fail(EngineStage::Graphics, "clear state too long");
  if (first && clear_state_.allocate(allocator_, gart_.value(), uint64_t{cs_dwords} * 4) != VmResult::Done) [[unlikely]] {
    return fail(EngineStage::Graphics, "clear-state memory");
  }
  {
    AmdPolarisCommandWriter writer(ArrayView<uint32_t>(staging_, cs_dwords));
    if (!build_clear_state(writer, constants_.raster.first())) [[unlikely]] return fail(EngineStage::Graphics, "clear state");
    const ByteView view = clear_state_.view();
    for (uint32_t i = 0; i < cs_dwords; ++i) store_shared_dword(view, uint64_t{i} * 4, staging_[i]);
    driver::dma_clean(view);
  }
  // 7.4.5: the RLC with its save/restore lists (8.5) and, on Carrizo and Stoney, the CP jump-table buffer.
  RlcSetup setup;
  const RlcPgForm form = rlc_pg_form(chip);
  if (form != RlcPgForm::None) {
    const RlcV2& rlc = firmware_.rlc();
    if (first) {
      if (!rlc_format_.resize(word_count(rlc.format))) [[unlikely]] return fail(EngineStage::Graphics, "out of memory (RLC lists)");
      if (process_register_list_format(rlc.format, rlc_format_.view(), &rlc_layout_) != RlcListError::None) [[unlikely]] {
        return fail(EngineStage::Graphics, "RLC register list");
      }
    }
    setup.clear_state_address = clear_state_.gpu_address();
    setup.clear_state_dwords = cs_dwords;
    setup.rlc = &rlc;
    setup.format = ArrayView<const uint32_t>(rlc_format_.view().data(), rlc_format_.view().size());
    setup.layout = &rlc_layout_;
    if (form == RlcPgForm::Apu) {
      if (first && jump_table_.allocate(allocator_, gart_.value(), cp_jump_table_buffer_bytes(chip)) != VmResult::Done) [[unlikely]] {
        return fail(EngineStage::Graphics, "jump-table memory");
      }
      ConstByteView tables[5];
      const uint32_t count = firmware_.cp_jump_tables(chip, ArrayView<ConstByteView>(tables, 5));
      if (count == 0) [[unlikely]] return fail(EngineStage::Graphics, "CP image without jump table");
      const GfxStatus filled = fill_cp_jump_table(chip, ArrayView<const ConstByteView>(tables, count), jump_table_.view());
      if (filled != GfxStatus::Done) [[unlikely]] return fail(EngineStage::Graphics, gfx_status_name(filled));
      driver::dma_clean(jump_table_.view());
      setup.jump_table_address = jump_table_.gpu_address();
      setup.always_on_cu_mask = constants_.cu.always_on_mask;
    }
  }
  const GfxStatus rlc = rlc_resume(access_, config_.gfx, setup);
  if (rlc != GfxStatus::Done) [[unlikely]] return fail(EngineStage::Graphics, gfx_status_name(rlc));
  // 7.4.7.
  if (first) {
    const CpStatus assigned = cp_.assign(config_.num_kcq);
    if (assigned != CpStatus::Done) [[unlikely]] return fail(EngineStage::CommandProcessor, cp_status_name(assigned));
    if (graphics_memory_.allocate(allocator_, gart_.value(), false) != VmResult::Done ||
        kiq_memory_.allocate(allocator_, gart_.value(), true) != VmResult::Done) [[unlikely]] {
      return fail(EngineStage::CommandProcessor, "ring memory");
    }
    for (uint32_t i = 0; i < cp_.compute_count(); ++i) {
      if (compute_memory_[i].allocate(allocator_, gart_.value(), true) != VmResult::Done) [[unlikely]] {
        return fail(EngineStage::CommandProcessor, "ring memory");
      }
    }
  }
  CpRingConfig compute[kMaxKernelComputeRings];
  for (uint32_t i = 0; i < cp_.compute_count(); ++i) compute[i] = compute_memory_[i].config();
  CpStartConfig start;
  start.gfx = &config_.gfx;
  start.raster = constants_.raster.first();
  start.graphics = &graphics_memory_.config();
  start.kiq = &kiq_memory_.config();
  start.compute = ArrayView<const CpRingConfig>(compute, cp_.compute_count());
  start.restore_mqds = restore_mqds;
  const CpStatus started = cp_.start(start);
  if (started != CpStatus::Done) [[unlikely]] return fail(EngineStage::CommandProcessor, cp_status_name(started));
  cp_started_ = true;
  cp_.set_end_of_pipe_interrupts(true);
  return true;
}

// ------------------------------------------------------------------------------------------------------------------- 13.2

bool AmdPolarisEngines::start_sdma(bool resume) {
  const uint32_t engines = sdma_.engines();
  if (!resume) {
    for (uint32_t e = 0; e < engines; ++e) {
      if (sdma_memory_[e].allocate(allocator_, gart_.value()) != VmResult::Done) [[unlikely]] return fail(EngineStage::Sdma, "ring memory");
    }
  }
  SdmaRingConfig rings[kSdmaMaxEngines];
  SdmaOptions options;
  options.sriov = virt_.active();
  for (uint32_t e = 0; e < engines; ++e) {
    rings[e] = sdma_memory_[e].config();
    options.feature_version[e] = firmware_.sdma(e).feature_version;
  }
  const SdmaStatus started = sdma_.start(ArrayView<const SdmaRingConfig>(rings, engines), options);
  if (started != SdmaStatus::Done) [[unlikely]] return fail(EngineStage::Sdma, sdma_status_name(started));
  sdma_started_ = true;
  sdma_.set_trap_interrupt(true);
  return true;
}

// ------------------------------------------------------------------------------------------------------------------- 10.8, 7.4.8

bool AmdPolarisEngines::run_ib_tests() {
  if (!ib_page_.valid() && ib_page_.allocate(allocator_, gart_.value(), kGprInitIbBytes) != VmResult::Done) [[unlikely]] {
    return fail(EngineStage::IbTests, "IB memory");
  }
  const ByteView ib = ib_page_.view();
  const CpStatus graphics = cp_.graphics().ib_test(ib, ib_page_.gpu_address());
  if (graphics != CpStatus::Done) [[unlikely]] return fail(EngineStage::IbTests, cp_status_name(graphics));
  for (uint32_t i = 0; i < cp_.compute_count(); ++i) {
    const CpStatus compute = cp_.compute(i).ib_test(ib, ib_page_.gpu_address());
    if (compute != CpStatus::Done) [[unlikely]] return fail(EngineStage::IbTests, cp_status_name(compute));
  }
  for (uint32_t e = 0; e < sdma_.engines(); ++e) {
    const SdmaStatus sdma = sdma_.ring(e).ib_test(ib, ib_page_.gpu_address());
    if (sdma != SdmaStatus::Done) [[unlikely]] return fail(EngineStage::IbTests, sdma_status_name(sdma));
  }
  return true;
}

bool AmdPolarisEngines::late_init() {
  cp_.set_fault_interrupts(true);
  if (access_.info().chip != Chip::Carrizo || cp_.compute_count() == 0) return true;
  if (!ib_page_.valid() && ib_page_.allocate(allocator_, gart_.value(), kGprInitIbBytes) != VmResult::Done) [[unlikely]] {
    return fail(EngineStage::LateInit, "IB memory");
  }
  const GprInitStatus gpr = carrizo_gpr_init(access_, cp_.compute(0), ib_page_.view(), ib_page_.gpu_address());
  if (gpr != GprInitStatus::Done) [[unlikely]] return fail(EngineStage::LateInit, gpr_init_status_name(gpr));
  return true;
}

// ------------------------------------------------------------------------------------------------------------------- 15

void AmdPolarisEngines::apply_gating(bool gate) {
  const ChipInfo& info = access_.info();
  if (gate) {
    gating_ = GatingContext{};
    // 13.5: nothing is gated in a virtual function.
    if (config_.gating && !virt_.active()) gating_.features = default_gating_features(info.chip, config_.rev_id, config_.variants);
    gating_.shader_engines = config_.gfx.shader_engines;
    gating_.sh_per_se = config_.gfx.sh_per_se;
    if (!gating_.features.any()) return;
    // 7.4.8: power gating, then clock gating; then the system blocks (15.4). A failure of one block leaves that block ungated and the
    // others as asked: the chip runs either way (the status is not fatal).
    record_gating("power gating on", set_gfx_power_gating(access_, gating_, true, constants_.cu.active));
    record_gating("clock gating on", set_gfx_clock_gating(access_, gating_, true));
    record_gating("system gating on", set_system_clock_gating(access_, gating_, true));
    gated_ = true;
    return;
  }
  if (!gated_) return;
  // 15.6 step 2 order: clocks, then power; the system blocks last.
  record_gating("clock gating off", set_gfx_clock_gating(access_, gating_, false));
  record_gating("power gating off", set_gfx_power_gating(access_, gating_, false, 0));
  record_gating("system gating off", set_system_clock_gating(access_, gating_, false));
  gated_ = false;
}

bool AmdPolarisEngines::acp_wanted() const {
  return config_.acp && AmdPolarisAcp::present(access_.info().chip) && !virt_.active();
}

void AmdPolarisEngines::start_acp(bool resume) {
  if (!acp_wanted()) {
    record_acp(AcpStatus::NotPresent);
    return;
  }
  if (resume && acp_suspended_) {
    acp_suspended_ = false;
    record_acp(acp_.resume());
    return;
  }
  if (acp_.running() || acp_.path() == AcpPath::HdAudio) return;   // a graphics recovery: the ACP was not touched
  acp_.set_config(config_.acp_config);
  record_acp(acp_.start());
}

void AmdPolarisEngines::record_acp(AcpStatus status) {
  kernel::ScopedMutex guard(gating_mutex_);
  gating_record_.acp_status = status;
}

void AmdPolarisEngines::on_acp(void* context, const IhEntry&) {
  AmdPolarisEngines& self = *static_cast<AmdPolarisEngines*>(context);
  const AcpInterrupt interrupt = self.acp_.handle_interrupt();
  ++self.counters_.acp_interrupts;
  if (self.acp_listener_ != nullptr) self.acp_listener_(self.acp_listener_context_, interrupt);
}

bool AmdPolarisEngines::display_wanted() const {
  // 13.5: a virtual function has no display controllers of its own.
  return chip_has_display(access_.info().display) && !virt_.active();
}

bool AmdPolarisEngines::attach_display_sources() {
  for (uint32_t i = 0; i < kDisplayIhSourceCount; ++i) {
    if (!sources_.add(kDisplayIhSources[i], &display_handler_)) [[unlikely]] {
      for (uint32_t j = 0; j < i; ++j) sources_.remove(kDisplayIhSources[j]);
      return false;
    }
  }
  display_attached_ = true;
  return true;
}

void AmdPolarisEngines::detach_display_sources() {
  if (!display_attached_) return;
  for (const uint32_t source : kDisplayIhSources) sources_.remove(source);
  display_attached_ = false;
}

// Called from process_interrupts() with interrupt_mutex_ held.
void AmdPolarisEngines::on_display(void* context, const IhEntry& entry) {
  AmdPolarisEngines& self = *static_cast<AmdPolarisEngines*>(context);
  DisplayInterrupt interrupt;
  if (!decode_display_interrupt(entry, &interrupt)) [[unlikely]] {
    ++self.counters_.display_unrecognised;
    return;
  }
  ++self.counters_.display_interrupts;
  if (self.display_listener_ != nullptr) self.display_listener_(self.display_listener_context_, interrupt);
}

void AmdPolarisEngines::record_gating(const char* step, GatingStatus status) {
  if (status == GatingStatus::Done) return;
  kernel::ScopedMutex guard(gating_mutex_);
  ++gating_record_.gating_failures;
  gating_record_.last_gating_status = status;
  gating_record_.last_gating_step = step;
}

// 13.5 steps 3 and 4: the function is reset by the host (asked for, or announced by an FLR notification), which loses the state of
// every block and possibly VRAM: the GART table is kept in system memory, the blocks are stopped, the reset awaited, and the whole
// bring-up runs again as after a resume (the MQDs as saved). Called with interrupt_mutex_ held.
bool AmdPolarisEngines::recover_virtual_locked(bool host) {
  save_gart_table();
  shutdown_blocks();
  gated_ = false;
  const VirtStatus reset = host ? virt_.host_flr_recovery() : virt_.request_reset();
  if (reset != VirtStatus::Done) [[unlikely]] return fail(EngineStage::Memory, virt_status_name(reset));
  if (!table_window_.has_value() || saved_table_.size() != table_window_.value().length()) [[unlikely]] {
    return fail(EngineStage::Gart, "GART table not saved");
  }
  return bring_up(true);
}

bool AmdPolarisEngines::recover_graphics() {
  kernel::ScopedMutex guard(interrupt_mutex_);
  return recover_graphics_locked();
}

bool AmdPolarisEngines::recover_graphics_locked() {
  if (!cp_started_) [[unlikely]] return false;
  ++counters_.recoveries;
  cp_.graphics().abandon_pending();
  for (uint32_t i = 0; i < cp_.compute_count(); ++i) cp_.compute(i).abandon_pending();
  // 13.5 step 3: a guest does not reset the block itself; it asks the host for a function-level reset.
  if (virt_.active()) return recover_virtual_locked(false);
  cp_.set_end_of_pipe_interrupts(false);
  const GfxResetReport report = gfx_soft_reset(access_, cp_, config_.gfx, gating_);
  (void)report;   // steps 4 to 7 ran whatever it says; step 8 decides
  gated_ = false;
  cp_started_ = false;
  stage_ = EngineStage::Graphics;
  // Step 8: 7.4 again (the MQDs as saved), the late steps and the gating.
  if (!start_graphics(true)) [[unlikely]] return false;
  if (!late_init()) [[unlikely]] return false;
  apply_gating(true);
  stage_ = EngineStage::Running;
  return true;
}

// ------------------------------------------------------------------------------------------------------------------- 7.6, 15.7

void AmdPolarisEngines::shutdown_blocks() {
  // 13.4 before everything else: the ACP's power-off goes through the SMU. A suspended ACP stays as suspend() left it.
  if (!acp_suspended_ && (acp_.running() || acp_.path() == AcpPath::HdAudio)) record_acp(acp_.stop());
  apply_gating(false);
  if (cp_started_) {
    cp_.set_end_of_pipe_interrupts(false);
    (void)cp_.stop(config_.gfx, gating_.features.any());   // every step runs; the result only says a wait ran out
    cp_started_ = false;
  }
  if (sdma_started_) {
    sdma_.set_trap_interrupt(false);
    sdma_.stop();
    sdma_started_ = false;
  }
  if (ih_ready_) {
    ih_.disable();
    ih_ready_ = false;
  }
  if (gart_enabled_) {
    set_vm_fault_interrupts(access_, false);
    gart_disable(access_);
    gart_enabled_ = false;
  }
  stage_ = EngineStage::None;
}

void AmdPolarisEngines::release_memory() {
  detach_display_sources();
  if (acp_attached_) {
    sources_.remove(reg::kSrcAcp);
    acp_attached_ = false;
  }
  acp_suspended_ = false;
  if (virt_attached_) {
    virt_.set_interrupts(false);
    virt_.detach_interrupts(sources_);
    virt_attached_ = false;
  }
  if (sources_attached_) {
    sources_.remove(reg::kSrcGfxPageInvFault);
    sources_.remove(reg::kSrcGfxMemProtFault);
    cp_.detach_interrupts(sources_);
    sdma_.detach_interrupts(sources_);
    sources_attached_ = false;
  }
  ib_page_.release();
  for (AmdPolarisSdmaRingMemory& memory : sdma_memory_) memory.release();
  graphics_memory_.release();
  kiq_memory_.release();
  for (AmdPolarisCpRingMemory& memory : compute_memory_) memory.release();
  jump_table_.release();
  clear_state_.release();
  rlc_format_.clear();
  smu7_.release();
  smu8_.release();
  ih_memory_.release();
  gart_.reset();
  table_window_.reset();
  dummy_page_.release();
  saved_table_.clear();
}

void AmdPolarisEngines::stop() {
  // 13.5 step 2: the teardown runs with exclusive access. Without it (the host does not answer) the blocks are stopped all the same.
  const bool fini = virt_.state() == VirtState::Running && virt_.request_fini_access() == VirtStatus::Done;
  shutdown_blocks();
  release_memory();
  if (fini) (void)virt_.release_fini_access();   // nothing is left to undo if the host does not take it
}

void AmdPolarisEngines::save_gart_table() {
  if (table_window_.has_value()) {
    driver::RegisterWindow& table = table_window_.value();
    saved_table_.clear();
    const uint64_t bytes = table.length();
    if (saved_table_.put_zeros(bytes)) {
      const ByteView out = saved_table_.writable_view();
      for (uint64_t offset = 0; offset + 8 <= bytes; offset += 8) {
        const uint64_t entry = table.read64(offset);
        for (uint32_t b = 0; b < 8; ++b) out[offset + b] = static_cast<uint8_t>(entry >> (8 * b));
      }
    } else {
      saved_table_.clear();   // out of memory: resume rebuilds nothing and fails the GART step
    }
  }
}

void AmdPolarisEngines::suspend() {
  if (stage_ != EngineStage::Running) return;
  // The MQDs are kept by the rings (AmdPolarisCpRing::mqd()); the GART table goes to system memory, as VRAM may lose its power.
  save_gart_table();
  // 13.4: I2S stops its streams and the block; HD audio powers the ACP on for the suspend.
  if (acp_.running() || acp_.path() == AcpPath::HdAudio) {
    record_acp(acp_.suspend());
    acp_suspended_ = true;
  }
  const bool fini = virt_.state() == VirtState::Running && virt_.request_fini_access() == VirtStatus::Done;
  shutdown_blocks();
  if (fini) (void)virt_.release_fini_access();
  stage_ = EngineStage::None;
  suspended_ = true;
}

bool AmdPolarisEngines::resume() {
  if (!suspended_ || !gart_.has_value()) [[unlikely]] return false;
  suspended_ = false;
  if (saved_table_.size() != table_window_.value().length()) [[unlikely]] return fail(EngineStage::Gart, "GART table not saved");
  return bring_up(true);
}

}  // namespace hardware::amd_polaris
