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

// The SDMA 5.2 engines of GC 10.3 as a block of the device bring-up (docs/Hardware/AMD/Navi2x.md 18, after the graphics core; 10.3;
// 15.3 / 15.4 gating; 15.7 S0ix), driven by AmdgpuCore's sequencer (amd_core::AmdCoreBringUp):
//   software init  one kernel ring per instance in GTT (kSdmaBlockRingWords) and a slot page holding its read-pointer, write-pointer and
//                  ring-test slots (the engine writes the read pointer back through the GART);
//   hardware init  the 10.3 start of every instance (AmdNavi2xSdma::start), the ring test of 10.3 step 5 on each, the GFXOFF hold of the
//                  Van Gogh workaround given back once the test ring is idle, and the trap (fence) interrupt of Navi1x.md 14.4;
//   gating         SDMA medium-grain clock gating and light sleep per the chip's flags and the firmware gates of 8 (AmdNavi2xSdmaGating);
//                  a feature the flags or firmware do not allow is not an error (the clocks stay ungated);
//   suspend        S3 / shutdown: trap off, Navi1x.md 10.8 stop. S0ix: nothing at all (15.7 step 3: SDMA 5.x is in the GFX power domain,
//                  the hardware keeps its state, the work survives in the rings), and the gating is not changed either (step 2);
//   resume         S3: the hardware init again (the rings start empty). S0ix: nothing (step 6: the rings resume from where they stopped).
// The firmware itself is loaded by the PSP before this block runs.
//
// Threads: the IAmdBlock calls run one at a time (device start, stop, power transitions). Submissions go to sdma() from any thread once
// hardware init returned true, and stop before suspend / fini (AmdNavi2xSdma's rule).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreBringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xClockGating.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xSdma.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xSmu.hpp"

namespace hardware::amd_navi2x {

// The kernel ring of an instance. The document gives no SDMA kernel-ring size; the 1024-dword size of the kernel rings of 7.7 is used
// (a power of two the RB_SIZE field takes, Navi2x.md 10.3 step 4.2).
inline constexpr uint32_t kSdmaBlockRingWords = 1024;
inline constexpr uint64_t kSdmaBlockRingBytes = kSdmaBlockRingWords * 4ull;
// The slot page of an instance: read pointer at 0 (2 words), write pointer at 8 (2 words), ring-test slot at 16.
inline constexpr uint64_t kSdmaBlockSlotBytes = 4096;
inline constexpr uint32_t kSdmaRptrSlotWord = 0, kSdmaWptrSlotWord = 2, kSdmaTestSlotWord = 4;

enum class SdmaBlockStep : uint8_t {
  kNone,
  kMemory,     // software init: a ring or slot page could not be allocated, or its CPU view is not word-aligned
  kStart,      // the 10.3 start refused (sdma_status() says why)
  kRingTest,   // the ring test of an instance (failed_instance())
  kTrap,       // the trap interrupt of an instance could not be enabled
  kNotReady,   // hardware init before software init
};
const char* sdma_block_step_name(SdmaBlockStep step);

struct SdmaBlockConfig {
  bool virtual_function = false;
  uint32_t cg_flags = 0;            // effective_cg_flags() of the function (15.3)
  uint32_t firmware_version = 0;    // the SDMA firmware the PSP loaded (the gates of 8)
  uint32_t phase_quantum = kSdmaPhaseQuantumDefault;
};

class AmdNavi2xSdmaBlock final : public amd_core::IAmdBlock {
 public:
  // `gfx` gives the GC register bases, `memory` the GTT (the bring-up's AmdNavi2xGpuMemory), `platform` the NBIO doorbell range and the
  // GFXOFF vote, `doorbells` BAR 2. All outlive the block.
  AmdNavi2xSdmaBlock(AmdNavi2xGfx& gfx, const Navi2xIdentity& id, IFwMemory& memory, ISdmaPlatform& platform,
                     driver::IRegisterSpace* doorbells, const SdmaBlockConfig& config);
  AmdNavi2xSdmaBlock(const AmdNavi2xSdmaBlock&) = delete;
  AmdNavi2xSdmaBlock& operator=(const AmdNavi2xSdmaBlock&) = delete;
  ~AmdNavi2xSdmaBlock() {
    hw_fini();
    sw_fini();
  }

  // The reason of the next suspend and resume (15.7). Set by the bring-up before it calls the sequencer.
  void set_s0ix(bool s0ix) { s0ix_ = s0ix; }

  // The SDMA firmware version the PSP read (before this block's hardware init): the gating gates of 8.
  void set_firmware_version(uint32_t version) {
    config_.firmware_version = version;
    gating_.set_firmware_version(version);
  }
  uint32_t firmware_version() const { return config_.firmware_version; }

  // --- IAmdBlock
  amd_core::BlockGroup group() const override { return amd_core::BlockGroup::kSdma; }
  [[nodiscard]] bool sw_init() override;
  [[nodiscard]] bool hw_init() override;
  [[nodiscard]] bool late_init() override { return true; }
  void set_clock_gating(bool enable) override;
  // SDMA 5.2 has no power gating of its own: it is part of the GFX power domain (GFXOFF, the SMU's).
  void set_power_gating(bool enable) override { (void)enable; }
  [[nodiscard]] bool suspend() override;
  [[nodiscard]] bool resume() override;
  void hw_fini() override;
  void sw_fini() override;

  AmdNavi2xSdma& sdma() { return sdma_; }
  uint32_t instances() const { return sdma_.instances(); }
  bool running() const { return running_; }
  // What the last failing call stopped at.
  SdmaBlockStep step() const { return step_; }
  SdmaStatus sdma_status() const { return sdma_status_; }
  uint32_t failed_instance() const { return failed_instance_; }
  // Whether medium-grain clock gating / light sleep are on (requests the flags or firmware refuse leave them off).
  bool clock_gated() const { return clock_gated_; }
  bool light_sleep() const { return light_sleep_; }
  // The ring memory of an instance (empty views before software init).
  const SdmaRingMemory& ring(uint32_t instance) const { return rings_[instance < kSdmaMaxInstances ? instance : 0]; }

 private:
  [[nodiscard]] bool fail(SdmaBlockStep step, SdmaStatus status, uint32_t instance);
  void stop_engines();

  IFwMemory& memory_;
  SdmaBlockConfig config_;
  AmdNavi2xSdma sdma_;
  AmdNavi2xSdmaGating gating_;
  amd_fw::GpuBuffer ring_buffers_[kSdmaMaxInstances];
  amd_fw::GpuBuffer slot_buffers_[kSdmaMaxInstances];
  SdmaRingMemory rings_[kSdmaMaxInstances];
  ArrayView<uint32_t> test_slots_[kSdmaMaxInstances];
  uint64_t test_slot_gpu_[kSdmaMaxInstances] = {};
  SdmaBlockStep step_ = SdmaBlockStep::kNone;
  SdmaStatus sdma_status_ = SdmaStatus::kOk;
  uint32_t failed_instance_ = 0;
  bool allocated_ = false;
  bool running_ = false;
  bool clock_gated_ = false;
  bool light_sleep_ = false;
  bool s0ix_ = false;
  bool held_in_s0ix_ = false;   // suspended in S0ix: the engines kept running and resume does nothing
};

}  // namespace hardware::amd_navi2x
