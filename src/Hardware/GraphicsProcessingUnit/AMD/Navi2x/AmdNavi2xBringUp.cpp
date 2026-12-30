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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xBringUp.hpp"

namespace hardware::amd_navi2x {

namespace {

constexpr uint64_t kVmPages = uint64_t{1} << 36;   // 48-bit process spaces (9.1)

// The write-back page and the IH ring are read and written by the CPU as 32-bit words. GTT buffers are page-aligned system memory, so
// the view casts; try_cast refuses anything else instead of stopping the OS.
bool words_of(const amd_fw::GpuBuffer& buffer, ArrayView<uint32_t>* out) { return buffer.cpu.try_cast<uint32_t>(out); }

}  // namespace

uint32_t effective_cg_flags(const Navi2xIdentity& id, bool virtual_function) {
  if (!id.info) [[unlikely]] return 0;
  return virtual_function && id.chip == Chip::kNavi21 ? 0 : id.info->cg_flags;
}

uint32_t effective_pg_flags(const Navi2xIdentity& id, bool virtual_function) {
  if (!id.info) [[unlikely]] return 0;
  return virtual_function && id.chip == Chip::kNavi21 ? 0 : id.info->pg_flags;
}

const char* bring_up_error_name(BringUpError error) {
  switch (error) {
    case BringUpError::kNone: return "ok";
    case BringUpError::kBadArgument: return "bad bring-up configuration";
    case BringUpError::kNbioUnsupported: return "NBIO version not supported";
    case BringUpError::kNbio: return "NBIO not answering";
    case BringUpError::kAspm: return "ASPM programming failed";
    case BringUpError::kMcLocation: return "frame buffer not placed by the firmware";
    case BringUpError::kWindows: return "no room for the MC windows";
    case BringUpError::kGpuMemory: return "GPU memory set-up failed";
    case BringUpError::kGmc: return "memory hub enable failed";
    case BringUpError::kWriteback: return "no write-back page";
    case BringUpError::kIbPools: return "no IB pools";
    case BringUpError::kIhUnsupported: return "OSSSYS version not supported";
    case BringUpError::kIhRing: return "no IH ring";
    case BringUpError::kIh: return "IH bring-up failed";
    case BringUpError::kGartRestore: return "GART restore failed";
    case BringUpError::kSelfRing: return "no doorbell BAR for the self-ring aperture";
    case BringUpError::kNotInitialized: return "not initialized";
    case BringUpError::kPsp: return "PSP firmware load failed";
    case BringUpError::kSmuImage: return "SMU image not loaded by the PSP";
    case BringUpError::kSmu: return "SMU bring-up failed";
    case BringUpError::kSdma: return "SDMA bring-up failed";
    case BringUpError::kGc: return "graphics core bring-up failed";
    case BringUpError::kVcn: return "VCN bring-up failed";
    case BringUpError::kDisplay: return "display bring-up failed";
  }
  return "?";
}

AmdNavi2xBringUp::AmdNavi2xBringUp(amd_core::AmdCoreMmio& mmio, const Navi2xIdentity& id, amd_core::AmdCorePciFunction& pci,
                                   allocators::IAllocator& allocator)
    : mmio_(mmio),
      id_(id),
      pci_(pci),
      allocator_(allocator),
      nbio23_(mmio, id.nbio),
      nbio72_(mmio, id.nbio),
      gmc_(mmio, id),
      memory_(allocator, gmc_.hdp()),
      gart_tlb_(gmc_.mmhub(), gmc_.gfxhub()),
      ih_(mmio, id) {}

// --- the sequence -----------------------------------------------------------------------------------------------------------------

bool AmdNavi2xBringUp::init(const BringUpConfig& config) {
  fini();
  error_ = BringUpError::kNone;
  result_ = amd_core::BringUpResult();
  gmc_step_ = GmcStep::kNone;
  ih_status_ = IhStatus::kOk;
  gating_failures_ = 0;
  smu_status_ = amd_fw::SmuStatus::Ok;
  smu_report_ = amd_fw::SwsmuStartReport();
  if (!id_.info || config.vram_bytes == 0 || config.vram_cpu.empty() || !config.doorbells || config.shader_arrays == 0) [[unlikely]] {
    return fail(BringUpError::kBadArgument);
  }
  const bool firmware = config.firmware.attached();
  if (!firmware && (config.firmware.psp || config.firmware.smu)) [[unlikely]] return fail(BringUpError::kBadArgument);
  // The request must describe this function: a PSP told "bare metal" on a VF (or the reverse) would load what the host owns.
  if (firmware && config.firmware.psp->for_virtual_function() != config.virtual_function) [[unlikely]] {
    return fail(BringUpError::kBadArgument);
  }
  // The GC and SDMA images come with the PSP's step: no GC or SDMA block without the firmware blocks.
  // The display block's DMCUB file is the PSP's too.
  if ((config.sdma != nullptr || config.gc != nullptr || config.vcn != nullptr || config.display != nullptr) && !firmware) [[unlikely]] {
    return fail(BringUpError::kBadArgument);
  }
  // The VCN rings are reached through the bus window, which a VF does not have.
  if ((config.vcn != nullptr && !config.bus_window) || (config.bus_window && config.virtual_function)) [[unlikely]]
    return fail(BringUpError::kBadArgument);
  slots_[kPspIndex] = config.firmware.psp;
  slots_[kDisplaySlot] = config.display;
  slots_[kGcSlot] = config.gc;
  slots_[kSdmaSlot] = config.sdma;
  slots_[kVcnSlot] = config.vcn;
  uint32_t count = 0;
  gc_index_ = -1;
  sdma_index_ = -1;
  vcn_index_ = -1;
  display_index_ = -1;
  for (uint32_t i = 0; i < kSlots; ++i) {
    // Without the firmware blocks only COMMON, GMC and IH run (the SMU block is the bring-up's own, but needs the caller's SMU).
    if (slots_[i] == nullptr || (!firmware && i >= kPspIndex)) continue;
    if (i == kGcSlot) gc_index_ = static_cast<int32_t>(count);
    if (i == kSdmaSlot) sdma_index_ = static_cast<int32_t>(count);
    if (i == kVcnSlot) vcn_index_ = static_cast<int32_t>(count);
    if (i == kDisplaySlot) display_index_ = static_cast<int32_t>(count);
    list_[count++] = slots_[i];
  }
  if (config.sdma) config.sdma->set_s0ix(false);
  if (config.gc) {
    config.gc->set_s0ix(false);
    config.gc->attach_writeback(nullptr);   // the page of this init, attached after the GMC's hardware init
  }
  if (firmware) config.firmware.psp->set_s0ix(false);
  config_ = config;
  config_.s0ix = false;   // a resume parameter (resume() sets it)
  config_.direct_hdp_flush = config.direct_hdp_flush || config.virtual_function;
  cg_flags_ = effective_cg_flags(id_, config.virtual_function);
  // A fresh sequencer per init (it records which blocks got how far). With the firmware blocks the PSP loads every image (GFX10.3 is
  // later than Vega 10: AmdgpuCore.md 7.3 step 5); without them there is no firmware step.
  amd_core::IBringUpPlatform& platform = *this;
  sequencer_ = UniquePointer<amd_core::AmdCoreBringUp>::make(allocator_, ArrayView<amd_core::IAmdBlock* const>(list_, count), platform,
                                                              firmware, config.virtual_function);
  if (!sequencer_) [[unlikely]] return fail(BringUpError::kBadArgument);
  result_ = sequencer_->init();
  if (!result_.ok) [[unlikely]] {
    classify_failure();
    if (error_ == BringUpError::kNone) error_ = BringUpError::kBadArgument;
    sequencer_->fini();
    sequencer_ = UniquePointer<amd_core::AmdCoreBringUp>();
    return false;
  }
  initialized_ = true;
  running_ = true;
  return true;
}

bool AmdNavi2xBringUp::late_init() {
  error_ = BringUpError::kNone;
  if (!running_) [[unlikely]] return fail(BringUpError::kNotInitialized);
  result_ = sequencer_->late_init();
  if (!result_.ok) [[unlikely]] {
    classify_failure();
    return false;
  }
  late_done_ = true;
  return true;
}

bool AmdNavi2xBringUp::suspend(bool s0ix) {
  error_ = BringUpError::kNone;
  if (!running_) [[unlikely]] return fail(BringUpError::kNotInitialized);
  config_.s0ix = s0ix;
  if (config_.firmware.psp) config_.firmware.psp->set_s0ix(s0ix);
  if (config_.sdma) config_.sdma->set_s0ix(s0ix);
  if (config_.gc) config_.gc->set_s0ix(s0ix);
  result_ = sequencer_->suspend();
  running_ = false;   // whatever the outcome, the blocks that suspended are down
  if (!result_.ok) [[unlikely]] {
    classify_failure();
    return false;
  }
  return true;
}

bool AmdNavi2xBringUp::resume(bool s0ix, bool after_baco) {
  error_ = BringUpError::kNone;
  if (!initialized_ || running_) [[unlikely]] return fail(BringUpError::kNotInitialized);
  config_.s0ix = s0ix;
  config_.after_baco = after_baco;
  if (config_.firmware.psp) config_.firmware.psp->set_s0ix(s0ix);
  if (config_.sdma) config_.sdma->set_s0ix(s0ix);
  if (config_.gc) config_.gc->set_s0ix(s0ix);
  result_ = sequencer_->resume();
  if (!result_.ok) [[unlikely]] {
    classify_failure();
    return false;
  }
  running_ = true;
  return true;
}

void AmdNavi2xBringUp::fini() {
  if (sequencer_) sequencer_->fini();
  sequencer_ = UniquePointer<amd_core::AmdCoreBringUp>();
  initialized_ = false;
  running_ = false;
  late_done_ = false;
}

void AmdNavi2xBringUp::classify_failure() {
  if (error_ != BringUpError::kNone) return;
  if (result_.block == static_cast<int32_t>(kPspIndex) && config_.firmware.psp) error_ = BringUpError::kPsp;
  if (result_.block >= 0 && result_.block == sdma_index_) error_ = BringUpError::kSdma;
  if (result_.block >= 0 && result_.block == gc_index_) error_ = BringUpError::kGc;
  if (result_.block >= 0 && result_.block == vcn_index_) error_ = BringUpError::kVcn;
  if (result_.block >= 0 && result_.block == display_index_) error_ = BringUpError::kDisplay;
}

// --- the display block's platform ----------------------------------------------------------------------------------------------------

ConstByteView AmdNavi2xBringUp::DisplayPlatform::dmcub_file() const {
  const IAmdNavi2xPspBlock* psp = up_.config_.firmware.psp;
  return psp != nullptr ? psp->dmcub_file() : ConstByteView();
}

uint32_t AmdNavi2xBringUp::DisplayPlatform::psp_version() const {
  const IAmdNavi2xPspBlock* psp = up_.config_.firmware.psp;
  return psp != nullptr ? psp->psp_version() : 0;
}

// --- the VCN block's platform --------------------------------------------------------------------------------------------------------

bool AmdNavi2xBringUp::VcnPlatform::set_vcn_power(uint32_t instance, bool on) {
  AmdNavi2xSmu* smu = up_.config_.firmware.smu;
  return smu != nullptr && smu->set_vcn_power(instance, on) == amd_fw::SmuStatus::Ok;
}

bool AmdNavi2xBringUp::VcnPlatform::set_jpeg_power(bool on) {
  AmdNavi2xSmu* smu = up_.config_.firmware.smu;
  return smu != nullptr && smu->set_jpeg_power(on) == amd_fw::SmuStatus::Ok;
}

bool AmdNavi2xBringUp::VcnPlatform::vcn_image(uint32_t* ucode_bytes, uint32_t* ucode_version) const {
  const IAmdNavi2xPspBlock* psp = up_.config_.firmware.psp;
  return psp != nullptr && psp->vcn_image(ucode_bytes, ucode_version);
}

uint64_t AmdNavi2xBringUp::VcnPlatform::vcn_tmr_address(uint32_t instance) const {
  const IAmdNavi2xPspBlock* psp = up_.config_.firmware.psp;
  return psp != nullptr ? psp->vcn_tmr_address(instance) : 0;
}

bool AmdNavi2xBringUp::VcnPlatform::load_vcn_sram(uint32_t instance, uint64_t address, uint32_t bytes) {
  IAmdNavi2xPspBlock* psp = up_.config_.firmware.psp;
  return psp != nullptr && psp->load_vcn_sram(instance, address, bytes);
}

uint64_t AmdNavi2xBringUp::VcnPlatform::bus_window_end() const {
  const amd_core::McLayout& w = up_.windows_;
  return up_.bus_window_ && w.agp_start == 0 && w.agp_bytes != 0 ? w.agp_end + 1 : 0;
}

// --- the SDMA engines' platform ------------------------------------------------------------------------------------------------------

bool AmdNavi2xBringUp::SdmaPlatform::set_sdma_doorbell_range(uint32_t instance, uint32_t slot, uint32_t size) {
  if (up_.nbio23()) return up_.nbio23_.set_sdma_doorbell_range(instance, slot, size) == Nbio23Status::kOk;
  // 7.2: NBIO 7.x has a single SDMA range register (the APUs have one SDMA instance).
  if (instance != 0 || !up_.nbio72_.supported()) [[unlikely]] return false;
  return up_.nbio72_.set_sdma_doorbell_range(slot, size) == NbioStatus::kOk;
}

void AmdNavi2xBringUp::SdmaPlatform::set_gfxoff_allowed(bool allow) {
  // 10.3 (Van Gogh): GFXOFF stays off while the ring is in use. The SMU counts such holds next to the power-gating vote (15.4), so the
  // ring's hold and the GFXOFF vote of the graphics core do not overwrite each other. A refused message leaves the SMU state unchanged;
  // it is counted (the engine still runs, only with the power-gating risk the workaround covers).
  kernel::ScopedMutex guard(lock_);
  AmdNavi2xSmu* smu = up_.config_.firmware.smu;
  if (smu == nullptr) [[unlikely]] {
    ++refused_votes_;
    return;
  }
  // Only holds the SMU took are given back, so a refused hold never releases another user's.
  if (allow) {
    if (holds_ == 0) return;
    if (!smu->release_gfxoff()) [[unlikely]] {
      ++refused_votes_;
      return;
    }
    --holds_;
    return;
  }
  if (!smu->hold_gfxoff()) [[unlikely]] {
    ++refused_votes_;
    return;
  }
  ++holds_;
}

bool AmdNavi2xBringUp::reset_magic_intact() const {
  if (magic_bytes_ == 0) [[unlikely]] return false;
  const ConstByteView now = memory_.reset_magic();
  if (now.size() != magic_bytes_) [[unlikely]] return false;
  uint32_t differ = 0;
  for (uint32_t i = 0; i < magic_bytes_; ++i) differ |= uint32_t(now[i] ^ magic_[i]);
  return differ == 0;
}

// --- IBringUpPlatform ----------------------------------------------------------------------------------------------------------------

bool AmdNavi2xBringUp::allocate_mc_scratch_page() {
  // AmdNavi2xGpuMemory::init (the GMC's software init) placed the scratch page with the GART table; it is there exactly when the memory
  // is ready.
  if (!memory_.ready()) [[unlikely]] return fail(BringUpError::kGpuMemory);
  return true;
}

bool AmdNavi2xBringUp::after_gmc_hw_init() {
  // AmdgpuCore.md 7.3 step 1: the write-back page (GTT, the engines write it through the GART). GFX10.3 has no static context-save area
  // for mid-command-buffer preemption in the kernel's queues and no user-queue sequence pages in this driver.
  if (!memory_.allocate(kWritebackBytes, kGpuPage, amd_fw::Placement::Gtt, &writeback_buffer_)) [[unlikely]] {
    return fail(BringUpError::kWriteback);
  }
  ArrayView<uint32_t> words;
  if (!words_of(writeback_buffer_, &words)) [[unlikely]] {
    release_writeback();
    return fail(BringUpError::kWriteback);
  }
  writeback_ = UniquePointer<amd_core::AmdCoreWriteback>::make(allocator_, words, writeback_buffer_.gpu_address);
  if (!writeback_ || !writeback_->valid()) [[unlikely]] {
    release_writeback();
    return fail(BringUpError::kWriteback);
  }
  // The GC block's rings take their slots from this page (its software init runs later in the list, its teardown before the GMC's).
  if (config_.gc) config_.gc->attach_writeback(writeback_.get());
  return true;
}

bool AmdNavi2xBringUp::create_ib_pools() {
  for (uint32_t i = 0; i < kIbPools; ++i) {
    if (!memory_.allocate(kIbPoolBytes[i], kGpuPage, amd_fw::Placement::Gtt, &ib_pools_[i])) [[unlikely]] {
      release_ib_pools();
      return fail(BringUpError::kIbPools);
    }
  }
  return true;
}

bool AmdNavi2xBringUp::allocate_firmware_buffer() {
  // AmdgpuCore.md 7.3 step 3: the buffer the PSP copies images from. On GFX10.3 it is AmdNavi2xPsp's staged buffer, which the PSP block
  // allocates from this memory in its own software init (AmdNavi2xPsp::init); nothing is set aside for it here.
  return true;
}

bool AmdNavi2xBringUp::load_smu_firmware() {
  // AmdgpuCore.md 7.3 step 5, "then load the SMU firmware where the SMU loads the rest": on GFX10.3 nothing is left to load here. The
  // discrete chips' SMU image is one of the PSP's (8, FirmwarePspSmu.md 7.2 step 11), the APUs' SMU firmware is part of the system
  // firmware, and a virtual function's belongs to the host. What is checked is that the PSP's step did load it on a discrete chip on bare
  // metal; an S0ix resume did not run the PSP (15.7), and the PMFW kept running.
  if (!config_.firmware.attached()) [[unlikely]] return fail(BringUpError::kSmuImage);   // the sequencer runs step 5 only with them
  if (id_.info->apu || config_.virtual_function || config_.s0ix) return true;
  if (!config_.firmware.psp->smu_image_loaded()) [[unlikely]] return fail(BringUpError::kSmuImage);
  return true;
}

bool AmdNavi2xBringUp::finish_init() {
  // AmdgpuCore.md 7.3 step 7: no XGMI on GFX10.3; the RAS data, schedulers and SDMA copy functions belong to blocks later in the list.
  return true;
}

bool AmdNavi2xBringUp::record_reset_magic() {
  const ConstByteView magic = memory_.reset_magic();
  if (magic.size() != sizeof(magic_)) [[unlikely]] return false;
  ByteView(magic_, sizeof(magic_)).copy_from(magic);
  magic_bytes_ = sizeof(magic_);
  return true;
}

bool AmdNavi2xBringUp::restore_partition_mode() {
  // GC 10.3 has no compute partitions (AmdgpuCore.md 15.4 step 6 applies to GC 9.4.3 and later).
  return true;
}

void AmdNavi2xBringUp::undo_gmc_steps() {
  // The IB pools come after the GMC steps but are undone with them; the write-back page waits for the IH ring's software teardown
  // (which gives its slots back) and goes with the GMC's.
  release_ib_pools();
}

void AmdNavi2xBringUp::release_ib_pools() {
  for (amd_fw::GpuBuffer& pool : ib_pools_) memory_.release(pool);
}

void AmdNavi2xBringUp::release_writeback() {
  if (config_.gc) config_.gc->attach_writeback(nullptr);
  writeback_ = UniquePointer<amd_core::AmdCoreWriteback>();
  memory_.release(writeback_buffer_);
}

// --- COMMON (7.2, 7.2.1) ---------------------------------------------------------------------------------------------------------------

bool AmdNavi2xBringUp::CommonBlock::sw_init() {
  if (!up_.nbio23() && !up_.nbio72_.supported()) [[unlikely]] return up_.fail(BringUpError::kNbioUnsupported);
  return true;
}

bool AmdNavi2xBringUp::CommonBlock::hw_init() {
  const BringUpConfig& c = up_.config_;
  if (up_.nbio23()) {
    AmdNavi2xNbio23& nbio = up_.nbio23_;
    uint32_t revision = 0;
    if (nbio.read_revision(&revision) != Nbio23Status::kOk) [[unlikely]] return up_.fail(BringUpError::kNbio);
    // Step 1, bare metal only: the link of a virtual function is the host's.
    if (c.aspm && !c.virtual_function && nbio.program_aspm(c.aspm_removable, c.ltr_on_path) != Nbio23Status::kOk) [[unlikely]] {
      return up_.fail(BringUpError::kAspm);
    }
    if (nbio.init_registers() != Nbio23Status::kOk) [[unlikely]] return up_.fail(BringUpError::kNbio);
    nbio.remap_hdp(c.direct_hdp_flush);
    nbio.set_doorbell_aperture(true);
  } else {
    AmdNavi2xNbio72& nbio = up_.nbio72_;
    uint32_t revision = 0;
    if (nbio.read_revision(&revision) != NbioStatus::kOk) [[unlikely]] return up_.fail(BringUpError::kNbio);
    if (nbio.init_registers() != NbioStatus::kOk) [[unlikely]] return up_.fail(BringUpError::kNbio);
    nbio.remap_hdp(c.direct_hdp_flush);
    nbio.set_fb_access(true);
    nbio.set_doorbell_aperture(true);
  }
  // A late init that already ran (resume): the self-ring aperture comes back with the rest.
  if (self_ring_) {
    if (up_.nbio23()) up_.nbio23_.enable_selfring_aperture(c.doorbell_bar_physical);
    else up_.nbio72_.enable_selfring_aperture(c.doorbell_bar_physical);
  }
  return true;
}

bool AmdNavi2xBringUp::CommonBlock::late_init() {
  const uint64_t bar = up_.config_.doorbell_bar_physical;
  if (bar == 0) [[unlikely]] return up_.fail(BringUpError::kSelfRing);
  if (up_.nbio23()) up_.nbio23_.enable_selfring_aperture(bar);
  else up_.nbio72_.enable_selfring_aperture(bar);
  self_ring_ = true;
  return true;
}

void AmdNavi2xBringUp::CommonBlock::set_clock_gating(bool enable) {
  // 15.3 lists no bus-interface (BIF) clock gating for any GFX10.3 chip, so the NBIO's CPM and memory light-sleep enables are left as the
  // firmware set them.
  (void)enable;
}

void AmdNavi2xBringUp::CommonBlock::set_power_gating(bool enable) { (void)enable; }   // no NBIO power gating (15.3)

bool AmdNavi2xBringUp::CommonBlock::suspend() {
  hw_fini();
  return true;
}

bool AmdNavi2xBringUp::CommonBlock::resume() {
  if (!hw_init()) [[unlikely]] return false;
  if (up_.config_.after_baco && up_.nbio23()) {
    bool cleared = false;
    if (up_.nbio23_.clear_doorbell_interrupt_after_baco(&cleared) != Nbio23Status::kOk) [[unlikely]] return up_.fail(BringUpError::kNbio);
  }
  return true;
}

void AmdNavi2xBringUp::CommonBlock::hw_fini() {
  // The reverse of hardware init: the self-ring aperture and the doorbell aperture off. self_ring_ stays set across a suspend so that
  // resume brings the aperture back; the full teardown forgets it (sw_fini).
  if (up_.nbio23()) {
    up_.nbio23_.disable_selfring_aperture();
    up_.nbio23_.set_doorbell_aperture(false);
  } else {
    up_.nbio72_.disable_selfring_aperture();
    up_.nbio72_.set_doorbell_aperture(false);
  }
}

// --- GMC (9.1, 9.3) ---------------------------------------------------------------------------------------------------------------------

bool AmdNavi2xBringUp::GmcBlock::sw_init() {
  const BringUpConfig& c = up_.config_;
  if (!up_.gmc_.supported()) [[unlikely]] return up_.fail(BringUpError::kGmc);
  McLocation location;
  const GpuMemoryStatus read = read_mc_location(up_.mmio_, up_.id_.gc_bases, c.vram_bytes, &location);
  if (read != GpuMemoryStatus::kOk) [[unlikely]] return up_.fail(BringUpError::kMcLocation);
  if (place_windows(*up_.id_.info, location, c.vram_bytes, c.extra_gart_bytes, c.virtual_function, &up_.windows_) != GpuMemoryStatus::kOk)
      [[unlikely]] {
    return up_.fail(BringUpError::kWindows);
  }
  up_.bus_window_ = false;
  if (c.bus_window) {
    if (place_bus_window(c.virtual_function, &up_.windows_) != GpuMemoryStatus::kOk) [[unlikely]] return up_.fail(BringUpError::kWindows);
    up_.bus_window_ = true;
  }
  GpuMemorySetup setup;
  setup.windows = up_.windows_;
  setup.fb_offset = location.fb_offset;
  setup.vram_bytes = c.vram_bytes;
  setup.vram_cpu = c.vram_cpu;
  setup.reserved_low = c.reserved_low;
  setup.direct_hdp_flush = c.direct_hdp_flush;
  if (up_.memory_.init(setup) != GpuMemoryStatus::kOk) [[unlikely]] return up_.fail(BringUpError::kGpuMemory);
  return true;
}

bool AmdNavi2xBringUp::GmcBlock::enable(bool s0ix) {
  const BringUpConfig& c = up_.config_;
  GmcConfig gmc;
  gmc.hub = up_.memory_.hub_config(c.virtual_function, kVmPages, false);
  gmc.s0ix_resume = s0ix;
  gmc.direct_hdp_flush = c.direct_hdp_flush;
  gmc.shader_arrays = c.shader_arrays;
  if (up_.gmc_.enable(gmc, &up_.gmc_step_) != HubStatus::kOk) [[unlikely]] return up_.fail(BringUpError::kGmc);
  up_.memory_.set_tlb(&up_.gart_tlb_);
  return true;
}

bool AmdNavi2xBringUp::GmcBlock::hw_init() { return enable(false); }

void AmdNavi2xBringUp::GmcBlock::set_clock_gating(bool enable) {
  const uint32_t f = up_.cg_flags_;
  const bool vf = up_.config_.virtual_function;
  uint32_t failures = 0;
  // 9.3 / 15.4: MMHUB medium grain and (MMHUB 2.3) light sleep; HDP medium grain and memory light sleep; ATHUB.
  if ((f & kCgMcMgcg) != 0) failures += up_.gmc_.mmhub().set_medium_grain_gating(enable) != HubStatus::kOk;
  if ((f & kCgMcLs) != 0 && up_.id_.mmhub_sequences == MmhubSequences::kMmhub23) {
    failures += up_.gmc_.mmhub().set_light_sleep(enable) != HubStatus::kOk;
  }
  if ((f & kCgHdpMgcg) != 0) failures += up_.gmc_.hdp().set_medium_grain_gating(enable) != HdpStatus::kOk;
  if ((f & kCgHdpLs) != 0) {
    HdpMemoryModes modes;
    modes.light_sleep = true;
    failures += up_.gmc_.hdp().set_memory_power(enable, modes) != HdpStatus::kOk;
  }
  if (!vf && up_.id_.athub_base != 0 && (f & (kCgAthubMgcg | kCgMcMgcg | kCgMcLs)) != 0) {
    const bool mgcg = enable && (f & kCgMcMgcg) != 0;
    const bool ls = enable && (f & kCgMcLs) != 0 && (f & kCgHdpLs) != 0;
    failures += set_athub_clock_gating(up_.mmio_, mgcg, ls, vf, up_.id_.athub_base) != HdpStatus::kOk;
  }
  up_.gating_failures_ += failures;
}

void AmdNavi2xBringUp::GmcBlock::set_power_gating(bool enable) {
  // ATHUB and MMHUB power gating (15.3, discrete chips) are SMU firmware features; the driver writes no register for them.
  (void)enable;
}

bool AmdNavi2xBringUp::GmcBlock::suspend() {
  // 15.7: entering S0ix the GART disable leaves the GFXHUB alone (it keeps its state, and resume skips it); only the MMHUB goes off.
  up_.memory_.set_tlb(nullptr);
  up_.gmc_.disable(up_.config_.virtual_function, up_.config_.s0ix);
  return true;
}

bool AmdNavi2xBringUp::GmcBlock::resume() {
  // VRAM may have been powered down (S3, BACO): the GART table there is written again before the hubs read it.
  const GpuMemoryStatus restored = up_.memory_.restore_gart();
  if (restored != GpuMemoryStatus::kOk) [[unlikely]] return up_.fail(BringUpError::kGartRestore);
  return enable(up_.config_.s0ix);
}

void AmdNavi2xBringUp::GmcBlock::hw_fini() {
  up_.memory_.set_tlb(nullptr);
  up_.gmc_.disable(up_.config_.virtual_function);
}

void AmdNavi2xBringUp::GmcBlock::sw_fini() {
  // The IH ring (later in the list) gave its write-back slots back in its own software teardown, which ran first.
  up_.release_ib_pools();
  up_.release_writeback();
  // Every buffer of this sequence is back; one still live belongs to a caller that kept it past the teardown, and the memory then stays
  // open for it (the destructor gives everything back).
  (void)up_.memory_.shut_down();
}

// --- SMU (8, 15.6; FirmwarePspSmu.md 7.3) -------------------------------------------------------------------------------------------

bool AmdNavi2xBringUp::SmuBlock::sw_init() {
  up_.smu_status_ = up_.config_.firmware.smu->setup_driver_table(up_.config_.firmware.smu_table_bytes);
  if (up_.smu_status_ != amd_fw::SmuStatus::Ok) [[unlikely]] return up_.fail(BringUpError::kSmu);
  return true;
}

bool AmdNavi2xBringUp::SmuBlock::hw_init() {
  // FirmwarePspSmu.md 7.3: the versions first (the metrics layout depends on them), then steps 2 to 12.
  AmdNavi2xSmu& smu = *up_.config_.firmware.smu;
  up_.smu_report_ = amd_fw::SwsmuStartReport();
  up_.smu_status_ = smu.read_versions();
  if (up_.smu_status_ != amd_fw::SmuStatus::Ok) [[unlikely]] return up_.fail(BringUpError::kSmu);
  up_.smu_status_ = smu.start(up_.config_.firmware.smu_inputs, &up_.smu_report_);
  if (up_.smu_status_ != amd_fw::SmuStatus::Ok) [[unlikely]] return up_.fail(BringUpError::kSmu);
  up_.smu_up_ = true;
  return true;
}

bool AmdNavi2xBringUp::SmuBlock::suspend() {
  if (!up_.smu_up_) return true;
  up_.smu_up_ = false;
  const amd_fw::SuspendReason reason = up_.config_.s0ix ? amd_fw::SuspendReason::S0ix : amd_fw::SuspendReason::System;
  up_.smu_status_ = up_.config_.firmware.smu->suspend(reason, false, false);
  if (up_.smu_status_ != amd_fw::SmuStatus::Ok) [[unlikely]] return up_.fail(BringUpError::kSmu);
  return true;
}

bool AmdNavi2xBringUp::SmuBlock::resume() {
  // After S0ix the PMFW kept DPM running, so the bring-up takes the shortcut of 7.3 where the MP1 version has one.
  up_.smu_report_ = amd_fw::SwsmuStartReport();
  up_.smu_status_ = up_.config_.firmware.smu->resume(up_.config_.firmware.smu_inputs, up_.config_.s0ix, &up_.smu_report_);
  if (up_.smu_status_ != amd_fw::SmuStatus::Ok) [[unlikely]] return up_.fail(BringUpError::kSmu);
  up_.smu_up_ = true;
  return true;
}

void AmdNavi2xBringUp::SmuBlock::hw_fini() {
  // The teardown turns the SMU features off as a system suspend does (15.10); its outcome is reported through smu_status().
  if (!up_.smu_up_) return;
  up_.smu_up_ = false;
  up_.smu_status_ = up_.config_.firmware.smu->suspend(amd_fw::SuspendReason::System, false, false);
}

void AmdNavi2xBringUp::SmuBlock::sw_fini() { up_.config_.firmware.smu->release_driver_table(); }

// --- IH (14.1, 14.2) ------------------------------------------------------------------------------------------------------------------

bool AmdNavi2xBringUp::IhBlock::sw_init() {
  const BringUpConfig& c = up_.config_;
  if (!up_.ih_.supported()) [[unlikely]] return up_.fail(BringUpError::kIhUnsupported);
  if (!up_.writeback_) [[unlikely]] return up_.fail(BringUpError::kWriteback);
  // 14.1: with the PSP loading firmware the ring is addressed through the GART (MC_SPACE 4), so it lives in GTT.
  if (!up_.memory_.allocate(kIhRing0Bytes, kGpuPage, amd_fw::Placement::Gtt, &up_.ring0_buffer_)) [[unlikely]] {
    return up_.fail(BringUpError::kIhRing);
  }
  ArrayView<uint32_t> words;
  if (!words_of(up_.ring0_buffer_, &words)) [[unlikely]] {
    sw_fini();
    return up_.fail(BringUpError::kIhRing);
  }
  up_.ring0_ = UniquePointer<amd_core::AmdCoreIhRing>::make(up_.allocator_, ih_ring_config(0, c.virtual_function), words,
                                                             up_.ring0_buffer_.gpu_address, *up_.writeback_, up_.mmio_, c.doorbells);
  if (up_.nbio23()) {
    up_.ih_platform_ = UniquePointer<AmdNavi2xIhPlatform>::make(up_.allocator_, up_.nbio23_, up_.memory_.dummy_page_bus(), up_.pci_);
  } else {
    up_.ih_platform_ = UniquePointer<AmdNavi2xIhPlatform>::make(up_.allocator_, up_.nbio72_, up_.memory_.dummy_page_bus(), up_.pci_);
  }
  if (!up_.ring0_ || !up_.ih_platform_ || up_.ring0_->init(kIhRing0Bytes) != amd_core::IhError::kNone) [[unlikely]] {
    sw_fini();
    return up_.fail(BringUpError::kIhRing);
  }
  return true;
}

bool AmdNavi2xBringUp::IhBlock::hw_init() {
  // PSP loading on every GFX10.3 chip: no GPA chicken bit (14.2 step 1). Only ring 0 is used (14.1).
  up_.ih_status_ = up_.ih_.init(*up_.ih_platform_, up_.ring0_.get(), nullptr, nullptr, false, up_.config_.msi);
  if (up_.ih_status_ != IhStatus::kOk) [[unlikely]] return up_.fail(BringUpError::kIh);
  return true;
}

void AmdNavi2xBringUp::IhBlock::set_clock_gating(bool enable) {
  if ((up_.cg_flags_ & kCgIh) != 0) up_.ih_.set_clock_gating(enable);
}

void AmdNavi2xBringUp::IhBlock::set_power_gating(bool enable) { (void)enable; }   // the IH has no power gating (15.3)

bool AmdNavi2xBringUp::IhBlock::suspend() {
  hw_fini();
  return true;
}

void AmdNavi2xBringUp::IhBlock::hw_fini() { up_.ih_.disable(); }

void AmdNavi2xBringUp::IhBlock::sw_fini() {
  up_.ih_platform_ = UniquePointer<AmdNavi2xIhPlatform>();
  up_.ring0_ = UniquePointer<amd_core::AmdCoreIhRing>();   // gives its write-back slots back
  up_.memory_.release(up_.ring0_buffer_);
}

}  // namespace hardware::amd_navi2x
