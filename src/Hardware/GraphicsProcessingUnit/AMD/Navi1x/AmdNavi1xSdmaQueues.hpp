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

// 7.1 step 9 for the device: the kernel SDMA queues of Navi1x.md 10.8 brought up in the document's order and owned until shutdown.
//
//   1. the SDMA golden tables (10.8 / 7.4: sdma_5, or sdma_5_sriov on a Navi 12 VF, then the chip's own);
//   2. one kernel ring per instance (two on every Navi 1x, 1.3): GTT, page aligned, kSdmaRingBytes, 64-bit write pointer and doorbell
//      at the instance's doorbell of 4.1 (0x100, 0x10A), its write-back slots and its fence sequence;
//   3. AmdNavi1xSdma::start: the bare-metal pre-steps, steps 1-14 per instance with the ring test (direct microcode first on the direct
//      load path, the images of section 8);
//   4. the 9.5 workaround: the GFXHUB VMID 0 (GART) flush is routed through instance 0's ring (AmdNavi1xSdmaGartFlush on the GMC) with an
//      invalidation engine of the GFXHUB taken for that ring.
//
// A failure stops the sequence and shuts down what it started. shutdown() (also the destructor) gives the flush route back to the direct
// path first, then stops the engines, drops the rings and releases their memory. Thread context only.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xFwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGmc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xSdma.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi1x {

// The document gives no kernel SDMA ring size (the status file's open gaps); 64 KiB, as for the graphics and compute rings.
inline constexpr uint32_t kSdmaRingBytes = 64 * 1024;

enum class SdmaQueuesStep : uint8_t {
  kNone,
  kArguments,   // no chip or firmware, or the direct path without both SDMA images
  kGolden,      // step 1
  kRings,       // step 2: the ring memory, the write-back slots, the fences
  kStart,       // step 3
  kGartFlush,   // step 4: no free GFXHUB invalidation engine
};
const char* sdma_queues_step_name(SdmaQueuesStep step);

struct SdmaQueuesResult {
  SdmaQueuesStep step = SdmaQueuesStep::kNone;
  SdmaStatus status = SdmaStatus::kOk;   // kStart: the engine's answer
  bool no_memory = false;                // kRings: an allocation failed (else the ring or its slots were refused)
  bool ok() const { return step == SdmaQueuesStep::kNone; }
};
const char* sdma_status_name(SdmaStatus status);

struct SdmaQueuesSetup {
  const ChipInfo* chip = nullptr;
  LoadPath path = LoadPath::kPsp;
  const AmdNavi1xFirmware* firmware = nullptr;   // on the direct path the SDMA images
  uint64_t gart_pde = 0;                          // the GART root with VALID (AmdNavi1xMemory::gart_base_pde)
};

class AmdNavi1xSdmaQueues {
 public:
  AmdNavi1xSdmaQueues(AmdNavi1xGc& gc, AmdNavi1xGmc& gmc, IAmdNavi1xGpuMemory& memory, amd_core::AmdCoreWriteback& writeback,
                      driver::IRegisterSpace& doorbells, driver::ITimeSource& time)
      : gc_(gc), gmc_(gmc), memory_(memory), writeback_(writeback), doorbells_(doorbells), time_(time), sdma_(gc, kSdmaInstances) {}
  ~AmdNavi1xSdmaQueues() { shutdown(); }
  AmdNavi1xSdmaQueues(const AmdNavi1xSdmaQueues&) = delete;
  AmdNavi1xSdmaQueues& operator=(const AmdNavi1xSdmaQueues&) = delete;

  // Steps 1 to 4. A second start() shuts the first down; a failed one shuts itself down.
  [[nodiscard]] SdmaQueuesResult start(const SdmaQueuesSetup& setup);
  void shutdown();
  bool running() const { return running_; }

  AmdNavi1xSdma& sdma() { return sdma_; }
  amd_core::AmdCoreRing* ring(uint32_t instance) {
    return instance < kSdmaInstances && queues_[instance].ring.has_value() ? &queues_[instance].ring.value() : nullptr;
  }
  amd_core::AmdCoreFences* fences(uint32_t instance) {
    return instance < kSdmaInstances && queues_[instance].fences.has_value() ? &queues_[instance].fences.value() : nullptr;
  }
  bool gart_flush_installed() const { return flush_.has_value(); }
  uint32_t gart_flush_engine() const { return flush_engine_; }

 private:
  struct Queue {
    amd_fw::GpuBuffer buffer;
    Optional<amd_core::AmdCoreRing> ring;
    Optional<amd_core::AmdCoreFences> fences;
  };

  [[nodiscard]] SdmaQueuesResult run(const SdmaQueuesSetup& setup);
  [[nodiscard]] SdmaQueuesResult fail(SdmaQueuesStep step, SdmaStatus status = SdmaStatus::kOk, bool no_memory = false);
  [[nodiscard]] SdmaQueuesResult make_queue(uint32_t instance);

  AmdNavi1xGc& gc_;
  AmdNavi1xGmc& gmc_;
  IAmdNavi1xGpuMemory& memory_;
  amd_core::AmdCoreWriteback& writeback_;
  driver::IRegisterSpace& doorbells_;
  driver::ITimeSource& time_;
  AmdNavi1xSdma sdma_;
  AmdNavi1xEngineMap engines_;
  Queue queues_[kSdmaInstances];
  Optional<AmdNavi1xSdmaGartFlush> flush_;
  uint32_t flush_engine_ = 0;
  bool touched_ = false;   // the engines were started at least once: shutdown() stops them
  bool running_ = false;
};

}  // namespace hardware::amd_navi1x
