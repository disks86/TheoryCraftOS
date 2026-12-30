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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xGcBlock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xClearState.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xGpuMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xIrq.hpp"

namespace hardware::amd_navi2x {

namespace {

// The rings, MQDs and the clear-state buffer are read and written by the CPU as 32-bit words. GPU buffers are page-aligned, so the view
// casts; try_cast refuses anything else instead of stopping the OS.
bool words_of(const amd_fw::GpuBuffer& buffer, ArrayView<uint32_t>* out) { return buffer.cpu.try_cast<uint32_t>(out); }

uint32_t clamp_compute_rings(uint32_t requested) { return requested == 0 ? 1 : requested > kMaxComputeRings ? kMaxComputeRings : requested; }

}  // namespace

const char* gc_block_step_name(GcBlockStep step) {
  switch (step) {
    case GcBlockStep::kNone: return "none";
    case GcBlockStep::kNotReady: return "not initialized";
    case GcBlockStep::kMemory: return "buffer memory";
    case GcBlockStep::kGolden: return "golden registers";
    case GcBlockStep::kCam: return "GRBM CAM";
    case GcBlockStep::kConstants: return "constants";
    case GcBlockStep::kRlc: return "RLC";
    case GcBlockStep::kRings: return "ring objects";
    case GcBlockStep::kCp: return "command processor";
    case GcBlockStep::kRingTest: return "ring test";
    case GcBlockStep::kBinner: return "binner workaround";
    case GcBlockStep::kIbTest: return "IB test";
    case GcBlockStep::kInterrupts: return "end-of-pipe interrupts";
  }
  return "?";
}

AmdNavi2xGcBlock::AmdNavi2xGcBlock(AmdNavi2xGfx& gfx, IFwMemory& memory, allocators::IAllocator& allocator,
                                   driver::IRegisterSpace* doorbells, const GcBlockConfig& config)
    : gfx_(gfx),
      memory_(memory),
      allocator_(allocator),
      doorbells_(doorbells),
      config_(config),
      compute_rings_(clamp_compute_rings(config.compute_rings)),
      gating_(gfx, config.cg_flags),
      power_(gfx, config.gfxoff ? *config.gfxoff : static_cast<IGfxoffControl&>(no_gfxoff_), config.virtual_function) {}

uint32_t AmdNavi2xGcBlock::clear_state_bytes() const { return clear_state_buffer_words() * 4; }

bool AmdNavi2xGcBlock::allocate(uint64_t bytes, amd_fw::Placement placement, amd_fw::GpuBuffer* out) {
  if (!memory_.allocate(bytes, kGpuPage, placement, out)) [[unlikely]] return false;
  ArrayView<uint32_t> words;
  if (!words_of(*out, &words) || words.size() * 4 < bytes) [[unlikely]] {
    memory_.release(*out);
    *out = amd_fw::GpuBuffer();
    return false;
  }
  return true;
}

// --- software init ------------------------------------------------------------------------------------------------------------------

bool AmdNavi2xGcBlock::sw_init() {
  step_ = GcBlockStep::kNone;
  if (allocated_) return true;
  if (writeback_ == nullptr || !writeback_->valid() || doorbells_ == nullptr) [[unlikely]] return fail(GcBlockStep::kNotReady);
  // 7.6 and 7.10: the RLC and the CP read these from video memory.
  const uint64_t csb_bytes = (uint64_t{clear_state_bytes()} + kGpuPage - 1) & ~(kGpuPage - 1);
  bool ok = allocate(csb_bytes, amd_fw::Placement::Vram, &csb_buffer_) &&
            allocate(kGpuPage, amd_fw::Placement::Vram, &cleaner_buffer_);
  // The rings and queue pages are GTT: the CP writes the read pointers and EOP events through the GART, the CPU the packets.
  const uint32_t queues = 1 + kGfxRings + compute_rings_;
  for (uint32_t q = 0; ok && q < queues; ++q) {
    const uint32_t words = q == kGcRingKiq ? kGcKiqRingWords : q < kGcRingCompute0 ? kGcGfxRingWords : kGcComputeRingWords;
    ok = allocate(words * 4ull, amd_fw::Placement::Gtt, &ring_buffers_[q]) &&
         allocate(kGcQueuePageBytes, amd_fw::Placement::Gtt, &queue_pages_[q]);
  }
  ok = ok && allocate(kGcIbPageBytes, amd_fw::Placement::Gtt, &ib_page_);
  if (!ok) [[unlikely]] {
    sw_fini();
    return fail(GcBlockStep::kMemory);
  }
  allocated_ = true;
  return true;
}

void AmdNavi2xGcBlock::sw_fini() {
  stop_engines();
  // Also after a failure part-way through software init: whatever was allocated is given back.
  auto give_back = [this](amd_fw::GpuBuffer& b) {
    if (b.valid()) memory_.release(b);
    b = amd_fw::GpuBuffer();
  };
  give_back(csb_buffer_);
  give_back(cleaner_buffer_);
  for (amd_fw::GpuBuffer& b : ring_buffers_) give_back(b);
  for (amd_fw::GpuBuffer& b : queue_pages_) give_back(b);
  give_back(ib_page_);
  allocated_ = false;
  cleaner_used_ = false;
}

// --- hardware init (7.3) --------------------------------------------------------------------------------------------------------------

bool AmdNavi2xGcBlock::hw_init() {
  step_ = GcBlockStep::kNone;
  cp_status_ = CpStatus::kOk;
  gfx_status_ = GfxStatus::kOk;
  failed_ring_ = 0;
  if (!allocated_) [[unlikely]] return fail(GcBlockStep::kNotReady);
  if (running_) return true;
  const bool vf = config_.virtual_function;
  const bool gated = gating_.gfx_enabled() || power_.gated();

  // 1. Golden registers (7.4), not on a virtual function.
  if (!vf) {
    gfx_status_ = gfx_.apply_golden(gated);
    if (gfx_status_ != GfxStatus::kOk) [[unlikely]] return fail(GcBlockStep::kGolden);
  }
  // 2. The cleaner shader (7.10) when the firmware supports it; VRAM is written through BAR 0, so the HDP is flushed after.
  cleaner_used_ = false;
  if (cleaner_shader_supported(gfx_.chip().chip, config_.firmware)) {
    ArrayView<uint32_t> words;
    if (!words_of(cleaner_buffer_, &words) || !copy_cleaner_shader(words)) [[unlikely]] return fail(GcBlockStep::kMemory);
    cleaner_used_ = true;
  }
  // 3. Direct loading only (AmdNavi2xDirectLoad); the PSP loaded the firmware here.
  // 4. GRBM CAM (6.1; the APUs and virtual functions are left alone by program_cam).
  gfx_status_ = gfx_.program_cam(vf, &cam_programmed_);
  if (gfx_status_ != GfxStatus::kOk) [[unlikely]] return fail(GcBlockStep::kCam);
  // 5. Constants (7.5).
  gfx_status_ = gfx_.program_constants(config_.topology, &topology_);
  if (gfx_status_ != GfxStatus::kOk) [[unlikely]] return fail(GcBlockStep::kConstants);
  // 6. RLC (7.6): the clear-state buffer, then the PSP-loaded bring-up pointing at it.
  ArrayView<uint32_t> csb;
  if (!words_of(csb_buffer_, &csb) || !build_clear_state_buffer(csb)) [[unlikely]] return fail(GcBlockStep::kMemory);
  memory_.hdp_flush();
  const bool gfxoff_used = config_.gfxoff != nullptr && !vf;
  gfx_status_ = gfx_.rlc_resume_psp(csb_buffer_.gpu_address, clear_state_bytes(), gfxoff_used);
  if (gfx_status_ != GfxStatus::kOk) [[unlikely]] return fail(GcBlockStep::kRlc);
  // 7. The command processor and its queues (7.7), with the ring tests of 10.2.
  if (!make_rings()) [[unlikely]] {
    destroy_rings();
    return fail(GcBlockStep::kRings);
  }
  cp_status_ = cp_->start(cp_config());
  if (cp_status_ != CpStatus::kOk) [[unlikely]] {
    if (cp_status_ == CpStatus::kRingTestFailed || cp_status_ == CpStatus::kTimeout) {
      // The start reached the ring tests when it is running; name the first ring that failed.
      for (uint32_t i = 0; i < kGcQueues; ++i) {
        amd_core::AmdCoreRing* r = ring_slot(i);
        if (r != nullptr && !r->ready()) {
          failed_ring_ = i;
          break;
        }
      }
    }
    const bool reached_tests = cp_->running();
    stop_engines();
    return fail(reached_tests ? GcBlockStep::kRingTest : GcBlockStep::kCp);
  }
  // 8. Navi 21: the binner workaround (7.8).
  binner_applied_ = false;
  if (gfx_.chip().chip == Chip::kNavi21) {
    gfx_status_ = gfx_.binner_workaround(topology_, &binner_applied_);
    if (gfx_status_ != GfxStatus::kOk) [[unlikely]] {
      stop_engines();
      return fail(GcBlockStep::kBinner);
    }
  }
  // 9. The power brake (7.9), not on a virtual function.
  if (!vf) gfx_.enable_power_brake();
  // 10. The privileged-register, privileged-instruction and bad-opcode interrupts (14.4).
  set_cp_fault_interrupts(gfx_, true);
  interrupts_on_ = true;
  // 18 item 8: the IB test of every graphics and compute ring.
  if (!run_ib_tests()) [[unlikely]] {
    stop_engines();
    return fail(GcBlockStep::kIbTest);
  }
  // 14.4: the end-of-pipe interrupts of the pipes the rings' fences use.
  if (!set_end_of_pipe_interrupts(true)) [[unlikely]] {
    stop_engines();
    return fail(GcBlockStep::kInterrupts);
  }
  running_ = true;
  held_in_s0ix_ = false;
  return true;
}

amd_core::AmdCoreRing* AmdNavi2xGcBlock::ring_slot(uint32_t index) const {
  if (index == kGcRingKiq) return kiq_ring_.get();
  if (index < kGcRingCompute0) return gfx_rings_[index - kGcRingGfx0].get();
  if (index < kGcQueues) return compute_rings_objects_[index - kGcRingCompute0].get();
  return nullptr;
}

amd_core::AmdCoreRing* AmdNavi2xGcBlock::ring(uint32_t index) { return running_ ? ring_slot(index) : nullptr; }

amd_core::AmdCoreFences* AmdNavi2xGcBlock::fences(uint32_t index) {
  if (!running_ || index >= kGcQueues) return nullptr;
  return fences_[index].get();
}

bool AmdNavi2xGcBlock::make_rings() {
  driver::ITimeSource& time = gfx_.mmio().time();
  const uint32_t queues = 1 + kGfxRings + compute_rings_;
  for (uint32_t q = 0; q < queues; ++q) {
    amd_core::RingConfig rc;
    uint32_t words = kGcComputeRingWords;
    uint32_t doorbell = kComputeDoorbellFirst + (q - kGcRingCompute0);
    if (q == kGcRingKiq) {
      rc.type = amd_core::RingType::kKiq;
      words = kGcKiqRingWords;
      doorbell = kKiqDoorbell;
    } else if (q < kGcRingCompute0) {
      rc.type = amd_core::RingType::kGfx;
      words = kGcGfxRingWords;
      doorbell = kGfxDoorbells[q - kGcRingGfx0];
    } else {
      rc.type = amd_core::RingType::kCompute;
    }
    rc.wptr_64 = true;
    rc.use_doorbell = true;   // 4.1: every kernel CP ring has its doorbell, also the legacy graphics rings (7.7 step 3)
    rc.doorbell_slot = cp_doorbell_slot(doorbell);
    rc.doorbell_64 = true;
    ArrayView<uint32_t> view;
    if (!words_of(ring_buffers_[q], &view) || view.size() < words) [[unlikely]] return false;
    UniquePointer<amd_core::AmdCoreRing> r = UniquePointer<amd_core::AmdCoreRing>::make(
        allocator_, rc, view.first(words), ring_buffers_[q].gpu_address, *writeback_, gfx_.mmio(), doorbells_);
    if (!r || r->init() != amd_core::RingError::kNone) [[unlikely]] return false;
    fences_[q] = UniquePointer<amd_core::AmdCoreFences>::make(allocator_, *writeback_, r->fence_slot(),
                                                              amd_core::ring_defaults(rc.type).hw_submissions, time);
    if (!fences_[q] || !fences_[q]->valid()) [[unlikely]] return false;
    if (q == kGcRingKiq) {
      kiq_ring_ = static_cast<UniquePointer<amd_core::AmdCoreRing>&&>(r);
    } else if (q < kGcRingCompute0) {
      gfx_rings_[q - kGcRingGfx0] = static_cast<UniquePointer<amd_core::AmdCoreRing>&&>(r);
    } else {
      compute_rings_objects_[q - kGcRingCompute0] = static_cast<UniquePointer<amd_core::AmdCoreRing>&&>(r);
    }
  }
  kiq_ = UniquePointer<amd_core::AmdCoreKiq>::make(allocator_, *kiq_ring_, *fences_[kGcRingKiq], amd_core::CpGeneration::kGfx10, time);
  if (!kiq_) [[unlikely]] return false;
  cp_ = UniquePointer<AmdNavi2xCp>::make(allocator_, gfx_, *kiq_);
  return static_cast<bool>(cp_);
}

CpConfig AmdNavi2xGcBlock::cp_config() {
  auto queue = [this](amd_core::AmdCoreRing* r, uint32_t q) {
    CpQueue out;
    out.ring = r;
    ArrayView<uint32_t> page;
    if (r == nullptr || !words_of(queue_pages_[q], &page)) [[unlikely]] return out;   // refused by AmdNavi2xCp's check
    out.memory.mqd = page.subview(kGcMqdOffset / 4, cp_packet::kMqdWords);
    out.memory.backup = page.subview(kGcBackupOffset / 4, cp_packet::kMqdWords);
    out.memory.mqd_gpu = queue_pages_[q].gpu_address + kGcMqdOffset;
    out.memory.eop_gpu = queue_pages_[q].gpu_address + kGcEopOffset;
    return out;
  };
  CpConfig c;
  c.kiq = queue(kiq_ring_.get(), kGcRingKiq);
  c.gfx_rings = kGfxRings;
  for (uint32_t p = 0; p < kGfxRings; ++p) c.gfx[p] = queue(gfx_rings_[p].get(), kGcRingGfx0 + p);
  c.compute_rings = compute_rings_;
  for (uint32_t i = 0; i < compute_rings_; ++i) c.compute[i] = queue(compute_rings_objects_[i].get(), kGcRingCompute0 + i);
  c.legacy_gfx = config_.legacy_gfx;
  c.virtual_function = config_.virtual_function;
  c.cleaner_shader_gpu = cleaner_used_ ? cleaner_buffer_.gpu_address : 0;
  return c;
}

bool AmdNavi2xGcBlock::run_ib_tests() {
  ArrayView<uint32_t> page;
  if (!words_of(ib_page_, &page)) [[unlikely]] {
    cp_status_ = CpStatus::kBadArgument;
    return false;
  }
  IbTestMemory m;
  m.slot = page.first(1);
  m.slot_gpu = ib_page_.gpu_address;
  m.ib = page.subview(kGcIbOffset / 4, 8);
  m.ib_gpu = ib_page_.gpu_address + kGcIbOffset;
  const uint32_t queues = 1 + kGfxRings + compute_rings_;
  for (uint32_t q = kGcRingGfx0; q < queues; ++q) {
    amd_core::AmdCoreRing* r = ring_slot(q);
    cp_status_ = cp_->ib_test(*r, *fences_[q], m, kGcIbTestTimeoutUs);
    if (cp_status_ != CpStatus::kOk) [[unlikely]] {
      r->set_ready(false);
      failed_ring_ = q;
      return false;
    }
  }
  return true;
}

bool AmdNavi2xGcBlock::set_end_of_pipe_interrupts(bool enable) {
  bool ok = true;
  for (uint32_t p = 0; p < kGfxRings; ++p) ok = set_cp_end_of_pipe_interrupt(gfx_, 0, p, enable) && ok;
  const uint32_t pipes = compute_rings_ < kComputePipes ? compute_rings_ : kComputePipes;
  for (uint32_t p = 0; p < pipes; ++p) ok = set_cp_end_of_pipe_interrupt(gfx_, kKernelComputeMe, p, enable) && ok;
  return ok;
}

// --- stop -----------------------------------------------------------------------------------------------------------------------------

bool AmdNavi2xGcBlock::ungate_power() {
  if (!power_.gated()) return true;
  return power_.set_gating(false) == PowerGatingStatus::kOk;
}

void AmdNavi2xGcBlock::stop_engines() {
  if (interrupts_on_) {
    (void)set_end_of_pipe_interrupts(false);
    set_cp_fault_interrupts(gfx_, false);
    interrupts_on_ = false;
  }
  if (cp_ && cp_->running()) {
    // 7.3: on Van Gogh the CP un-gates power gating through this block first; then every queue is unmapped and both engines halt.
    stop_status_ = cp_->stop(this);
  }
  destroy_rings();
  running_ = false;
}

void AmdNavi2xGcBlock::destroy_rings() {
  // The CP and the KIQ refer to the rings and fences: they go first. Each ring gives its write-back slots back.
  cp_ = UniquePointer<AmdNavi2xCp>();
  kiq_ = UniquePointer<amd_core::AmdCoreKiq>();
  for (UniquePointer<amd_core::AmdCoreFences>& f : fences_) f = UniquePointer<amd_core::AmdCoreFences>();
  kiq_ring_ = UniquePointer<amd_core::AmdCoreRing>();
  for (UniquePointer<amd_core::AmdCoreRing>& r : gfx_rings_) r = UniquePointer<amd_core::AmdCoreRing>();
  for (UniquePointer<amd_core::AmdCoreRing>& r : compute_rings_objects_) r = UniquePointer<amd_core::AmdCoreRing>();
}

void AmdNavi2xGcBlock::hw_fini() {
  held_in_s0ix_ = false;
  stop_engines();
}

// --- gating (15.3, 15.4) ----------------------------------------------------------------------------------------------------------------

void AmdNavi2xGcBlock::set_clock_gating(bool enable) {
  // 15.7 step 2: on S0ix entry and exit the gating of the GFX block is left as it is.
  if (held_in_s0ix_ || (s0ix_ && running_ && !enable)) return;
  if (enable == gating_.gfx_enabled() || !gating_.any_gfx()) return;
  if (gating_.set_gfx(enable) != GfxStatus::kOk) [[unlikely]] ++gating_failures_;
}

void AmdNavi2xGcBlock::set_power_gating(bool enable) {
  if (held_in_s0ix_ || (s0ix_ && running_ && !enable)) return;
  // Without the SMU's vote there is no GFXOFF, and the APUs' RLC sequence of 15.4 is tied to it; a VF owns no power gating.
  if (config_.gfxoff == nullptr || config_.virtual_function || enable == power_.gated()) return;
  const PowerGatingStatus s = power_.set_gating(enable);
  if (s != PowerGatingStatus::kOk && s != PowerGatingStatus::kNotSupported) [[unlikely]] ++gating_failures_;
}

// --- suspend and resume (15.7) ----------------------------------------------------------------------------------------------------------

bool AmdNavi2xGcBlock::suspend() {
  step_ = GcBlockStep::kNone;
  if (s0ix_ && running_) {
    // Step 1: GFXOFF is allowed at once (the vote alone; the gating itself is not changed, step 2). Step 3: GFX is not suspended.
    s0ix_gfxoff_vote_ = false;
    if (config_.gfxoff != nullptr && !config_.virtual_function && !power_.gated()) {
      s0ix_gfxoff_vote_ = config_.gfxoff->set_gfxoff_allowed(true);
    }
    held_in_s0ix_ = true;
    return true;
  }
  stop_engines();
  return true;
}

bool AmdNavi2xGcBlock::resume() {
  if (held_in_s0ix_) {
    // Step 6: the rings resume from where they stopped; the GFXOFF vote of step 1 is taken back when power gating was off.
    held_in_s0ix_ = false;
    s0ix_ = false;
    step_ = GcBlockStep::kNone;
    if (s0ix_gfxoff_vote_ && !config_.gfxoff->set_gfxoff_allowed(false)) [[unlikely]] ++gating_failures_;
    s0ix_gfxoff_vote_ = false;
    return true;
  }
  s0ix_ = false;
  return hw_init();
}

}  // namespace hardware::amd_navi2x
