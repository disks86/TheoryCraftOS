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

// The Gen7 steps of GT bring-up (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 7) as MemoryAndSubmission's GT hooks
// (IIntelMemGtHooks, MemoryAndSubmission.md section 7), and the ring bring-up of section 10.
//
// MemoryAndSubmission's IntelMemGt runs steps 1 to 5 itself (resources, forcewake, sanitize, GGTT) and then calls the hooks in its own
// order: load_firmware, start_engines, apply_workarounds, create_golden_contexts. The Gen7 steps are mapped onto them like this:
//
//   load_firmware         Gen7 has no GuC or HuC (section 8): nothing to load.
//   start_engines         step 6 (clock gating and chicken bits), step 7 (GT setup and GT workarounds), step 8 (PPGTT enable and the
//                         aliasing PPGTT, made on the first start and kept across suspend: its directory lives in the GGTT, whose
//                         shadow MemoryAndSubmission writes back on resume), step 9 (each engine's ring bring-up).
//   apply_workarounds     the rest of step 9: the engine workarounds of section 16; on resume also step 10 (interrupts).
//   create_golden_contexts step 10 (interrupts) and step 11 (the default render context), through IIntelGen7GtStages.
//   stop_engines          each started ring stopped, in reverse order (also before suspend).
//
// The IntelMemGtParts given to IntelMemGt leave `aliasing`, `reset`, `rc6` and `rps` null: this unit has its own PPGTT, reset, RC6 and
// RPS (the status file says why); step 12 (power) is IntelGen7Power, run by the registration after IntelMemGt::initialize().
//
// A failing hook undoes what it did itself before it returns; IntelMemGt then undoes the earlier hooks (stop_engines,
// unload_firmware) in reverse order.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Ppgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Reset.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Workarounds.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGt.hpp"

namespace hardware::intel_gen7 {

// RING_CTL bits, RING_INSTPM bits (section 5).
inline constexpr uint32_t kRingCtlValid = 1u << 0;
inline constexpr uint32_t kInstpmTlbInvalidate = 1u << 9, kInstpmSyncFlush = 1u << 5;
inline constexpr uint32_t kRingModePpgttEnable = 1u << 9;   // RING_MODE_GEN7, masked
inline constexpr uint32_t kRingMinBytes = 4096, kRingMaxBytes = 2u << 20, kKernelRingBytes = 16 * 1024;

// Where one engine's ring runs.
struct Gen7RingSetup {
  uint32_t status_page = 0;   // GGTT address of the status page (4 KiB aligned)
  uint32_t ring = 0;          // GGTT address of the ring buffer (4 KiB aligned)
  uint32_t ring_size = kKernelRingBytes;   // a multiple of 4 KiB, up to 2 MiB
  uint32_t pp_dir = 0;        // the address space's RING_PP_DIR_BASE value (section 9)
  uint32_t head = 0;          // the offset to resume at (0 for a fresh ring)
  uint32_t tail = 0;          // the real tail when commands are already queued (step 11), else equal to head
};

class IntelGen7Rings {
 public:
  static constexpr uint64_t kTlbFlushTimeoutUs = 2'000;
  static constexpr uint64_t kHeadWriteTimeoutUs = 50'000;
  static constexpr uint64_t kRingValidTimeoutUs = 5'000;
  static constexpr uint64_t kStopTimeoutUs = 20'000;
  static constexpr uint64_t kPollIntervalUs = 10;

  IntelGen7Rings(IIntelGen7Mmio& mmio, driver::ITimeSource& time, IntelGen7Reset& reset, const Gen7Variant& variant)
      : mmio_(mmio), time_(time), reset_(reset), variant_(variant) {}

  // Section 10 "Ring bring-up", steps 1 to 11, with forcewake held. Ok; BadArgument (an engine the chip lacks, a misaligned address or
  // size, an offset past the ring or not 8-byte aligned); Timeout (the status page did not read back, the TLB flush, HEAD, or RING_CTL
  // valid did not settle in time); NoWake; Dead (all-ones). A failing bring-up leaves the ring stopped (RING_CTL = 0).
  [[nodiscard]] intel_mem::MemStatus bring_up(Engine engine, const Gen7RingSetup& setup);
  // Section 10 "Stopping a ring" with the kernel's longest wait; a ring that does not stop is reported, not refused.
  [[nodiscard]] intel_mem::MemStatus stop(Engine engine, StopOutcome* out);

