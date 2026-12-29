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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGfx.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xCp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDoorbells.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGolden.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xIh.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xMqd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xRlc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xWords.hpp"

namespace hardware::amd_navi1x {

namespace {

using amd_core::AmdCorePm4Writer;
using amd_core::CpGeneration;
using amd_core::RingType;

GfxStatus from_rlc(RlcStatus status) {
  switch (status) {
    case RlcStatus::kOk: return GfxStatus::kOk;
    case RlcStatus::kAutoloadTimeout: return GfxStatus::kTimeout;
    case RlcStatus::kBadImage: return GfxStatus::kBadImage;
    case RlcStatus::kGuardedWriteFailed: return GfxStatus::kRefused;
    case RlcStatus::kNotBootable: return GfxStatus::kRefused;
    case RlcStatus::kBadArgument: return GfxStatus::kBadArgument;
  }
  return GfxStatus::kBadArgument;
}

GfxStatus from_cp(CpStatus status) {
  switch (status) {
    case CpStatus::kOk: return GfxStatus::kOk;
    case CpStatus::kBusy: return GfxStatus::kTimeout;
    case CpStatus::kCacheTimeout: return GfxStatus::kTimeout;
    case CpStatus::kGuardedWriteFailed: return GfxStatus::kRefused;
    case CpStatus::kBadArgument: return GfxStatus::kBadArgument;
  }
  return GfxStatus::kBadArgument;
}

GfxStatus from_kiq(KiqStatus status) {
  switch (status) {
    case KiqStatus::kOk: return GfxStatus::kOk;
    case KiqStatus::kTimeout: return GfxStatus::kTimeout;
    case KiqStatus::kNoWriteback: return GfxStatus::kNoMemory;
    case KiqStatus::kBusy:
    case KiqStatus::kNoRoom:
    case KiqStatus::kNotReady:
    case KiqStatus::kBadRequest: return GfxStatus::kRefused;
  }
  return GfxStatus::kRefused;
}

GfxStatus from_ring(amd_core::RingError error) {
  switch (error) {
    case amd_core::RingError::kNone: return GfxStatus::kOk;
    case amd_core::RingError::kNoWriteback: return GfxStatus::kNoMemory;
    case amd_core::RingError::kBadConfig:
    case amd_core::RingError::kNoRoom:
    case amd_core::RingError::kNotReady: return GfxStatus::kBadArgument;
  }
  return GfxStatus::kBadArgument;
}

}  // namespace

bool kiq_queue(uint32_t compute_rings, uint32_t* queue) {
  *queue = 0;
  if (compute_rings == 0 || compute_rings > kKernelComputeRings) [[unlikely]] return false;
  uint32_t used = 0;   // queues of pipe kKiqPipe taken by kernel compute rings
  for (uint32_t ring = 0; ring < compute_rings; ++ring) {
    ComputeRingPlace place;
    if (!compute_ring_place(ring, compute_rings, &place)) [[unlikely]] return false;
    used |= static_cast<uint32_t>(place.pipe == kKiqPipe) << place.queue;
  }
  const uint32_t free = ~used & ((1u << kQueuesPerPipe) - 1);
  *queue = static_cast<uint32_t>(__builtin_ctz(free));   // at most two queues of eight are used: `free` is never 0
  return true;
}

const char* gfx_step_name(GfxStep step) {
  switch (step) {
    case GfxStep::kNone: return "none";
    case GfxStep::kArguments: return "arguments";
    case GfxStep::kGolden: return "golden registers";
    case GfxStep::kConstants: return "constants";
    case GfxStep::kClearState: return "clear state";
    case GfxStep::kRlc: return "RLC";
    case GfxStep::kTcpHarvest: return "TCP harvest";
    case GfxStep::kCpLoad: return "CP microcode";
    case GfxStep::kCpHalt: return "CP halt";
    case GfxStep::kKiq: return "KIQ";
    case GfxStep::kGfxRing: return "graphics ring";
    case GfxStep::kComputeRings: return "compute rings";
    case GfxStep::kRingTest: return "ring test";
    case GfxStep::kInterrupts: return "interrupts";
  }
  return "unknown";
}

const char* gfx_status_name(GfxStatus status) {
  switch (status) {
    case GfxStatus::kOk: return "ok";
    case GfxStatus::kBadArgument: return "bad argument";
    case GfxStatus::kNoMemory: return "out of memory";
    case GfxStatus::kTimeout: return "timed out";
    case GfxStatus::kRefused: return "refused";
    case GfxStatus::kBadImage: return "bad image";
    case GfxStatus::kBadLayout: return "bad layout";
    case GfxStatus::kRingFailed: return "ring test failed";
  }
  return "unknown";
}

GfxStatus AmdNavi1xGfx::allocate(uint64_t bytes, uint64_t alignment, amd_fw::Placement placement, amd_fw::GpuBuffer* out) {
  *out = amd_fw::GpuBuffer{};
  if (!memory_.allocate(bytes, alignment, placement, out)) [[unlikely]] {
    *out = amd_fw::GpuBuffer{};
    return GfxStatus::kNoMemory;
  }
  // The allocator zeroes GTT; VRAM keeps what was there, and every buffer here must start zeroed (an MQD's unused words, the EOP buffer).
  out->cpu.fill(0);
  return GfxStatus::kOk;
}

void AmdNavi1xGfx::release(amd_fw::GpuBuffer& buffer) {
  if (buffer.valid()) memory_.release(buffer);
  buffer = amd_fw::GpuBuffer{};
}

GfxResult AmdNavi1xGfx::fail(GfxStep step, GfxStatus status, uint32_t ring) {
  GfxResult result;
  result.step = step;
  result.status = status;
  result.ring = ring;
  return result;
}

void AmdNavi1xGfx::shutdown() {
  if (touched_) {
    // Halting stops every queue the CP runs; the RLC keeps running (the PSP's autoload owns it, 7.6).
    cp_compute_halt(gc_, true);
    (void)cp_gfx_halt(gc_, true);
    touched_ = false;
  }
  running_ = false;
  kiq_.reset();
  kiq_fences_.reset();
  kiq_ring_.reset();
  gfx_ring_.reset();
  cleaner_.reset();
  for (ComputeQueue& queue : compute_) {
    queue.ring.reset();
    release(queue.mqd);
    release(queue.eop);
    release(queue.ring_buffer);
    queue.place = ComputeRingPlace{};
  }
  compute_count_ = 0;
  release(csib_);
  csib_bytes_ = 0;
  release(kiq_mqd_);
  release(kiq_eop_);
  release(kiq_ring_buffer_);
  release(gfx_ring_buffer_);
  for (amd_fw::GpuBuffer& code : cp_code_) release(code);
}

GfxResult AmdNavi1xGfx::start(const GfxSetup& setup) {
  shutdown();
  const GfxResult result = run(setup);
  if (!result.ok()) [[unlikely]] shutdown();   // nothing half started stays behind
  return result;
}

GfxResult AmdNavi1xGfx::run(const GfxSetup& setup) {
  setup_ = setup;
  config_ = GcConfig{};
  const bool direct = setup.path == LoadPath::kDirect;
  if (setup.chip == nullptr || setup.firmware == nullptr || setup.compute_rings == 0 || setup.compute_rings > kKernelComputeRings ||
      (direct && (!setup.firmware->present(Image::kRlc) || !setup.firmware->present(Image::kPfp) || !setup.firmware->present(Image::kCe) ||
                  !setup.firmware->present(Image::kMe) || !setup.firmware->present(Image::kMec)))) [[unlikely]] {
    return fail(GfxStep::kArguments, GfxStatus::kBadArgument);
  }
  if (!kiq_queue(setup.compute_rings, &kiq_queue_)) [[unlikely]] return fail(GfxStep::kArguments, GfxStatus::kBadArgument);
  const CpFirmware cp = setup.firmware->cp_firmware();
  cleaner_.emplace(setup.chip->chip, cp);   // section 8's rule; no program is installed (open gap)

  // Step 1.
  const GoldenStatus golden = apply_graphics_golden(gc_, setup.chip->chip, setup.with_spm);
  if (golden != GoldenStatus::kOk) [[unlikely]] {
    return fail(GfxStep::kGolden, golden == GoldenStatus::kSafeModeTimeout ? GfxStatus::kTimeout : GfxStatus::kRefused);
  }
  // Step 2: GPA mode off, so that the CP fetches the microcode this unit places by GPU virtual address (direct loading only).
  if (direct) {
    (void)gc_.update(reg::gc::kCpcPspDebug, kGpaOverride, kGpaOverride);
    (void)gc_.update(reg::gc::kCpgPspDebug, kGpaOverride, kGpaOverride);
  }
  // Step 4 (step 3, the cleaner shader, has no program to upload).
  (void)gc_.program_grbm_cam();
  // Step 5.
  if (read_constants(gc_, *setup.chip, setup.layout, &config_) != ConfigStatus::kOk) [[unlikely]] {
    return fail(GfxStep::kConstants, GfxStatus::kBadLayout);
  }
  program_vmid_apertures(gc_);
  // Step 6.
  GfxResult result = build_clear_state();
  if (!result.ok()) [[unlikely]] return result;
  result = start_rlc();
  if (!result.ok()) [[unlikely]] return result;
  // Step 7.
  if (apply_tcp_harvest(gc_, *setup.chip, setup.layout, config_.addr.shader_engines) != ConfigStatus::kOk) [[unlikely]] {
    return fail(GfxStep::kTcpHarvest, GfxStatus::kBadLayout);
  }
  // Step 8: 7.8. Halt both (also before a direct load, step 1 of "Direct microcode loading").
  touched_ = true;
  cp_compute_halt(gc_, true);
  const CpStatus halt = cp_gfx_halt(gc_, true);
  if (halt != CpStatus::kOk) [[unlikely]] return fail(GfxStep::kCpHalt, from_cp(halt));
  if (direct) {
    result = load_cp_direct();
    if (!result.ok()) [[unlikely]] return result;
  }
  result = start_kiq(cp);
  if (!result.ok()) [[unlikely]] return result;
  result = start_gfx_ring();
  if (!result.ok()) [[unlikely]] return result;
  result = map_compute_rings();
  if (!result.ok()) [[unlikely]] return result;
  result = test_rings();
  if (!result.ok()) [[unlikely]] return result;
  // Step 9.
  result = enable_interrupts();
  if (!result.ok()) [[unlikely]] return result;
  running_ = true;
  return GfxResult{};
}

GfxResult AmdNavi1xGfx::build_clear_state() {
  // 7.6: the stream the RLC replays (no SET_BASE), in video memory, flushed through the HDP before the RLC reads it (9.4).
  const uint32_t words = clear_state_words(false);
  const GfxStatus status = allocate(uint64_t{words} * 4, 4096, amd_fw::Placement::Vram, &csib_);
  if (status != GfxStatus::kOk) [[unlikely]] return fail(GfxStep::kClearState, status);
  const ArrayView<uint32_t> view = words_of(csib_.cpu);
  if (view.size() < words) [[unlikely]] return fail(GfxStep::kClearState, GfxStatus::kNoMemory);
  AmdCorePm4Writer writer(view.first(words), CpGeneration::kGfx10);
  if (!write_clear_state(writer, config_.tile_steering, false) || writer.written() != words) [[unlikely]] {
    return fail(GfxStep::kClearState, GfxStatus::kBadArgument);
  }
  csib_bytes_ = words * 4;
  gmc_.hdp_flush();
  return GfxResult{};
}

GfxResult AmdNavi1xGfx::start_rlc() {
  RlcStatus status;
  if (setup_.path == LoadPath::kPsp) {
    status = rlc_bring_up_psp(gc_, csib_.gpu_address, csib_bytes_);
  } else {
    const RlcImage& rlc = setup_.firmware->rlc();
    status = rlc_bring_up_direct(gc_, rlc.ucode, rlc.header.ucode_version, csib_.gpu_address, csib_bytes_, setup_.gfxoff_used);
  }
  if (status != RlcStatus::kOk) [[unlikely]] return fail(GfxStep::kRlc, from_rlc(status));
  return GfxResult{};
}

GfxResult AmdNavi1xGfx::load_cp_direct() {
  struct Engine {
    Image image;
    CpEngineId id;
  };
  static constexpr Engine kEngines[] = {
      {Image::kPfp, CpEngineId::kPfp}, {Image::kCe, CpEngineId::kCe}, {Image::kMe, CpEngineId::kMe}, {Image::kMec, CpEngineId::kMec}};
  static_assert(sizeof(kEngines) / sizeof(kEngines[0]) == sizeof(cp_code_) / sizeof(cp_code_[0]), "one code buffer per engine");
  for (uint32_t i = 0; i < 4; ++i) {
    const amd_fw::GfxV1& image = setup_.firmware->cp(kEngines[i].image);
    if (image.payload.empty() || (image.payload.size() & 3) != 0) [[unlikely]] return fail(GfxStep::kCpLoad, GfxStatus::kBadImage);
    // Step 1: the code (the payload, without the header) in a 4 KiB-aligned video-memory buffer, flushed before the engine fetches it.
    const GfxStatus status = allocate(image.payload.size(), 4096, amd_fw::Placement::Vram, &cp_code_[i]);
    if (status != GfxStatus::kOk) [[unlikely]] return fail(GfxStep::kCpLoad, status);
    if (!cp_code_[i].cpu.first(image.payload.size()).copy_from(image.payload)) [[unlikely]] {
      return fail(GfxStep::kCpLoad, GfxStatus::kNoMemory);
    }
    gmc_.hdp_flush();
    // Steps 2 to 5.
    const CpStatus loaded = cp_load_engine(gc_, kEngines[i].id, cp_code_[i].gpu_address, image.jump_table, image.header.ucode_version);
    if (loaded != CpStatus::kOk) [[unlikely]] return fail(GfxStep::kCpLoad, from_cp(loaded));
  }
  return GfxResult{};
}

GfxStatus AmdNavi1xGfx::make_ring(RingType type, const amd_fw::GpuBuffer& buffer, uint32_t doorbell_number,
                                  Optional<amd_core::AmdCoreRing>& out) {
  amd_core::RingConfig config;
  config.type = type;
  config.wptr_64 = true;            // GC 10 graphics and compute rings
  config.use_doorbell = true;
  config.doorbell_slot = doorbell::slot(doorbell_number);
  config.doorbell_64 = true;
  const ArrayView<uint32_t> words = words_of(buffer.cpu);
  if (words.empty()) [[unlikely]] return GfxStatus::kBadArgument;
  amd_core::AmdCoreRing& ring = out.emplace(config, words, buffer.gpu_address, writeback_, gc_.mmio(), &doorbells_);
  const GfxStatus status = from_ring(ring.init());
  if (status != GfxStatus::kOk) [[unlikely]] out.reset();
  return status;
}

GfxStatus AmdNavi1xGfx::compute_mqd(const amd_fw::GpuBuffer& mqd, const amd_fw::GpuBuffer& eop, const amd_core::AmdCoreRing& ring,
                                    uint32_t me, uint32_t pipe, uint32_t queue, uint32_t doorbell_number, bool high_priority, bool kiq) {
  ComputeQueueSetup setup;
  setup.mqd_address = mqd.gpu_address;
  setup.eop_address = eop.gpu_address;
  setup.ring_address = ring.gpu_address();
  setup.ring_bytes = ring.size_words() * 4;
  setup.rptr_address = ring.slot_address(ring.rptr_slot());
  setup.wptr_address = ring.slot_address(ring.wptr_slot());
  setup.use_doorbell = true;
  setup.doorbell_slot = doorbell::slot(doorbell_number);
  setup.high_priority = high_priority;
  setup.kiq = kiq;
  const ComputeDefaults defaults = read_compute_defaults(gc_, me, pipe, queue);
  if (!init_compute_mqd(words_of(mqd.cpu), setup, defaults)) [[unlikely]] return GfxStatus::kBadArgument;
  return GfxStatus::kOk;
}

GfxResult AmdNavi1xGfx::start_kiq(const CpFirmware& cp) {
  // 7.8 step 1: the KIQ's queue (both engines are halted).
  if (!kiq_select(gc_, kKiqMe, kKiqPipe, kiq_queue_)) [[unlikely]] return fail(GfxStep::kKiq, GfxStatus::kBadArgument);
  // Step 2: compute released, the KIQ's MQD, EOP buffer and ring, committed by register writes.
  cp_compute_halt(gc_, false);
  GfxStatus status = allocate(kMqdBytes, 4096, amd_fw::Placement::Gtt, &kiq_mqd_);
  if (status == GfxStatus::kOk) status = allocate(kEopBytes, 4096, amd_fw::Placement::Vram, &kiq_eop_);
  if (status == GfxStatus::kOk) status = allocate(kKiqRingBytes, 4096, amd_fw::Placement::Gtt, &kiq_ring_buffer_);
  if (status != GfxStatus::kOk) [[unlikely]] return fail(GfxStep::kKiq, status);
  status = make_ring(RingType::kKiq, kiq_ring_buffer_, doorbell::kKiq, kiq_ring_);
  if (status != GfxStatus::kOk) [[unlikely]] return fail(GfxStep::kKiq, status);
  amd_core::AmdCoreRing& ring = kiq_ring_.value();
  status = compute_mqd(kiq_mqd_, kiq_eop_, ring, kKiqMe, kKiqPipe, kiq_queue_, doorbell::kKiq, false, true);
  if (status != GfxStatus::kOk) [[unlikely]] return fail(GfxStep::kKiq, status);
  const QueueStatus commit = commit_kiq(gc_, ArrayView<const uint32_t>(words_of(kiq_mqd_.cpu)), kKiqMe, kKiqPipe, kiq_queue_, true,
                                        doorbell::kKiq, gc_.virtual_function());
  if (commit != QueueStatus::kOk) [[unlikely]] {
    return fail(GfxStep::kKiq, commit == QueueStatus::kTimeout ? GfxStatus::kTimeout : GfxStatus::kBadArgument);
  }
  ring.set_ready(true);
  amd_core::AmdCoreFences& fences =
      kiq_fences_.emplace(writeback_, ring.fence_slot(), amd_core::ring_defaults(RingType::kKiq).hw_submissions, gc_.time());
  if (!fences.valid()) [[unlikely]] return fail(GfxStep::kKiq, GfxStatus::kBadArgument);
  kiq_.emplace(ring, fences, gc_.time(), cp);
  return GfxResult{};
}

GfxResult AmdNavi1xGfx::start_gfx_ring() {
  // 7.8 step 3: graphics released, then the legacy ring of 7.9 and the clear state on it.
  const CpStatus release = cp_gfx_halt(gc_, false);
  if (release != CpStatus::kOk) [[unlikely]] return fail(GfxStep::kCpHalt, from_cp(release));
  cp_legacy_context(gc_);
  uint32_t number = 0;
  if (!doorbell::gfx_ring(0, &number)) [[unlikely]] return fail(GfxStep::kGfxRing, GfxStatus::kBadArgument);
  GfxStatus status = allocate(kGfxRingBytes, 4096, amd_fw::Placement::Gtt, &gfx_ring_buffer_);
  if (status != GfxStatus::kOk) [[unlikely]] return fail(GfxStep::kGfxRing, status);
  status = make_ring(RingType::kGfx, gfx_ring_buffer_, number, gfx_ring_);
  if (status != GfxStatus::kOk) [[unlikely]] return fail(GfxStep::kGfxRing, status);
  amd_core::AmdCoreRing& ring = gfx_ring_.value();
  LegacyRing legacy;
  legacy.ring_address = ring.gpu_address();
  legacy.ring_bytes = ring.size_words() * 4;
  legacy.rptr_address = ring.slot_address(ring.rptr_slot());
  legacy.wptr_poll_address = ring.slot_address(ring.wptr_slot());
  legacy.doorbell_index = doorbell::slot(number);
  const CpStatus programmed = cp_program_legacy_ring(gc_, legacy);
  if (programmed != CpStatus::kOk) [[unlikely]] return fail(GfxStep::kGfxRing, from_cp(programmed));
  ring.set_ready(true);
  const uint32_t words = clear_state_words(true);
  uint32_t start = 0;
  if (ring.begin(words, &start) != amd_core::RingError::kNone) [[unlikely]] return fail(GfxStep::kGfxRing, GfxStatus::kBadArgument);
  AmdCorePm4Writer writer(ring.words(), start, words, CpGeneration::kGfx10);
  if (!write_clear_state(writer, config_.tile_steering, true)) [[unlikely]] {
    ring.undo();
    return fail(GfxStep::kGfxRing, GfxStatus::kBadArgument);
  }
  ring.commit(writer.written());
  return GfxResult{};
}

GfxResult AmdNavi1xGfx::map_compute_rings() {
  // 7.8 step 4: SET_RESOURCES with the kernel's compute queues, then one MAP_QUEUES per ring.
  AmdNavi1xKiq& kiq = kiq_.value();
  const GfxStatus resources = from_kiq(kiq.set_resources(kernel_queue_mask(setup_.compute_rings), cleaner_.value().address()));
  if (resources != GfxStatus::kOk) [[unlikely]] return fail(GfxStep::kComputeRings, resources);
  for (uint32_t i = 0; i < setup_.compute_rings; ++i) {
    ComputeQueue& queue = compute_[i];
    compute_count_ = i + 1;   // shutdown() releases what this iteration allocates, also on failure
    if (!compute_ring_place(i, setup_.compute_rings, &queue.place)) [[unlikely]] return fail(GfxStep::kComputeRings, GfxStatus::kBadArgument, i);
    GfxStatus status = allocate(kMqdBytes, 4096, amd_fw::Placement::Gtt, &queue.mqd);
    if (status == GfxStatus::kOk) status = allocate(kEopBytes, 4096, amd_fw::Placement::Vram, &queue.eop);
    if (status == GfxStatus::kOk) status = allocate(kComputeRingBytes, 4096, amd_fw::Placement::Gtt, &queue.ring_buffer);
    if (status == GfxStatus::kOk) status = make_ring(RingType::kCompute, queue.ring_buffer, queue.place.doorbell, queue.ring);
    if (status != GfxStatus::kOk) [[unlikely]] return fail(GfxStep::kComputeRings, status, i);
    const amd_core::AmdCoreRing& ring = queue.ring.value();
    status = compute_mqd(queue.mqd, queue.eop, ring, queue.place.me, queue.place.pipe, queue.place.queue, queue.place.doorbell,
                         queue.place.high_priority, false);
    if (status != GfxStatus::kOk) [[unlikely]] return fail(GfxStep::kComputeRings, status, i);
    amd_core::MapQueue map;
    map.queue = queue.place.queue;
    map.pipe = queue.place.pipe;
    map.me = queue.place.me;
    map.engine = amd_core::KiqEngine::kCompute;
    map.doorbell_slot = doorbell::slot(queue.place.doorbell);
    map.mqd_address = queue.mqd.gpu_address;
    map.wptr_address = ring.slot_address(ring.wptr_slot());
    status = from_kiq(kiq.map_queue(map));
    if (status != GfxStatus::kOk) [[unlikely]] return fail(GfxStep::kComputeRings, status, i);
    queue.ring.value().set_ready(true);
  }
  return GfxResult{};
}

GfxResult AmdNavi1xGfx::test_rings() {
  // 7.8 step 4: the KIQ ring drained (its own ring test); step 5: every ring.
  if (ring_test(kiq_ring_.value(), gc_) != amd_core::RingTestResult::kPassed) [[unlikely]] {
    return fail(GfxStep::kRingTest, GfxStatus::kRingFailed, kKiqRingIndex);
  }
  if (ring_test(gfx_ring_.value(), gc_) != amd_core::RingTestResult::kPassed) [[unlikely]] {
    return fail(GfxStep::kRingTest, GfxStatus::kRingFailed, kGfxRingIndex);
  }
  for (uint32_t i = 0; i < compute_count_; ++i) {
    if (ring_test(compute_[i].ring.value(), gc_) != amd_core::RingTestResult::kPassed) [[unlikely]] {
      return fail(GfxStep::kRingTest, GfxStatus::kRingFailed, i);
    }
  }
  return GfxResult{};
}

GfxResult AmdNavi1xGfx::enable_interrupts() {
  // 7.3 step 9 on the kernel's graphics pipe (14.4 sources 183, 184, 185).
  static constexpr CpInterrupt kSources[] = {CpInterrupt::kPrivilegedRegister, CpInterrupt::kPrivilegedInstruction, CpInterrupt::kBadOpcode};
  for (const CpInterrupt source : kSources) {
    if (!set_gfx_interrupt(gc_, 0, source, true)) [[unlikely]] return fail(GfxStep::kInterrupts, GfxStatus::kBadArgument);
  }
  return GfxResult{};
}

}  // namespace hardware::amd_navi1x
