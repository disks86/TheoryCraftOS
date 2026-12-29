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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xSdmaQueues.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDoorbells.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGolden.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xWords.hpp"

namespace hardware::amd_navi1x {
namespace {

constexpr uint64_t kPage = 4096;

}  // namespace

const char* sdma_queues_step_name(SdmaQueuesStep step) {
  switch (step) {
    case SdmaQueuesStep::kNone: return "none";
    case SdmaQueuesStep::kArguments: return "arguments";
    case SdmaQueuesStep::kGolden: return "golden registers";
    case SdmaQueuesStep::kRings: return "rings";
    case SdmaQueuesStep::kStart: return "start";
    case SdmaQueuesStep::kGartFlush: return "GART flush route";
  }
  return "unknown";
}

const char* sdma_status_name(SdmaStatus status) {
  switch (status) {
    case SdmaStatus::kOk: return "ok";
    case SdmaStatus::kBadArgument: return "bad argument";
    case SdmaStatus::kBadImage: return "bad image";
    case SdmaStatus::kRingTestFailed: return "ring test failed";
    case SdmaStatus::kFreezeTimeout: return "freeze timed out";
    case SdmaStatus::kPreemptTimeout: return "preemption timed out";
    case SdmaStatus::kNoRoom: return "no room";
    case SdmaStatus::kFenceTimeout: return "fence timed out";
    case SdmaStatus::kNotRunning: return "not running";
  }
  return "unknown";
}

SdmaQueuesResult AmdNavi1xSdmaQueues::fail(SdmaQueuesStep step, SdmaStatus status, bool no_memory) {
  shutdown();
  SdmaQueuesResult result;
  result.step = step;
  result.status = status;
  result.no_memory = no_memory;
  return result;
}

void AmdNavi1xSdmaQueues::shutdown() {
  // The GART flush falls back to the direct path before the ring it uses goes away.
  if (flush_.has_value()) {
    gmc_.set_gart_flush(nullptr);
    flush_.reset();
    engines_.give_back(Hub::kGfx, flush_engine_);
    flush_engine_ = 0;
  }
  if (touched_) {
    sdma_.stop();
    touched_ = false;
  }
  running_ = false;
  for (Queue& queue : queues_) {
    queue.fences.reset();
    queue.ring.reset();   // gives its write-back slots back
    if (queue.buffer.valid()) memory_.release(queue.buffer);
    queue.buffer = amd_fw::GpuBuffer{};
  }
}

SdmaQueuesResult AmdNavi1xSdmaQueues::make_queue(uint32_t instance) {
  Queue& queue = queues_[instance];
  if (!memory_.allocate(kSdmaRingBytes, kPage, amd_fw::Placement::Gtt, &queue.buffer)) [[unlikely]] {
    return fail(SdmaQueuesStep::kRings, SdmaStatus::kOk, true);
  }
  queue.buffer.cpu.fill(0);
  const ArrayView<uint32_t> words = words_of(queue.buffer.cpu);
  uint32_t number = 0;
  if (words.size() != kSdmaRingBytes / 4 || !doorbell::sdma_engine(instance, &number)) [[unlikely]] {
    return fail(SdmaQueuesStep::kRings, SdmaStatus::kBadArgument);
  }
  amd_core::RingConfig config;
  config.type = amd_core::RingType::kSdma;
  config.wptr_64 = true;   // SDMA 5.0
  config.use_doorbell = true;
  config.doorbell_slot = doorbell::slot(number);
  config.doorbell_64 = true;
  amd_core::AmdCoreRing& ring = queue.ring.emplace(config, words, queue.buffer.gpu_address, writeback_, gc_.mmio(), &doorbells_);
  const amd_core::RingError error = ring.init();
  if (error != amd_core::RingError::kNone) [[unlikely]] {
    // Out of write-back slots is the only refusal a well-formed ring can meet.
    return fail(SdmaQueuesStep::kRings, SdmaStatus::kBadArgument, error == amd_core::RingError::kNoWriteback);
  }
  amd_core::AmdCoreFences& fences =
      queue.fences.emplace(writeback_, ring.fence_slot(), amd_core::ring_defaults(amd_core::RingType::kSdma).hw_submissions, time_);
  if (!fences.valid()) [[unlikely]] return fail(SdmaQueuesStep::kRings, SdmaStatus::kBadArgument);
  const SdmaStatus attached = sdma_.attach(instance, ring, fences);
  if (attached != SdmaStatus::kOk) [[unlikely]] return fail(SdmaQueuesStep::kRings, attached);
  return SdmaQueuesResult{};
}

SdmaQueuesResult AmdNavi1xSdmaQueues::run(const SdmaQueuesSetup& setup) {
  const bool direct = setup.path == LoadPath::kDirect;
  if (setup.chip == nullptr || setup.firmware == nullptr || setup.gart_pde == 0 ||
      (direct && (setup.firmware->sdma_code(0).empty() || setup.firmware->sdma_code(1).empty()))) [[unlikely]] {
    return fail(SdmaQueuesStep::kArguments, SdmaStatus::kBadArgument);
  }
  // Step 1.
  if (apply_sdma_golden(gc_, setup.chip->chip) != GoldenStatus::kOk) [[unlikely]] return fail(SdmaQueuesStep::kGolden);
  // Step 2.
  for (uint32_t i = 0; i < kSdmaInstances; ++i) {
    const SdmaQueuesResult made = make_queue(i);
    if (!made.ok()) [[unlikely]] return made;
  }
  // Step 3 (microcode only on the direct path: the PSP loaded the engines otherwise).
  SdmaMicrocode microcode[kSdmaInstances];
  for (uint32_t i = 0; i < kSdmaInstances && direct; ++i) {
    microcode[i].code = setup.firmware->sdma_code(i);
    microcode[i].version = setup.firmware->sdma_header(i).ucode_version;
  }
  touched_ = true;
  const SdmaStatus started = sdma_.start(direct ? microcode : nullptr);
  if (started != SdmaStatus::kOk) [[unlikely]] return fail(SdmaQueuesStep::kStart, started);
  // Step 4: instance 0 carries the kernel's GART flushes from now on (9.5: one engine only runs VMID 0 work).
  if (!engines_.take(Hub::kGfx, &flush_engine_)) [[unlikely]] return fail(SdmaQueuesStep::kGartFlush);
  gmc_.set_gart_flush(&flush_.emplace(sdma_, 0, flush_engine_, setup.gart_pde));
  running_ = true;
  return SdmaQueuesResult{};
}

SdmaQueuesResult AmdNavi1xSdmaQueues::start(const SdmaQueuesSetup& setup) {
  shutdown();
  return run(setup);
}

}  // namespace hardware::amd_navi1x