 private:
  [[nodiscard]] intel_mem::MemStatus wait_bits(uint32_t offset, uint32_t mask, uint32_t value, uint64_t timeout_us);
  [[nodiscard]] intel_mem::MemStatus run(Engine engine, const Gen7RingSetup& setup);

  IIntelGen7Mmio& mmio_;
  driver::ITimeSource& time_;
  IntelGen7Reset& reset_;
  Gen7Variant variant_;
};

uint32_t status_page_register(Engine engine);

// Steps 10 and 11 of section 7, done by parts outside the GT (the interrupt unit and the default context).
class IIntelGen7GtStages {
 public:
  [[nodiscard]] virtual intel_mem::MemStatus enable_interrupts() = 0;
  virtual void disable_interrupts() = 0;
  // The default render context: recorded once, then kept (section 7 step 11). Not called on resume.
  [[nodiscard]] virtual intel_mem::MemStatus create_default_context() = 0;

 protected:
  ~IIntelGen7GtStages() = default;
};

// The GGTT addresses of each engine's status page and ring (the registration allocates them from the GGTT).
struct Gen7EngineMemory {
  uint32_t status_page[kEngineCount] = {};
  uint32_t ring[kEngineCount] = {};
  uint32_t ring_size = kKernelRingBytes;
};

class IntelGen7GtHooks final : public intel_mem::IIntelMemGtHooks {
 public:
  IntelGen7GtHooks(IIntelGen7Mmio& mmio, IntelGen7Rings& rings, IntelGen7Ppgtt& ppgtt, IIntelGen7GtStages& stages,
                   const Gen7Variant& variant, const Gen7EngineMemory& memory, const GtSetupOptions& options)
      : mmio_(mmio), rings_(rings), ppgtt_(ppgtt), stages_(stages), variant_(variant), memory_(memory), options_(options) {}
  IntelGen7GtHooks(const IntelGen7GtHooks&) = delete;
  IntelGen7GtHooks& operator=(const IntelGen7GtHooks&) = delete;
  ~IntelGen7GtHooks() = default;

  [[nodiscard]] intel_mem::MemStatus load_firmware(bool resume) override;
  [[nodiscard]] intel_mem::MemStatus start_engines(bool resume) override;
  [[nodiscard]] intel_mem::MemStatus apply_workarounds(bool resume) override;
  [[nodiscard]] intel_mem::MemStatus create_golden_contexts() override;
  void stop_engines() override;
  void unload_firmware() override {}

  // The engines whose rings are running (engine_bit set).
  uint32_t started() const { return started_; }
  bool interrupts_enabled() const { return interrupts_; }
  // Section 7 steps 6 to 8 again (a full reset loses them: IIntelGen7ResetHooks::reinit_gt).
  [[nodiscard]] intel_mem::MemStatus reinit_gt();
  // One engine's ring bring-up resuming at `head` (IIntelGen7ResetHooks::bring_up_engine), then its workarounds.
  [[nodiscard]] intel_mem::MemStatus restart_engine(Engine engine, uint32_t head);
  // Step 10 on resume (interrupts again; the default context survives in memory). apply_workarounds(true) calls it.
  [[nodiscard]] intel_mem::MemStatus resume_interrupts();

 private:
  Gen7RingSetup setup_for(Engine engine, uint32_t head) const;

  IIntelGen7Mmio& mmio_;
  IntelGen7Rings& rings_;
  IntelGen7Ppgtt& ppgtt_;
  IIntelGen7GtStages& stages_;
  Gen7Variant variant_;
  Gen7EngineMemory memory_;
  GtSetupOptions options_;
  uint32_t started_ = 0;
  bool interrupts_ = false;
  bool made_ppgtt_ = false;
};

}  // namespace hardware::intel_gen7
