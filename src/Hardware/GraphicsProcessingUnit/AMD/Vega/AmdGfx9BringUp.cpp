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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9BringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSdma.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9ClearState.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Structures.hpp"

namespace hardware::amd_gfx9 {
namespace {

using amd_core::AmdCoreRing;
using amd_core::RingConfig;
using amd_core::RingError;
using amd_core::RingTestResult;
using amd_core::RingType;

constexpr uint32_t kMqdWords = structs::mqd_allocation::kWords;
// 15.5: the power-gating features GFXOFF adds on GC 9.1.0 / 9.2.2 / 9.3.0; any of them needs the CP jump tables (7.7 step 6, 8.4).
constexpr uint32_t kGfxoffPgSet = kPgGfx | kPgCp | kPgRlcSmuHandshake;

RingConfig ring_config(RingType type, uint32_t doorbell_dword_index) {
  RingConfig c;
  c.type = type;
  c.wptr_64 = true;          // 10.1: write pointers are 64-bit dword counters
  c.use_doorbell = true;     // 10.1: compute, the KIQ and SDMA always ring their doorbell; the graphics ring has one too
  c.doorbell_slot = doorbell_dword_index;
  c.doorbell_64 = true;
  return c;
}

// A little-endian dword of untrusted file content; false outside the view.
bool le32_at(ConstByteView bytes, uint64_t dword, uint32_t* out) {
  if (dword > (bytes.size() / 4)) [[unlikely]] return false;
  if (bytes.size() / 4 - dword < 1) [[unlikely]] return false;
  const uint64_t at = dword * 4;
  *out = uint32_t{bytes[at]} | (uint32_t{bytes[at + 1]} << 8) | (uint32_t{bytes[at + 2]} << 16) | (uint32_t{bytes[at + 3]} << 24);
  return true;
}

// 8.4: appends one engine's jump table (jt_size dwords at jt_offset of its payload) at word `*at` of `table`.
bool append_jump_table(const GfxFirmware* firmware, ArrayView<uint32_t> table, uint32_t* at) {
  if (firmware == nullptr || firmware->jt_size == 0) [[unlikely]] return false;
  const uint64_t words = firmware->ucode.size() / 4;
  if (firmware->jt_offset > words || words - firmware->jt_offset < firmware->jt_size) [[unlikely]] return false;
  if (*at > table.size() || table.size() - *at < firmware->jt_size) [[unlikely]] return false;
  for (uint32_t i = 0; i < firmware->jt_size; ++i) {
    uint32_t value = 0;
    if (!le32_at(firmware->ucode, uint64_t{firmware->jt_offset} + i, &value)) [[unlikely]] return false;
    table[*at + i] = value;
  }
  *at += firmware->jt_size;
  return true;
}

bool tcp_hash_chip(Chip chip) { return chip == Chip::kArcturus || chip == Chip::kAldebaran; }
// 8.1: Vega 10/12/20 have one SDMA file per engine; the others share one file.
bool sdma_file_per_engine(Chip chip) { return chip == Chip::kVega10 || chip == Chip::kVega12 || chip == Chip::kVega20; }

}  // namespace

const char* bring_up_stage_name(BringUpStage stage) {
  switch (stage) {
    case BringUpStage::kNone: return "none";
    case BringUpStage::kArguments: return "arguments";
    case BringUpStage::kMemory: return "memory";
    case BringUpStage::kNbio: return "NBIO";
    case BringUpStage::kGmc: return "GMC";
    case BringUpStage::kIh: return "IH";
    case BringUpStage::kMicrocode: return "microcode";
    case BringUpStage::kGraphicsCore: return "graphics core";
    case BringUpStage::kRlc: return "RLC";
    case BringUpStage::kKiq: return "KIQ";
    case BringUpStage::kGfxRing: return "graphics ring";
    case BringUpStage::kComputeQueues: return "compute queues";
    case BringUpStage::kSdma: return "SDMA";
    case BringUpStage::kLateInit: return "late init";
  }
  return "unknown";
}

namespace {
FaultsConfig faults_config(Chip chip) {
  FaultsConfig c;
  c.ih_doorbell_index = doorbell_indices(chip).ih;
  return c;
}
}  // namespace

AmdGfx9BringUp::AmdGfx9BringUp(allocators::IAllocator& allocator, amd_core::AmdCoreMmio& mmio, AmdGfx9Gc& gc, AmdGfx9Nbio& nbio,
                               AmdGfx9Gmc& gmc, driver::IRegisterSpace* doorbells, IAmdGfx9BringUpPlatform& platform,
                               ISdmaPowerControl* sdma_power, IAmdGfx9VmOwner* vm_owner)
    : allocator_(allocator),
      mmio_(mmio),
      gc_(gc),
      nbio_(nbio),
      gmc_(gmc),
      doorbells_(doorbells),
      platform_(platform),
      chip_(gc.chip()),
      cp_(gc),
      power_(gc),
      rlc_(gc, power_),
      sdma_(mmio, gc.chip(), bases(gc.chip()), sdma_power),
      gfx_fini_(gc, cp_),
      ras_(gc),
      faults_(gc.chip(), gmc, doorbells, faults_config(gc.chip()), vm_owner) {}

AmdGfx9BringUp::~AmdGfx9BringUp() {
  if (running_) (void)fini(GfxFiniReason::kUnload);
  drop_rings();
  release_buffers();
}

bool AmdGfx9BringUp::fail(BringUpReport* report, BringUpStage stage, uint32_t detail) {
  report->failed = stage;
  report->detail = detail;
  undo();
  return false;
}

bool AmdGfx9BringUp::get(BringUpBuffer& buffer, uint64_t bytes, uint64_t alignment) {
  if (buffer.valid()) return true;
  if (!platform_.allocate(bytes, alignment, &buffer) || !buffer.valid() || buffer.words.size() * 4 < bytes) [[unlikely]] {
    platform_.release(buffer);
    buffer = BringUpBuffer();
    return false;
  }
  return true;
}

bool AmdGfx9BringUp::allocate_buffers() {
  const ChipInfo& info = chip_info(chip_);
  const uint32_t engines = sdma_.engines();
  bool ok = get(buffers_.writeback, uint64_t{amd_core::AmdCoreWriteback::kWords} * 4, kBringUpPageBytes) &&
            get(buffers_.scratch, kBringUpPageBytes, kBringUpPageBytes) && get(buffers_.dummy, kBringUpPageBytes, kBringUpPageBytes);
  for (uint32_t r = 0; ok && r < kIhRingCount; ++r) {
    if (ih_ring_present(chip_, r)) ok = get(buffers_.ih[r], ih_ring_bytes(r), kBringUpPageBytes);
  }
  ok = ok && get(buffers_.csb, kClearStateBytes, kBringUpPageBytes) && get(buffers_.kiq_ring, kKiqRingBytes, kBringUpPageBytes) &&
       get(buffers_.kiq_mqd, uint64_t{kMqdWords} * 4, kBringUpPageBytes) && get(buffers_.kiq_backup, uint64_t{kMqdWords} * 4, kBringUpPageBytes) &&
       get(buffers_.kiq_eop, kEopBytes, kBringUpPageBytes) &&
       get(buffers_.eop, uint64_t{kEopBytes} * params_.compute_rings, kBringUpPageBytes);
  if (ok && info.graphics) ok = get(buffers_.gfx_ring, kGfxRingBytes, kBringUpPageBytes);
  // 8.4: the CP table is needed only with the GFXOFF set, which is decided after the microcode load (the 8.3 RLC rule); it is taken on
  // every chip that may use it so that the buffers stay allocated once.
  if (ok && !params_.virtual_function && (power_gating_flags(chip_, true) & kGfxoffPgSet) != 0) {
    ok = get(buffers_.cp_table, cp_table_bytes(chip_), kBringUpPageBytes);
  }
  for (uint32_t i = 0; ok && i < params_.compute_rings; ++i) {
    ok = get(buffers_.compute_ring[i], kComputeRingBytes, kBringUpPageBytes) &&
         get(buffers_.compute_mqd[i], uint64_t{kMqdWords} * 4, kBringUpPageBytes) &&
         get(buffers_.compute_backup[i], uint64_t{kMqdWords} * 4, kBringUpPageBytes);
  }
  for (uint32_t e = 0; ok && e < engines && e < kMaxSdmaEngines; ++e) {
    ok = get(buffers_.sdma_ring[e][0], kSdmaRingBytes, kBringUpPageBytes) && get(buffers_.sdma_ring[e][1], kSdmaRingBytes, kBringUpPageBytes);
  }
  if (!ok) [[unlikely]] {
    release_buffers();
    return false;
  }
  buffers_ready_ = true;
  return true;
}

void AmdGfx9BringUp::release_buffers() {
  BringUpBuffer* all[] = {&buffers_.writeback, &buffers_.scratch, &buffers_.dummy, &buffers_.csb, &buffers_.cp_table, &buffers_.mec_image,
                          &buffers_.gfx_ring, &buffers_.kiq_ring, &buffers_.kiq_mqd, &buffers_.kiq_backup, &buffers_.kiq_eop, &buffers_.eop};
  for (BringUpBuffer* b : all) platform_.release(*b);
  for (BringUpBuffer& b : buffers_.ih) platform_.release(b);
  for (uint32_t i = 0; i < kMaxKernelComputeRings; ++i) {
    platform_.release(buffers_.compute_ring[i]);
    platform_.release(buffers_.compute_mqd[i]);
    platform_.release(buffers_.compute_backup[i]);
  }
  for (auto& engine : buffers_.sdma_ring) {
    platform_.release(engine[0]);
    platform_.release(engine[1]);
  }
  buffers_ = Buffers();
  buffers_ready_ = false;
  mqd_saved_ = false;
}

void AmdGfx9BringUp::drop_rings() {
  // The KIQ and its fences use the KIQ ring; every ring and the IH hold write-back slots: those go first.
  kiq_ = UniquePointer<amd_core::AmdCoreKiq>();
  kiq_fences_ = UniquePointer<amd_core::AmdCoreFences>();
  faults_.attach_ih(nullptr);
  ih_ = UniquePointer<AmdGfx9Ih>();
  kiq_ring_ = UniquePointer<AmdCoreRing>();
  gfx_ring_ = UniquePointer<AmdCoreRing>();
  for (auto& r : compute_ring_) r = UniquePointer<AmdCoreRing>();
  for (auto& engine : sdma_ring_) {
    engine[0] = UniquePointer<AmdCoreRing>();
    engine[1] = UniquePointer<AmdCoreRing>();
  }
  writeback_ = UniquePointer<amd_core::AmdCoreWriteback>();
  queue_count_ = 0;
}

uint32_t AmdGfx9BringUp::scratch_register() const {
  uint32_t word = 0;
  return gc_.gc_word(reg::gc::kScratchReg0, &word) ? word : 0;
}

MqdParams AmdGfx9BringUp::mqd_params(uint32_t i) const {
  const DoorbellIndices d = doorbell_indices(chip_);
  const AmdCoreRing& ring = *compute_ring_[i];
  MqdParams p;
  p.mqd_address = buffers_.compute_mqd[i].gpu_address;
  p.eop_address = buffers_.eop.gpu_address + uint64_t{kEopBytes} * i;
  p.ring_address = ring.gpu_address();
  p.ring_bytes = kComputeRingBytes;
  p.rptr_address = ring.slot_address(ring.rptr_slot());
  p.wptr_poll_address = ring.slot_address(ring.wptr_slot());
  p.doorbell_dword = doorbell_dword(d.mec_ring0 + i);
  p.high_priority = i == 0 && params_.compute_rings > 1;   // 10.1
  return p;
}

bool AmdGfx9BringUp::init(const BringUpParams& params, BringUpReport* report) {
  BringUpReport ignored;
  if (report == nullptr) report = &ignored;
  *report = BringUpReport();
  if (running_ || doorbells_ == nullptr || params.compute_rings == 0 || params.compute_rings > kMaxKernelComputeRings ||
      params.identity.chip != chip_ || sdma_.engines() > kMaxSdmaEngines) [[unlikely]] {
    report->failed = BringUpStage::kArguments;
    return false;
  }
  if (buffers_ready_ && params.compute_rings != params_.compute_rings) [[unlikely]] {
    report->failed = BringUpStage::kArguments;   // the kept buffers were sized for the earlier count
    return false;
  }
  params_ = params;
  resuming_ = false;
  return run_bring_up(report);
}

bool AmdGfx9BringUp::resume(BringUpReport* report) {
  BringUpReport ignored;
  if (report == nullptr) report = &ignored;
  *report = BringUpReport();
  if (running_ || !buffers_ready_) [[unlikely]] {
    report->failed = BringUpStage::kArguments;
    return false;
  }
  resuming_ = true;
  const bool ok = run_bring_up(report);
  resuming_ = false;
  return ok;
}

bool AmdGfx9BringUp::run_bring_up(BringUpReport* report) {
  on_ = Enabled();
  if (!buffers_ready_ && !allocate_buffers()) [[unlikely]] {
    report->failed = BringUpStage::kMemory;
    return false;
  }
  // Step 3 (7.1 steps 1-4).
  NbioInitParams nbio_params;
  nbio_params.cpu_page_bytes = params_.cpu_page_bytes;
  const NbioStatus nbio = nbio_.hw_init(nbio_params);
  if (nbio != NbioStatus::kOk) [[unlikely]] return fail(report, BringUpStage::kNbio, static_cast<uint32_t>(nbio));
  on_.nbio = true;

  // Step 4 (7.2 step 5). The scratch and dummy pages are given by their bus addresses (AmdgpuCore.md 9.6).
  GmcInitParams gmc_params;
  gmc_params.layout = params_.layout;
  gmc_params.gart_pde = params_.gart_pde;
  gmc_params.scratch_page = buffers_.scratch.bus_address;
  gmc_params.dummy_page = buffers_.dummy.bus_address;
  gmc_params.retry_faults = params_.retry_faults;
  gmc_params.die_id = params_.die_id;
  HubStatus hub = HubStatus::kOk;
  const GmcStatus gmc = gmc_.hw_init(gc_, nbio_, platform_.gmc_platform(), gmc_params, &hub);
  if (gmc != GmcStatus::kOk) [[unlikely]] return fail(report, BringUpStage::kGmc, static_cast<uint32_t>(gmc));
  on_.gmc = true;

  // Step 6 decides the page queues (8.3) and the direct load; the rings are made before the IH so that its write-back slots and theirs
  // come from one page set. The microcode comes after the IH (7.3), so the rings are made with the page-queue choice of the firmware
  // version, which needs the microcode: make the write-back and IH first, the rings after step 6.
  writeback_ = UniquePointer<amd_core::AmdCoreWriteback>::make(allocator_, buffers_.writeback.words, buffers_.writeback.gpu_address);
  if (!writeback_ || !writeback_->valid()) [[unlikely]] return fail(report, BringUpStage::kMemory, 0);
  if (!step_ih(report)) [[unlikely]] return false;

  // Step 6.
  microcode_ = MicrocodeState();
  if (!platform_.load_microcode(resuming_, &microcode_)) [[unlikely]] return fail(report, BringUpStage::kMicrocode, 0);
  on_.microcode = true;
  if (!params_.virtual_function && microcode_.rlc == nullptr) [[unlikely]] return fail(report, BringUpStage::kMicrocode, 1);
  report->firmware_old = cp_firmware_too_old(chip_, microcode_.versions);
  // 15.5 / 8.3: GFXOFF and with it the power-gating set of the RLC resume and of step 10. A VF uses neither (the host owns them).
  gfxoff_ = params_.virtual_function ? GfxoffSetup() : platform_.gfxoff_setup(microcode_);
  const bool gfxoff = gfxoff_.enabled && gfxoff_.control != nullptr;
  pg_flags_ = params_.virtual_function ? 0 : power_gating_flags(chip_, gfxoff);
  report->pg_flags = pg_flags_;
  report->gfxoff_enabled = gfxoff;
  if ((pg_flags_ & kGfxoffPgSet) != 0 && !buffers_.cp_table.valid()) [[unlikely]] return fail(report, BringUpStage::kMemory, 4);
  page_queues_ = sdma_page_queue_used(chip_, microcode_.sdma_version, params_.virtual_function);

  // The rings, on the write-back page set the IH already uses.
  {
    const DoorbellIndices d = doorbell_indices(chip_);
    auto ring = [&](UniquePointer<AmdCoreRing>& out, const RingConfig& config, const BringUpBuffer& buffer, uint32_t bytes) {
      out = UniquePointer<AmdCoreRing>::make(allocator_, config, buffer.words.first(bytes / 4), buffer.gpu_address, *writeback_, mmio_,
                                             doorbells_);
      return out && out->init() == RingError::kNone;
    };
    bool ok = ring(kiq_ring_, ring_config(RingType::kKiq, doorbell_dword(d.kiq)), buffers_.kiq_ring, kKiqRingBytes);
    if (ok && buffers_.gfx_ring.valid()) {
      ok = ring(gfx_ring_, ring_config(RingType::kGfx, doorbell_dword(d.gfx_ring0)), buffers_.gfx_ring, kGfxRingBytes);
    }
    for (uint32_t i = 0; ok && i < params_.compute_rings; ++i) {
      ok = ring(compute_ring_[i], ring_config(RingType::kCompute, doorbell_dword(d.mec_ring0 + i)), buffers_.compute_ring[i], kComputeRingBytes);
    }
    for (uint32_t e = 0; ok && e < sdma_.engines(); ++e) {
      ok = ring(sdma_ring_[e][0], ring_config(RingType::kSdma, doorbell_dword(d.sdma_engine[e])), buffers_.sdma_ring[e][0], kSdmaRingBytes);
      if (ok && page_queues_) {
        ok = ring(sdma_ring_[e][1], ring_config(RingType::kSdmaPage, sdma_page_doorbell_dword(chip_, e)), buffers_.sdma_ring[e][1],
                  kSdmaRingBytes);
      }
    }
    if (ok) {
      kiq_fences_ = UniquePointer<amd_core::AmdCoreFences>::make(allocator_, *writeback_, kiq_ring_->fence_slot(),
                                                                 amd_core::ring_defaults(RingType::kKiq).hw_submissions, mmio_.time());
      ok = static_cast<bool>(kiq_fences_);
    }
    if (ok) {
      kiq_ = UniquePointer<amd_core::AmdCoreKiq>::make(allocator_, *kiq_ring_, *kiq_fences_, amd_core::CpGeneration::kGfx9, mmio_.time());
      ok = static_cast<bool>(kiq_);
    }
    if (!ok) [[unlikely]] return fail(report, BringUpStage::kMemory, 1);
  }

  // Step 7.
  on_.gfx = true;
  if (!step_graphics_core(report) || !step_rlc(report) || !step_cp(report)) [[unlikely]] return false;
  // Step 8.
  on_.sdma = true;
  if (!step_sdma(report)) [[unlikely]] return false;

  // 7.5 step 8 and 7.1 step 6 (late init).
  const GcStatus faults = gc_.enable_cp_fault_interrupts(true);
  if (faults != GcStatus::kOk) [[unlikely]] return fail(report, BringUpStage::kLateInit, static_cast<uint32_t>(faults));
  const NbioStatus selfring = nbio_.set_selfring_aperture(true, params_.doorbell_bus_address);
  if (selfring != NbioStatus::kOk && selfring != NbioStatus::kAbsent) [[unlikely]] {
    return fail(report, BringUpStage::kLateInit, static_cast<uint32_t>(selfring));
  }
  // 9.7: the VM fault interrupts of every hub (the fault path takes their entries); the GART disable of the fini turns them off.
  const GmcStatus vm_faults = gmc_.set_fault_interrupts(true);
  if (vm_faults != GmcStatus::kOk) [[unlikely]] return fail(report, BringUpStage::kLateInit, 0x600 + static_cast<uint32_t>(vm_faults));
  // Step 11 (the GFX RAS chips).
  if (!step_ras_late_init(report)) [[unlikely]] return false;
  // Step 10 (clock gating).
  if (params_.clock_gating) {
    step_clock_gating(report);
    if (report->failed != BringUpStage::kNone) [[unlikely]] return fail(report, report->failed, report->detail);
  }
  // Step 10 (power gating, GFXOFF allowed on the APUs).
  if (params_.power_gating && gating_used() && !step_power_gating(report)) [[unlikely]] return false;
  // 9.6: from here on the TLB flushes go through the KIQ (on a VF this is run time, after its init).
  gmc_.attach_kiq(kiq_.get(), mec_write_wait_supported(chip_, microcode_.versions));
  mqd_saved_ = true;
  running_ = true;
  return true;
}

bool AmdGfx9BringUp::step_ih(BringUpReport* report) {
  ih_ = UniquePointer<AmdGfx9Ih>::make(allocator_, mmio_, chip_, bases(chip_), nbio_, *writeback_, doorbells_);
  if (!ih_) [[unlikely]] return fail(report, BringUpStage::kMemory, 2);
  faults_.attach_ih(ih_.get());   // 9.7: the VM fault entries go to the fault path
  IhRingMemory rings[kIhRingCount];
  for (uint32_t r = 0; r < kIhRingCount; ++r) {
    if (!ih_ring_present(chip_, r)) continue;
    rings[r].memory = buffers_.ih[r].words.first(ih_ring_bytes(r) / 4);
    rings[r].gpu_address = buffers_.ih[r].bus_address;
    rings[r].bus_address = true;
  }
  IhConfig config;
  config.ih_doorbell_index = doorbell_indices(chip_).ih;
  config.use_doorbells = true;
  config.msi = true;
  config.virtual_function = params_.virtual_function;
  config.dummy_page_bus_address = buffers_.dummy.bus_address;
  const IhStatus status = ih_->init(config, ArrayView<const IhRingMemory>(rings, kIhRingCount), platform_.ih_platform());
  if (status != IhStatus::kOk) [[unlikely]] return fail(report, BringUpStage::kIh, static_cast<uint32_t>(status));
  on_.ih = true;
  return true;
}

bool AmdGfx9BringUp::step_graphics_core(BringUpReport* report) {
  const GcConfig& config = params_.gc_config;
  if (config.shader_engines == 0 || config.sh_per_se == 0 || config.cu_per_sh == 0 || config.cu_per_sh > 16) [[unlikely]] {
    return fail(report, BringUpStage::kGraphicsCore, static_cast<uint32_t>(GcStatus::kBadArgument));
  }
  // 7.5 step 1 (the cleaner shader): no binary to install (gap G-CLEANERBIN), so SET_RESOURCES gets address 0. Step 2: golden
  // registers, not on a VF.
  if (!params_.virtual_function) {
    const GcStatus golden = gc_.apply_golden_step(GoldenStep::kGc, params_.die_id);
    if (golden != GcStatus::kOk) [[unlikely]] return fail(report, BringUpStage::kGraphicsCore, static_cast<uint32_t>(golden));
  }
  // Step 3.
  const GcStatus timeout = gc_.init_grbm_read_timeout();
  if (timeout != GcStatus::kOk) [[unlikely]] return fail(report, BringUpStage::kGraphicsCore, static_cast<uint32_t>(timeout));
  if (chip_info(chip_).graphics) (void)gc_.read_active_rb_mask(config);   // 3.2: only with a graphics ring; the value is read by 17
  cus_ = gc_.read_cu_info(config, params_.cu_disable_masks);
  const GcStatus apertures = gc_.init_vmid_apertures(!params_.retry_faults);
  if (apertures != GcStatus::kOk) [[unlikely]] return fail(report, BringUpStage::kGraphicsCore, static_cast<uint32_t>(apertures));
  gc_.init_sq_config(params_.compiler_inserts_barrier_wait, microcode_.versions.mec);
  // Step 4.
  if (tcp_hash_chip(chip_)) gc_.init_tcp_hash(params_.tcp_hash_64k, params_.tcp_hash_2m, params_.tcp_hash_1g);
  return true;
}

bool AmdGfx9BringUp::step_rlc(BringUpReport* report) {
  // 7.9: the clear-state buffer; 8.4: the CP jump tables when graphics power gating is used.
  const uint32_t csb_words = build_clear_state_buffer(buffers_.csb.words);
  if (csb_words == 0) [[unlikely]] return fail(report, BringUpStage::kRlc, static_cast<uint32_t>(RlcStatus::kBadArgument));
  const uint32_t pg_flags = pg_flags_;
  if ((pg_flags & kGfxoffPgSet) != 0) {
    const GfxFirmware* order[] = {microcode_.ce, microcode_.pfp, microcode_.me, microcode_.mec};
    uint32_t at = 0;
    for (const GfxFirmware* firmware : order) {
      if (!append_jump_table(firmware, buffers_.cp_table.words, &at)) [[unlikely]] {
        return fail(report, BringUpStage::kRlc, static_cast<uint32_t>(RlcStatus::kBadFirmware));
      }
    }
    if (cp_jump_table_count(chip_) == 5) {   // MEC2 with its own image (8.4)
      if (!append_jump_table(microcode_.mec2, buffers_.cp_table.words, &at)) [[unlikely]] {
        return fail(report, BringUpStage::kRlc, static_cast<uint32_t>(RlcStatus::kBadFirmware));
      }
    }
  }
  RlcResumeParams p;
  p.config = params_.gc_config;
  p.csb_address = buffers_.csb.gpu_address;
  p.csb_bytes = csb_words * 4;
  p.firmware = microcode_.rlc;
  p.psp_loaded = microcode_.psp_loaded;
  p.pg_flags = pg_flags;
  p.cp_table_address = 0;
  if ((pg_flags & kGfxoffPgSet) != 0 && !platform_.place_cp_table(buffers_.cp_table.words, &p.cp_table_address)) [[unlikely]] {
    return fail(report, BringUpStage::kRlc, static_cast<uint32_t>(RlcStatus::kBadArgument));
  }
  p.lbpw = params_.lbpw;
  p.cus = &cus_;
  p.debug_rlc = params_.debug_rlc;
  const RlcResumeResult result = rlc_.resume(p);
  report->serdes_timeout = result.serdes_timeout;
  report->debug_rlc_build = result.debug_rlc_build;
  if (result.status != RlcStatus::kOk) [[unlikely]] return fail(report, BringUpStage::kRlc, static_cast<uint32_t>(result.status));
  return true;
}

bool AmdGfx9BringUp::step_cp(BringUpReport* report) {
  const ChipInfo& info = chip_info(chip_);
  const DoorbellIndices d = doorbell_indices(chip_);
  const bool discrete = !info.apu;
  const MqdMode mode = mqd_saved_ ? MqdMode::kRestore : MqdMode::kFresh;
  // 7.8 step 1.
  if (discrete) gc_.gui_idle_interrupts(false);
  // Step 2: the direct load (7.11).
  if (!microcode_.psp_loaded) {
    if (info.graphics) {
      if (microcode_.pfp == nullptr || microcode_.ce == nullptr || microcode_.me == nullptr) [[unlikely]] {
        return fail(report, BringUpStage::kMicrocode, static_cast<uint32_t>(RlcStatus::kBadArgument));
      }
      const RlcStatus gfx = rlc_.load_gfx_microcode(*microcode_.pfp, *microcode_.ce, *microcode_.me);
      if (gfx != RlcStatus::kOk) [[unlikely]] return fail(report, BringUpStage::kMicrocode, static_cast<uint32_t>(gfx));
    }
    if (microcode_.mec == nullptr) [[unlikely]] return fail(report, BringUpStage::kMicrocode, static_cast<uint32_t>(RlcStatus::kBadArgument));
    const ConstByteView image = microcode_.mec->ucode;
    if (!get(buffers_.mec_image, image.size(), kMecImageAlignment)) [[unlikely]] return fail(report, BringUpStage::kMemory, 3);
    for (uint64_t i = 0; i < image.size() / 4; ++i) {
      uint32_t value = 0;
      if (!le32_at(image, i, &value)) [[unlikely]] return fail(report, BringUpStage::kMicrocode, static_cast<uint32_t>(RlcStatus::kBadFirmware));
      buffers_.mec_image.words[i] = value;
    }
    const RlcStatus mec = rlc_.load_mec_microcode(*microcode_.mec, buffers_.mec_image.gpu_address);
    if (mec != RlcStatus::kOk) [[unlikely]] return fail(report, BringUpStage::kMicrocode, static_cast<uint32_t>(mec));
  }
  // Step 3.
  if (info.graphics) {
    const GcStatus halt = gc_.cp_gfx_enable(false);
    if (halt != GcStatus::kOk) [[unlikely]] return fail(report, BringUpStage::kKiq, static_cast<uint32_t>(halt));
  }
  const GcStatus mec_halt = gc_.cp_compute_enable(false);
  if (mec_halt != GcStatus::kOk) [[unlikely]] return fail(report, BringUpStage::kKiq, static_cast<uint32_t>(mec_halt));

  // Step 4: the KIQ (10.6 steps 1-4).
  MqdParams kp;
  kp.mqd_address = buffers_.kiq_mqd.gpu_address;
  kp.eop_address = buffers_.kiq_eop.gpu_address;
  kp.ring_address = kiq_ring_->gpu_address();
  kp.ring_bytes = kKiqRingBytes;
  kp.rptr_address = kiq_ring_->slot_address(kiq_ring_->rptr_slot());
  kp.wptr_poll_address = kiq_ring_->slot_address(kiq_ring_->wptr_slot());
  kp.doorbell_dword = doorbell_dword(d.kiq);
  MecDoorbellRange range;
  range.kiq_doorbell = d.kiq;
  range.user_queue_end = d.user_queue_end;
  range.enlarged = enlarged_mec_doorbell_range(chip_, microcode_.versions);
  range.aperture_bytes = params_.doorbell_aperture_bytes;
  const GcStatus kiq = cp_.kiq_init(kp, range, mode, buffers_.kiq_mqd.words.first(kMqdWords), buffers_.kiq_backup.words.first(kMqdWords),
                                    kiq_ring_->words());
  if (kiq != GcStatus::kOk) [[unlikely]] return fail(report, BringUpStage::kKiq, static_cast<uint32_t>(kiq));

  // Step 5: the graphics ring (10.3) and the preamble (7.9).
  if (gfx_ring_) {
    GfxRingParams gp;
    gp.ring_address = gfx_ring_->gpu_address();
    gp.ring_bytes = kGfxRingBytes;
    gp.rptr_address = gfx_ring_->slot_address(gfx_ring_->rptr_slot());
    gp.wptr_poll_address = gfx_ring_->slot_address(gfx_ring_->wptr_slot());
    gp.use_doorbell = true;
    gp.doorbell_dword = doorbell_dword(d.gfx_ring0);
    const GcStatus start = cp_.gfx_ring_start(gp);
    if (start != GcStatus::kOk) [[unlikely]] return fail(report, BringUpStage::kGfxRing, static_cast<uint32_t>(start));
    const GcStatus preamble = start_gfx_preamble(gc_);
    if (preamble != GcStatus::kOk) [[unlikely]] return fail(report, BringUpStage::kGfxRing, static_cast<uint32_t>(preamble));
    uint32_t at = 0;
    if (gfx_ring_->begin(kGfxPreambleWords, &at) != RingError::kNone) [[unlikely]] return fail(report, BringUpStage::kGfxRing, 0x100);
    amd_core::AmdCorePm4Writer writer(gfx_ring_->words(), at, kGfxPreambleWords, amd_core::CpGeneration::kGfx9);
    if (!emit_gfx_preamble(gc_, writer) || !writer.ok()) [[unlikely]] {
      gfx_ring_->undo();
      return fail(report, BringUpStage::kGfxRing, 0x101);
    }
    gfx_ring_->commit(writer.written());
  }

  // Step 6: the MEC on, the kernel compute queues' MQDs (10.5), then the KIQ maps them (10.6).
  const GcStatus mec_on = gc_.cp_compute_enable(true);
  if (mec_on != GcStatus::kOk) [[unlikely]] return fail(report, BringUpStage::kComputeQueues, static_cast<uint32_t>(mec_on));
  queue_count_ = 0;
  for (uint32_t i = 0; i < params_.compute_rings; ++i) {
    const MqdParams p = mqd_params(i);
    const QueuePlace place = kernel_compute_queue(i);
    const GcStatus mqd = cp_.init_mqd(place, p, mode, buffers_.compute_mqd[i].words.first(kMqdWords),
                                      buffers_.compute_backup[i].words.first(kMqdWords), compute_ring_[i]->words());
    if (mqd != GcStatus::kOk) [[unlikely]] return fail(report, BringUpStage::kComputeQueues, static_cast<uint32_t>(mqd));
    queues_[i].place = place;
    queues_[i].doorbell_dword = p.doorbell_dword;
    queues_[i].mqd_address = p.mqd_address;
    queues_[i].wptr_poll_address = p.wptr_poll_address;
    ++queue_count_;
  }
  // The KIQ answers before anything is mapped through it.
  report->kiq_test = amd_core::ring_test_pm4(*kiq_ring_, mmio_, amd_core::CpGeneration::kGfx9, scratch_register(), true);
  if (report->kiq_test != RingTestResult::kPassed) [[unlikely]] {
    return fail(report, BringUpStage::kKiq, static_cast<uint32_t>(report->kiq_test));
  }
  const amd_core::KiqStatus mapped = AmdGfx9Cp::map_kernel_queues(*kiq_, kernel_queues(), 0);
  if (mapped != amd_core::KiqStatus::kOk) [[unlikely]] return fail(report, BringUpStage::kKiq, 0x200 + static_cast<uint32_t>(mapped));

  // Step 7: the graphics ring must pass; a compute ring that fails is marked not ready (the ring test does that) and the rest goes on.
  if (gfx_ring_) {
    report->gfx_test = amd_core::ring_test_pm4(*gfx_ring_, mmio_, amd_core::CpGeneration::kGfx9, scratch_register(), false);
    if (report->gfx_test != RingTestResult::kPassed) [[unlikely]] {
      return fail(report, BringUpStage::kGfxRing, static_cast<uint32_t>(report->gfx_test));
    }
  }
  for (uint32_t i = 0; i < params_.compute_rings; ++i) {
    report->compute_test[i] = amd_core::ring_test_pm4(*compute_ring_[i], mmio_, amd_core::CpGeneration::kGfx9, scratch_register(), false);
    if (report->compute_test[i] == RingTestResult::kPassed) {
      ++report->compute_rings_ready;
    } else {
      compute_ring_[i]->set_ready(false);
    }
  }
  // Step 8.
  if (discrete) gc_.gui_idle_interrupts(true);
  return true;
}

bool AmdGfx9BringUp::step_sdma(BringUpReport* report) {
  const uint32_t engines = sdma_.engines();
  SdmaEngineSetup setups[kMaxSdmaEngines];
  for (uint32_t e = 0; e < engines; ++e) {
    auto queue = [&](const AmdCoreRing& ring, uint32_t doorbell) {
      SdmaQueueParams q;
      q.ring_address = ring.gpu_address();
      q.ring_bytes = kSdmaRingBytes;
      q.rptr_address = ring.slot_address(ring.rptr_slot());
      q.wptr_poll_address = ring.slot_address(ring.wptr_slot());
      q.use_doorbell = true;
      q.doorbell_dword = doorbell;
      q.write_pointer = ring.write_pointer();
      return q;
    };
    setups[e].gfx = queue(*sdma_ring_[e][0], sdma_ring_[e][0]->config().doorbell_slot);
    setups[e].has_page = page_queues_;
    if (page_queues_) setups[e].page = queue(*sdma_ring_[e][1], sdma_ring_[e][1]->config().doorbell_slot);
    if (!microcode_.psp_loaded) setups[e].microcode = microcode_.sdma_microcode[sdma_file_per_engine(chip_) && e == 1 ? 1 : 0];
  }
  SdmaStartOptions options;
  options.direct_load = !microcode_.psp_loaded;
  options.firmware_version = microcode_.sdma_version;
  options.virtual_function = params_.virtual_function;
  const SdmaStatus started = sdma_.start(ArrayView<const SdmaEngineSetup>(setups, engines), options);
  if (started != SdmaStatus::kOk) [[unlikely]] return fail(report, BringUpStage::kSdma, static_cast<uint32_t>(started));
  for (uint32_t e = 0; e < engines; ++e) {
    for (uint32_t q = 0; q < 2; ++q) {
      if (!sdma_ring_[e][q]) continue;
      report->sdma_test[e][q] = amd_core::ring_test_sdma(*sdma_ring_[e][q], mmio_, amd_core::SdmaVersion::k4);
      if (report->sdma_test[e][q] != RingTestResult::kPassed) [[unlikely]] {
        return fail(report, BringUpStage::kSdma, 0x100 + static_cast<uint32_t>(report->sdma_test[e][q]));
      }
    }
  }
  return true;
}

void AmdGfx9BringUp::step_clock_gating(BringUpReport* report) {
  const uint32_t flags = clock_gating_flags(chip_);
  const GcStatus gfx = power_.set_clock_gating(true);
  if (gfx != GcStatus::kOk) [[unlikely]] {
    report->failed = BringUpStage::kLateInit;
    report->detail = static_cast<uint32_t>(gfx);
    return;
  }
  // Each kind the chip's flags name; kAbsent marks a kind the documents give no sequence for (open gaps), which stays off.
  auto sdma = [&](SdmaStatus s) { report->clock_gating_absent += s == SdmaStatus::kAbsent; return s == SdmaStatus::kOk || s == SdmaStatus::kAbsent; };
  auto nbio = [&](NbioStatus s) { report->clock_gating_absent += s == NbioStatus::kAbsent; return s == NbioStatus::kOk || s == NbioStatus::kAbsent; };
  auto hub = [&](HubStatus s) { report->clock_gating_absent += s == HubStatus::kAbsent; return s == HubStatus::kOk || s == HubStatus::kAbsent; };
  bool ok = true;
  if (flags & kCgSdmaMgcg) ok &= sdma(sdma_.set_medium_grain_clock_gating(true));
  if (flags & kCgSdmaLs) ok &= sdma(sdma_.set_light_sleep(true));
  if (!params_.virtual_function) {
    if (flags & kCgBifMgcg) ok &= nbio(nbio_.set_medium_grain_clock_gating(true));
    if (flags & kCgBifLs) ok &= nbio(nbio_.set_light_sleep(true));
    if (flags & kCgMcMgcg) ok &= hub(gmc_.hub(HubId::kMm0).set_medium_grain_clock_gating(true));
    if (flags & kCgMcLs) ok &= hub(gmc_.hub(HubId::kMm0).set_light_sleep(true));
  }
  const GmcStatus hdp = gmc_.set_hdp_light_sleep(true);
  ok &= hdp == GmcStatus::kOk;
  if (!ok) [[unlikely]] {
    report->failed = BringUpStage::kLateInit;
    report->detail = 0x300;
  }
}

bool AmdGfx9BringUp::gating_used() const {
  if (params_.virtual_function || gfxoff_.control == nullptr) return false;
  // GC 9.2.1 only toggles GFXOFF through the SMU (15.3); the others gate the GFXOFF set of 15.5.
  if (chip_info(chip_).ip.gc == ip_version(9, 2, 1)) return gfxoff_.enabled;
  return (pg_flags_ & kGfxoffPgSet) != 0;
}

bool AmdGfx9BringUp::step_ras_late_init(BringUpReport* report) {
  // 15.8: only on a cold boot (the CP firmware of several boards does not move the read pointer when the GDS clear runs during a
  // resume; a reset's re-init is a resume here), and only where RAS covers the GFX block.
  if (!params_.gfx_ras || !AmdGfx9Ras::supported(chip_) || resuming_) return true;
  AmdCoreRing* ring = compute_ring_[0].get();
  if (ring != nullptr && ring->ready()) {
    const GcStatus gds = ras_.clear_gds(*ring);
    if (gds != GcStatus::kOk) [[unlikely]] return fail(report, BringUpStage::kLateInit, 0x500 + static_cast<uint32_t>(gds));
    report->ras_gds_cleared = gds_info(chip_).gds_bytes != 0;
  } else {
    report->ras_gds_skipped = true;   // the dispatch needs a ready compute ring 0
  }
  // The counters start from zero (Vega.Ras.md: the query's walk without the values); Aldebaran also its MMHUB 1.7 counters and the
  // error-status registers, which the query clears.
  GcStatus reset = ras_.reset();
  if (reset == GcStatus::kOk && chip_ == Chip::kAldebaran) {
    reset = ras_.reset_mmhub();
    RasErrorStatus status;
    if (reset == GcStatus::kOk) reset = ras_.query_error_status(&status);
  }
  if (reset != GcStatus::kOk) [[unlikely]] return fail(report, BringUpStage::kLateInit, 0x580 + static_cast<uint32_t>(reset));
  report->ras_counters_reset = true;
  return true;
}

bool AmdGfx9BringUp::step_power_gating(BringUpReport* report) {
  // A gate that fails half-way has still re-allowed GFXOFF (decision D29), so the unwinding must ungate: mark it first.
  on_.power_gating = true;
  const GcStatus gate = power_.set_power_gating(true, pg_flags_, gfxoff_.control);
  if (gate != GcStatus::kOk) [[unlikely]] return fail(report, BringUpStage::kLateInit, 0x400 + static_cast<uint32_t>(gate));
  report->power_gated = true;
  return true;
}

GcStatus AmdGfx9BringUp::ungate() {
  if (!on_.power_gating) return GcStatus::kOk;
  on_.power_gating = false;
  // 15.3 runtime step 1: GFXOFF is disallowed synchronously before anything else, so the graphics core is on for what follows.
  return power_.set_power_gating(false, pg_flags_, gfxoff_.control);
}

void AmdGfx9BringUp::undo() {
  // The steps that ran, in the order of 7.12 after the ungate. A first bring-up also gives its buffers back.
  gmc_.attach_kiq(nullptr, false);
  (void)ungate();
  if (on_.gfx) {
    GfxFiniParams p;
    p.config = params_.gc_config;
    p.reason = GfxFiniReason::kUnload;
    p.queues = kernel_queues();
    p.kiq = (kiq_ && kiq_ring_ && kiq_ring_->ready() && queue_count_ != 0) ? kiq_.get() : nullptr;
    (void)gfx_fini_.fini(p);
  }
  if (on_.sdma) sdma_.fini();
  if (on_.gmc) (void)gmc_.gart_disable();
  if (on_.ih && ih_) (void)ih_->disable();
  if (on_.nbio) (void)nbio_.hw_fini();
  if (on_.microcode) platform_.unload_microcode(false);
  on_ = Enabled();
  drop_rings();
  if (!resuming_) release_buffers();
  running_ = false;
}

bool AmdGfx9BringUp::fini(GfxFiniReason reason, GfxFiniResult* gfx_result) {
  if (!running_) [[unlikely]] return false;
  // The flushes go back to MMIO before the KIQ is stopped (and before its ring and fences are dropped).
  gmc_.attach_kiq(nullptr, false);
  bool ok = true;
  // Power gating off and GFXOFF left (15.3 runtime step 1) before any register of the graphics core is touched.
  ok &= ungate() == GcStatus::kOk;
  // 7.12: the graphics core (steps 1-7).
  GfxFiniParams p;
  p.config = params_.gc_config;
  p.reason = reason;
  p.queues = kernel_queues();
  p.kiq = (kiq_ && kiq_ring_ && kiq_ring_->ready()) ? kiq_.get() : nullptr;
  const GfxFiniResult gfx = gfx_fini_.fini(p);
  if (gfx_result) *gfx_result = gfx;
  ok &= gfx.status == GcStatus::kOk && gfx.unmap == amd_core::KiqStatus::kOk;
  // Then SDMA (13.1.3), GMC (GART off on every hub, fault interrupts off), IH, the common block.
  sdma_.fini();
  ok &= gmc_.gart_disable() == GmcStatus::kOk;
  ok &= ih_ && ih_->disable() == IhStatus::kOk;
  ok &= nbio_.hw_fini() == NbioStatus::kOk;
  // A suspend and a reset keep the PSP (the reset itself goes through it, 15.6; the reload follows in resume); only an unload drops it.
  platform_.unload_microcode(reason != GfxFiniReason::kUnload);
  on_ = Enabled();
  drop_rings();
  running_ = false;
  if (reason == GfxFiniReason::kUnload) release_buffers();
  return ok;
}

}  // namespace hardware::amd_gfx9
