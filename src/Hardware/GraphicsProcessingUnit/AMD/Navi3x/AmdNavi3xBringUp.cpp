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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xBringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwIdentify.hpp"

namespace hardware::amd_navi3x {

const char* bring_up_error_name(BringUpError error) {
  switch (error) {
    case BringUpError::kNone: return "none";
    case BringUpError::kBadConfig: return "bad configuration";
    case BringUpError::kMissingIp: return "IP block missing from discovery";
    case BringUpError::kNbio: return "NBIO indirect pair";
    case BringUpError::kNeedsReset: return "needs a reset before init";
    case BringUpError::kResetFailed: return "reset before init failed";
    case BringUpError::kPostFailed: return "POST after the reset failed";
    case BringUpError::kResetCheck: return "reset check unanswered";
    case BringUpError::kFirmware: return "firmware";
    case BringUpError::kNoMemory: return "out of memory";
    case BringUpError::kSequencer: return "block bring-up";
    case BringUpError::kSmuImage: return "SMU image not loaded";
    case BringUpError::kNotInitialized: return "not initialized";
  }
  return "unknown";
}

namespace {

ArrayView<const uint32_t> bases_of(const amd_core::IpEntry& entry) {
  const uint32_t n = entry.base_count < amd_core::kMaxSegments ? entry.base_count : amd_core::kMaxSegments;
  return ArrayView<const uint32_t>(entry.base, n);
}

}  // namespace

AmdNavi3xBringUp::AmdNavi3xBringUp(amd_core::AmdCoreMmio& mmio, driver::IRegisterSpace& registers, IIhBusMaster& bus,
                                   driver::ITimeSource& time, allocators::IAllocator& allocator)
    : mmio_(mmio), registers_(registers), bus_(bus), time_(time), allocator_(allocator), memory_(allocator), firmware_(allocator) {}

bool AmdNavi3xBringUp::check_reset_before_init() {
  const amd_core::IpEntry* mp0 = config_.table->find(amd_core::Ip::kMp0);
  const amd_core::IpEntry* mp1 = config_.table->find(amd_core::Ip::kMp1);
  if (!mp0 || mp0->base_count == 0 || !mp1) [[unlikely]] return fail(BringUpError::kResetCheck);
  const Optional<bool> reset = AmdNavi3xNbio::needs_reset_before_init(mmio_, mp0->base[0], config_.s3_resume, time_);
  if (!reset.has_value()) [[unlikely]] return fail(BringUpError::kResetCheck);
  if (!reset.value()) return true;
  c2pmsg81_ = mmio_.read(mp0->base[0] + AmdNavi3xNbio::kMp0C2pmsg81);
  if (!config_.reset_host) [[unlikely]] return fail(BringUpError::kNeedsReset);
  // 15.4 mode 1 through the SMU (the discrete chips' default), with nothing else of the device up: the mailbox only.
  uint32_t memsize_word = 0;
  if (smu_->prepare(mp1->version, false) != SmuStep::kNone || !nbio_->word(nbio_->registers().memsize, &memsize_word)) [[unlikely]] {
    reset_status_ = ResetStatus::kNotSupported;
    return fail(BringUpError::kResetFailed);
  }
  reset_done_ = true;
  reset_status_ = smu_->reset(amd_core::ResetMethod::kMode1, false, mmio_, *config_.reset_host, memsize_word, &reset_report_);
  if (reset_status_ != ResetStatus::kOk) [[unlikely]] return fail(BringUpError::kResetFailed);
  // AmdgpuCore.md 7.5 rule 4: a reset was just done, so the GPU is POSTed (the reset already waited for the PSP bootloader).
  if (!config_.post || !config_.post->post_after_reset()) [[unlikely]] return fail(BringUpError::kPostFailed);
  // The bootloader's mark must be gone now; a chip still dirty after a full reset is not brought up.
  const Optional<bool> again = AmdNavi3xNbio::needs_reset_before_init(mmio_, mp0->base[0], false, time_);
  if (!again.has_value()) [[unlikely]] return fail(BringUpError::kResetCheck);
  if (again.value()) [[unlikely]] {
    c2pmsg81_ = mmio_.read(mp0->base[0] + AmdNavi3xNbio::kMp0C2pmsg81);
    return fail(BringUpError::kNeedsReset);
  }
  return true;
}

bool AmdNavi3xBringUp::build(const BringUpConfig& config) {
  const ChipInfo& chip = *config.chip;
  const amd_core::DiscoveryTable& table = *config.table;
  const amd_core::IpEntry* gc = table.find(amd_core::Ip::kGc);
  const amd_core::IpEntry* nbio = table.find(amd_core::Ip::kNbio);
  const amd_core::IpEntry* mmhub = table.find(amd_core::Ip::kMmhub);
  const amd_core::IpEntry* osssys = table.find(amd_core::Ip::kOsssys);
  const amd_core::IpEntry* mp0 = table.find(amd_core::Ip::kMp0);
  const amd_core::IpEntry* mp1 = table.find(amd_core::Ip::kMp1);
  const amd_core::IpEntry* sdma = table.find(amd_core::Ip::kSdma0);
  if (!gc || !nbio || !mmhub || !osssys || !mp0 || !mp1 || !sdma) [[unlikely]] return fail(BringUpError::kMissingIp);
  const NbioModel model = nbio_model(nbio->version);
  const reg::hub::HubTable* hub_table = mmhub_table(mmhub->version);
  if (model == NbioModel::kUnknown || !hub_table) [[unlikely]] return fail(BringUpError::kMissingIp);

  // NBIO first: its indirect pair carries SMN for the firmware unit and the PCIE pair for registers past the BAR.
  nbio_ = UniquePointer<AmdNavi3xNbio>::make(allocator_, mmio_, model, bases_of(*nbio));
  if (!nbio_) [[unlikely]] return fail(BringUpError::kNoMemory);
  if (nbio_->configure_indirect() != NbioStatus::kOk) [[unlikely]] return fail(BringUpError::kNbio);

  // The firmware unit's device and the SMU over it (the 7.2 step 6 reset below needs the SMU's mailbox).
  fw_device_ = UniquePointer<AmdNavi3xFwDevice>::make(allocator_, registers_, table, *nbio_, static_cast<IHdpFlush&>(*this), memory_,
                                                      uint64_t{config.vram_mib} << 20, chip.apu);
  if (fw_device_) smu_ = UniquePointer<AmdNavi3xSmu>::make(allocator_, *fw_device_, time_, allocator_);
  if (!fw_device_ || !smu_) [[unlikely]] return fail(BringUpError::kNoMemory);

  // 7.2 step 6, discrete chips only.
  if (!chip.apu && !check_reset_before_init()) [[unlikely]] return false;

  // The firmware files (contract 12: a missing file fails start cleanly, before the hardware is touched further).
  FirmwareSetInputs fw;
  fw.chip = &chip;
  fw.gc = gc->version;
  fw.sdma = sdma->version;
  fw.mp0 = mp0->version;
  fw.mp1 = mp1->version;
  fw.board = FirmwareBoard{config.device_id, config.pci_revision};
  fw.load = config.load;
  if (amd_core::firmware_variant_applies(mp0->version, true, false) && mp0->base_count > 0) {
    const uint32_t c2pmsg63 = mmio_.read(mp0->base[0] + amd_core::kMpaspC2pmsg63);
    fw.variant = amd_core::firmware_variant(mp0->version, true, false, c2pmsg63);
    fw.signing = amd_fw::signing_suffix(c2pmsg63).suffix;
  }
  firmware_error_ = firmware_.load(*config.firmware, fw);
  if (firmware_error_ == FirmwareSetError::kNoMemory) [[unlikely]] return fail(BringUpError::kNoMemory);
  if (firmware_error_ != FirmwareSetError::kNone) [[unlikely]] return fail(BringUpError::kFirmware);
  psp_images_ = PspImages{};
  psp_images_.gc = &firmware_.gc();
  psp_images_.sos = firmware_.psp_container();
  psp_images_.ta = firmware_.ta();
  psp_images_.asd = firmware_.asd();
  psp_images_.smu = firmware_.smu_image();

  // The gating views of HDP, MMHUB and ATHUB (15.1), where the table has them.
  if (const amd_core::IpEntry* hdp = table.find(amd_core::Ip::kHdp)) {
    hdp_gating_ = UniquePointer<GatingBlock>::make(allocator_, GatingBlock{registers_, bases_of(*hdp), hdp->version});
    if (!hdp_gating_) [[unlikely]] return fail(BringUpError::kNoMemory);
  }
  mmhub_gating_ = UniquePointer<GatingBlock>::make(allocator_, GatingBlock{registers_, bases_of(*mmhub), mmhub->version});
  if (!mmhub_gating_) [[unlikely]] return fail(BringUpError::kNoMemory);
  if (const amd_core::IpEntry* athub = table.find(amd_core::Ip::kAthub)) {
    athub_gating_ = UniquePointer<GatingBlock>::make(allocator_, GatingBlock{registers_, bases_of(*athub), athub->version});
    if (!athub_gating_) [[unlikely]] return fail(BringUpError::kNoMemory);
  }

  common_config_ = CommonBlockConfig{};
  common_config_.chip = &chip;
  common_config_.init.nbio = nbio->version;
  common_config_.init.discrete = !chip.apu;
  common_config_.init.aspm = config.aspm;
  if (const amd_core::IpEntry* pcie = table.find(amd_core::Ip::kPcie)) common_config_.init.pcie = pcie->version;
  common_config_.doorbell_bus = config.doorbell_bus;
  common_config_.hdp = hdp_gating_.get();

  gmc_config_ = GmcBlockConfig{};
  gmc_config_.chip = &chip;
  gmc_config_.gc = gc->version;
  gmc_config_.pci_revision = config.pci_revision;
  gmc_config_.vram_mib = config.vram_mib;
  gmc_config_.plan.apu = chip.apu;
  gmc_config_.plan.gc = gc->version;
  gmc_config_.vram_cpu = config.vram_cpu;
  gmc_config_.reserved_bytes = config.reserved_bytes;
  gmc_config_.mmhub = mmhub_gating_.get();
  gmc_config_.athub = athub_gating_.get();

  ih_config_ = IhBlockConfig{};
  ih_config_.psp_load = true;
  ih_config_.msi = config.msi;
  ih_config_.doorbells = config.doorbells;

  psp_config_ = PspBlockConfig{};
  psp_config_.chip = &chip;
  psp_config_.mp0 = mp0->version;
  psp_config_.display_hardware = table.find(amd_core::Ip::kDce) != nullptr;

  mmhub_ = UniquePointer<AmdNavi3xHub>::make(allocator_, registers_, *hub_table, HubKind::kMm, bases_of(*mmhub));
  ih_ = UniquePointer<AmdNavi3xIh>::make(allocator_, mmio_, *nbio_, chip, osssys->version, bases_of(*osssys), bus_);
  if (!mmhub_ || !ih_) [[unlikely]] return fail(BringUpError::kNoMemory);
  if (!ih_->supported()) [[unlikely]] return fail(BringUpError::kMissingIp);
  common_ = UniquePointer<AmdNavi3xCommonBlock>::make(allocator_, *nbio_, common_config_);
  gmc_ = UniquePointer<AmdNavi3xGmcBlock>::make(allocator_, *mmhub_, memory_, static_cast<IHdpFlush&>(*this), time_, gmc_config_);
  ih_block_ = UniquePointer<AmdNavi3xIhBlock>::make(allocator_, *ih_, memory_, mmio_, static_cast<IIhWritebackSource&>(*this), ih_config_);
  if (!common_ || !gmc_ || !ih_block_) [[unlikely]] return fail(BringUpError::kNoMemory);
  psp_ = UniquePointer<AmdNavi3xPspBlock>::make(allocator_, *fw_device_, time_, psp_images_, psp_config_);
  if (!psp_) [[unlikely]] return fail(BringUpError::kNoMemory);

  // The SMU block: the MP1 and THM versions, the VCN / JPEG instances for the APU power-up (JPEG is part of each VCN instance on GC 11),
  // and the board facts of the caller.
  smu_config_ = SmuBlockConfig{};
  smu_config_.mp1 = mp1->version;
  if (const amd_core::IpEntry* thm = table.find(amd_core::Ip::kThm)) smu_config_.thm = thm->version;
  smu_config_.apu = chip.apu;
  const uint32_t vcn_count = table.instance_count(amd_core::kIpHardwareId[static_cast<uint32_t>(amd_core::Ip::kVcn)]);
  const uint8_t vcns = static_cast<uint8_t>(vcn_count < kMaxMmInstances ? vcn_count : kMaxMmInstances);
  const amd_core::HarvestState harvest =
      amd_core::discovery_harvest(table, amd_core::PciIdentity{0x1002, config.device_id, config.pci_revision, 0x03, 0x00});
  smu_config_.smu.vcn_instances = vcns;
  smu_config_.smu.jpeg_instances = harvest.vcn_jpeg_disabled ? 0 : vcns;
  smu_config_.smu.vcn_harvest = static_cast<uint8_t>(harvest.vcn & 0x3);
  smu_config_.smu.jpeg_harvest = static_cast<uint8_t>(harvest.vcn & 0x3);
  smu_config_.smu.psp_loaded = true;
  smu_config_.smu.display_driver = config.display_driver;
  smu_config_.smu.smc_dpm_info = config.smc_dpm_info;
  smu_config_.smu.pcie_cap = config.pcie_cap;
  smu_config_.smu.bios_scratch0_dword = config.bios_scratch0_dword;
  smu_block_ = UniquePointer<AmdNavi3xSmuBlock>::make(allocator_, *smu_, smu_config_);
  if (!smu_block_) [[unlikely]] return fail(BringUpError::kNoMemory);

  // The GC block: the chip, the parsed CP / MES / RLC files, the gc_info limits, the SDMA instances for the trap enables of 7.3 step 16.
  gc_config_ = GcBlockConfig{};
  gc_config_.chip = &chip;
  gc_config_.gc = gc->version;
  gc_config_.firmware = &firmware_.gc();
  gc_config_.limits = GcLimits{table.gc.num_se, table.gc.num_sa_per_se, table.gc.num_rb_per_se, table.gc.max_cu_per_sa};
  gc_config_.load = config.load;
  const uint32_t sdmas = table.instance_count(amd_core::kIpHardwareId[static_cast<uint32_t>(amd_core::Ip::kSdma0)]);
  gc_config_.sdma_instances = sdmas < 2 ? sdmas : 2;
  gc_config_.doorbells = config.doorbells;
  gc_config_.nbio = nbio_.get();
  gc_block_ = UniquePointer<AmdNavi3xGcBlock>::make(allocator_, registers_, mmio_, memory_, *gmc_, static_cast<IIhWritebackSource&>(*this),
                                                    static_cast<IHdpFlush&>(*this), time_, allocator_, gc_config_);
  if (!gc_block_) [[unlikely]] return fail(BringUpError::kNoMemory);

  // The SDMA block: every SDMA instance the table lists (at most two on GC 11), over the GC block's register access.
  sdma_config_ = SdmaBlockConfig{};
  sdma_config_.instances = gc_config_.sdma_instances;
  sdma_config_.doorbells = config.doorbells;
  sdma_config_.nbio = nbio_.get();
  sdma_block_ = UniquePointer<AmdNavi3xSdmaBlock>::make(allocator_, gc_block_->gc(), mmio_, memory_, static_cast<IIhWritebackSource&>(*this),
                                                        time_, allocator_, sdma_config_);
  if (!sdma_block_) [[unlikely]] return fail(BringUpError::kNoMemory);

  // The MES block: the scheduler pipe over the GC block's KIQ, with discovery's GC / MMHUB / OSSSYS segment bases (10.2).
  mes_config_ = MesBlockConfig{};
  mes_config_.chip = &chip;
  mes_config_.gc = gc->version;
  mes_config_.sdma_instances = gc_config_.sdma_instances;
  mes_config_.gc_bases = bases_of(*gc);
  mes_config_.mmhub_bases = bases_of(*mmhub);
  mes_config_.osssys_bases = bases_of(*osssys);
  mes_config_.event_log_bytes = config.mes_event_log_bytes;
  mes_config_.doorbells = config.doorbells;
  mes_block_ = UniquePointer<AmdNavi3xMesBlock>::make(allocator_, *gc_block_, mmio_, memory_, static_cast<IIhWritebackSource&>(*this), time_,
                                                      allocator_, mes_config_);
  if (!mes_block_) [[unlikely]] return fail(BringUpError::kNoMemory);
  list_[0] = common_.get();
  list_[1] = gmc_.get();
  list_[2] = ih_block_.get();
  list_[kPspIndex] = psp_.get();
  list_[kSmuIndex] = smu_block_.get();
  list_[kGcIndex] = gc_block_.get();
  list_[kSdmaIndex] = sdma_block_.get();
  list_[kMesIndex] = mes_block_.get();
  sequencer_ = UniquePointer<amd_core::AmdCoreBringUp>::make(allocator_, ArrayView<amd_core::IAmdBlock* const>(list_, kBlocks),
                                                             static_cast<amd_core::IBringUpPlatform&>(*this), true, false);
  if (!sequencer_) [[unlikely]] return fail(BringUpError::kNoMemory);
  return true;
}

bool AmdNavi3xBringUp::init(const BringUpConfig& config) {
  if (initialized_) return true;
  error_ = BringUpError::kNone;
  result_ = amd_core::BringUpResult{};
  c2pmsg81_ = 0;
  reset_done_ = false;
  reset_status_ = ResetStatus::kOk;
  reset_report_ = ResetReport{};
  // GC 11 on bare metal loads its firmware through the PSP (Navi3x.md 7.1 step 4); the direct and backdoor paths are debug options that
  // this bring-up does not offer.
  if (!config.chip || !config.table || config.vram_cpu.empty() || !config.doorbells || !config.firmware ||
      config.load != amd_core::FirmwareLoadMethod::kPsp) [[unlikely]] {
    return fail(BringUpError::kBadConfig);
  }
  config_ = config;
  if (!build(config_)) [[unlikely]] {
    destroy();
    return false;
  }
  result_ = sequencer_->init();
  if (!result_.ok) [[unlikely]] {
    sequencer_->fini();
    destroy();
    return fail(BringUpError::kSequencer);
  }
  initialized_ = true;
  suspended_ = false;
  return true;
}

bool AmdNavi3xBringUp::late_init() {
  if (!initialized_) [[unlikely]] return fail(BringUpError::kNotInitialized);
  result_ = sequencer_->late_init(true);
  if (!result_.ok) [[unlikely]] return fail(BringUpError::kSequencer);
  return true;
}

bool AmdNavi3xBringUp::suspend() {
  if (!initialized_) [[unlikely]] return fail(BringUpError::kNotInitialized);
  if (suspended_) return true;
  result_ = sequencer_->suspend();
  if (!result_.ok) [[unlikely]] return fail(BringUpError::kSequencer);
  suspended_ = true;
  return true;
}

bool AmdNavi3xBringUp::resume() {
  if (!initialized_) [[unlikely]] return fail(BringUpError::kNotInitialized);
  if (!suspended_) return true;
  result_ = sequencer_->resume();
  if (!result_.ok) [[unlikely]] return fail(BringUpError::kSequencer);
  suspended_ = false;
  return true;
}

void AmdNavi3xBringUp::fini() {
  if (sequencer_) sequencer_->fini();
  destroy();
  initialized_ = false;
  suspended_ = false;
}

void AmdNavi3xBringUp::destroy() {
  // Reverse order of build(); the sequencer has already run every block's fini.
  sequencer_ = UniquePointer<amd_core::AmdCoreBringUp>();
  for (amd_core::IAmdBlock*& b : list_) b = nullptr;
  mes_block_ = UniquePointer<AmdNavi3xMesBlock>();   // before the GC block it uses
  sdma_block_ = UniquePointer<AmdNavi3xSdmaBlock>();
  gc_block_ = UniquePointer<AmdNavi3xGcBlock>();
  smu_block_ = UniquePointer<AmdNavi3xSmuBlock>();
  if (smu_) smu_->stop();
  smu_ = UniquePointer<AmdNavi3xSmu>();
  psp_ = UniquePointer<AmdNavi3xPspBlock>();
  ih_block_ = UniquePointer<AmdNavi3xIhBlock>();
  gmc_ = UniquePointer<AmdNavi3xGmcBlock>();
  common_ = UniquePointer<AmdNavi3xCommonBlock>();
  fw_device_ = UniquePointer<AmdNavi3xFwDevice>();
  ih_ = UniquePointer<AmdNavi3xIh>();
  mmhub_ = UniquePointer<AmdNavi3xHub>();
  athub_gating_ = UniquePointer<GatingBlock>();
  mmhub_gating_ = UniquePointer<GatingBlock>();
  hdp_gating_ = UniquePointer<GatingBlock>();
  release_ib_pools();
  release_writeback();
  memory_.fini();
  nbio_ = UniquePointer<AmdNavi3xNbio>();
  psp_images_ = PspImages{};
  firmware_.clear();
  magic_bytes_ = 0;
}

// --- IBringUpPlatform ----------------------------------------------------------------------------------------------------------------------

bool AmdNavi3xBringUp::allocate_mc_scratch_page() {
  // GMC's software init placed the scratch page and the GART table in VRAM (AmdNavi3xMemory::init); nothing is left but to check it.
  return memory_.ready();
}

bool AmdNavi3xBringUp::after_gmc_hw_init() {
  if (writeback_) return true;
  if (memory_.allocate(kWritebackBytes, &writeback_buffer_) != MemoryStatus::kOk) [[unlikely]] return false;
  ArrayView<uint32_t> words;
  if (!writeback_buffer_.cpu.try_cast<uint32_t>(&words)) [[unlikely]] {
    release_writeback();
    return false;
  }
  writeback_ = UniquePointer<amd_core::AmdCoreWriteback>::make(allocator_, words, writeback_buffer_.gpu);
  if (!writeback_ || !writeback_->valid()) [[unlikely]] {
    release_writeback();
    return false;
  }
  return true;
}

bool AmdNavi3xBringUp::create_ib_pools() {
  for (uint32_t i = 0; i < kIbPools; ++i) {
    if (ib_pools_[i].valid()) continue;
    if (memory_.allocate(kIbPoolBytes[i], &ib_pools_[i]) != MemoryStatus::kOk) [[unlikely]] {
      release_ib_pools();
      return false;
    }
  }
  return true;
}

bool AmdNavi3xBringUp::allocate_firmware_buffer() { return psp_ && psp_->allocate_buffer(); }

bool AmdNavi3xBringUp::load_smu_firmware() {
  // Step 5 after the PSP: on the discrete chips the PSP loaded the PMFW image (before SETUP_TMR on the centralised-PMFW parts, else with
  // LOAD_IP_FW); the APUs' PMFW was started by the platform firmware.
  if (!psp_ || !psp_->loaded()) [[unlikely]] return fail(BringUpError::kSmuImage);
  if (!config_.chip->apu && !psp_->report().smu_loaded) [[unlikely]] return fail(BringUpError::kSmuImage);
  return true;
}

bool AmdNavi3xBringUp::finish_init() {
  // No RAS, XGMI hive or SDMA copy function in this block list (header); the GC's kernel rings were tested by its own step (7.3 step 14.7).
  return true;
}

bool AmdNavi3xBringUp::record_reset_magic() {
  const ConstByteView magic = memory_.reset_magic();
  if (magic.size() < kResetMagicBytes) [[unlikely]] return false;
  ByteView(magic_, kResetMagicBytes).copy_from(magic.first(kResetMagicBytes));
  magic_bytes_ = kResetMagicBytes;
  return true;
}

bool AmdNavi3xBringUp::reset_magic_intact() const {
  if (magic_bytes_ != kResetMagicBytes) return false;
  const ConstByteView now = memory_.reset_magic();
  if (now.size() < kResetMagicBytes) return false;
  bool same = true;
  for (uint32_t i = 0; i < kResetMagicBytes; ++i) same &= now[i] == magic_[i];
  return same;
}

bool AmdNavi3xBringUp::restore_partition_mode() {
  // GC 11 has no compute partition modes: nothing to restore.
  return true;
}

void AmdNavi3xBringUp::undo_gmc_steps() {
  release_ib_pools();
  release_writeback();
}

void AmdNavi3xBringUp::release_ib_pools() {
  for (GttBuffer& pool : ib_pools_) {
    if (pool.valid()) (void)memory_.release(pool);
    pool = GttBuffer{};
  }
}

void AmdNavi3xBringUp::release_writeback() {
  writeback_ = UniquePointer<amd_core::AmdCoreWriteback>();
  if (writeback_buffer_.valid()) (void)memory_.release(writeback_buffer_);
  writeback_buffer_ = GttBuffer{};
}

bool AmdNavi3xBringUp::flush_hdp() {
  if (!nbio_) [[unlikely]] return false;
  const HdpFlushPolicy policy = common_ ? common_->hdp_policy() : HdpFlushPolicy{};
  return nbio_->hdp_flush(policy) != HdpResult::kFailed;
}

}  // namespace hardware::amd_navi3x
