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

// One Sandy Bridge GT from firmware hand-off to three running engines and back (docs/Hardware/Intel/Gen6SandyBridge.md sections 7, 9.1,
// 9.2, 10.1, 10.2, 10.5, 14.3, 15.1 to 15.7), composed of the MemoryAndSubmission parts and this unit's own:
//
//   intel_mem::IntelMemGt runs the order: forcewake reset and hold (7.1 step 4), stolen memory and GEN6_STOLEN_RESERVED (7.1 step 3),
//   the GGTT with every entry on the scratch page and the last page kept free (7.2, 9.1), the aliasing PPGTT's directory in the GGTT
//   (9.2), then this class's hooks, then RC6 (15.1) last, so that the GT never powers down before the rings run (7.3 step 8).
//
// The hooks, in IntelMemGt's order:
//   start_engines      every interrupt masked and cleared (7.1 step 5), the full GT reset of 7.1 step 6 / 15.5 when asked (forcewake re-taken for the bring-up afterwards), the 16 fences
//                      cleared or restored (7.2 step 5, 15.5 step 8), 7.3 steps 1 to 5 (IntelGen6Setup), the rings, status pages and
//                      the PIPE_CONTROL scratch page allocated once and bound in the GGTT, and 7.4 for RCS, VCS and BCS (the blitter
//                      only on revisions from 8, section 16) with the aliasing directory (9.2);
//   apply_workarounds  the read-back of 18 item 7, the interrupts (7.3 step 7, 14.3), RPS and the ring-frequency table (7.3 step 8, 15.2,
//                      15.3);
//   create_golden_contexts  the default render context image: CXT_SIZE read, the image allocated and bound in the GGTT (10.5). Its golden
//                      state is written by the request tracker (IntelGen6Requests::start runs the golden batch in it and switches
//                      away so that the hardware saves it), which then calls set_default_context_ready().
//   stop_engines       RPS off, interrupts reset, the engines stopped (10.7); also before suspend (15.7).
//
// Memory (9.1, 9.2): bind()/bind_contiguous() place an object in the GGTT and map it at the same address in the aliasing PPGTT, which is
// the scheme 9.2 requires (the TLBs do not tag the address space) and also satisfies the Sandy Bridge erratum that MI and PIPE_CONTROL
// writes from unprivileged batches go through the GGTT at the address the command carries. consume_directory_reload() tells each
// engine's next request to reload PP_DIR_BASE (10.4) after a directory or entry change, a resume or a reset.
//
// Reset recovery (15.5): recover() runs step 1 (interrupts, RPS, RC6 off), IntelGen6Reset (steps 2 to 7), step 8 (fences) and step 9
// (7.3, the engines, interrupts, RPS, RC6). Step 10 (the guilty request skipped, the rest replayed) is IntelGen6Requests'. A reset that
// never completes returns Timeout with report->wedged: the engines, interrupts and power management stay off and running() stays true
// only in the sense that stop() is still needed to release the GT.
//
// Threading: initialize, stop, suspend, resume and recover take the life-cycle mutex; bind/unbind and the directory-reload bookkeeping take
// the memory mutex. Lock order: life cycle, then memory.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Engine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Interrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Power.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Reset.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Rps.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Setup.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemFence.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPcode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPpgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRc6.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRps.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemTlb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_gen6 {

// What the instance hands in. Every pointer is required.
struct GtPlatform {
  driver::IRegisterSpace* registers = nullptr;   // BAR 0 from offset 0 (registers in its first 2 MiB, 7.1 step 2)
  driver::IRegisterSpace* gtt = nullptr;         // BAR 0 from 2 MiB: the GGTT entry table
  driver::IRegisterSpace* config = nullptr;      // the PCI configuration space (GMCH control 0x50, BSM 0x5C)
  driver::ITimeSource* time = nullptr;
  allocators::IAllocator* allocator = nullptr;
  uint64_t aperture_bytes = 0;                   // BAR 2's size (checked by decode_probe_sizes)
};

struct GtOptions {
  bool reset_at_start = true;                    // 7.1 step 6 (recommended when the previous owner's state is unknown) and on resume
  bool per_process_gtt = true;                   // the aliasing PPGTT (9.2) and 7.3 step 5
  bool keep_firmware_swizzle = false;            // 9.6: a firmware framebuffer is taken over
  uint64_t preserve_start = 0, preserve_bytes = 0;   // 7.2 step 2: the firmware framebuffer's GGTT range
  uint32_t ring_bytes = 16 * 1024;               // 10.1: a multiple of 4 KiB up to 2 MiB
  bool error_interrupts = false;                 // InterruptOptions::error_interrupts
  uint32_t cpu_max_mhz = 0;                      // 15.3: the CPU's maximum frequency (required)
};

// One engine's ring and status page, as bound.
struct EngineMemory {
  bool started = false;
  uint64_t ring_ggtt = 0, status_ggtt = 0;
  ByteView ring, status;                         // CPU views (LLC: no clflush needed for the status page, 9.4)
  EngineReport report;                           // the last start or stop
};

// 10.5: align((ring + extended + pipeline) * 64, 4096) from CXT_SIZE (bits 23:18 ring, 11:6 extended, 5:0 pipeline). With the per-process
// GTT on the image is at least 11 pages (ContextImage companion, section 1).
uint64_t context_image_bytes(uint32_t cxt_size, bool per_process_gtt);

class IntelGen6Gt final : public intel_mem::IIntelMemGtHooks {
 public:
  static constexpr uint64_t kPage = 4096;

  // Null when a platform pointer is missing or memory runs out. The constructor needs every pointer of `platform`: use create().
  static UniquePointer<IntelGen6Gt> create(const Identity& identity, const GtPlatform& platform, const GtOptions& options);
  IntelGen6Gt(const Identity& identity, const GtPlatform& platform, const GtOptions& options);
  ~IntelGen6Gt();
  IntelGen6Gt(const IntelGen6Gt&) = delete;
  IntelGen6Gt& operator=(const IntelGen6Gt&) = delete;

  // Section 7. BadArgument for a missing platform piece, a ring size 10.1 refuses or no CPU frequency; OutOfMemory; otherwise the status
  // of the failing step (failed_step()). On failure nothing is left enabled (IntelMemGt's undo plus this class's stop_engines).
  [[nodiscard]] intel_mem::MemStatus initialize();
  [[nodiscard]] intel_mem::MemStatus stop();
  // 15.7 steps 2 to 4 (step 1, waiting for requests and switching to a kernel context, is IntelGen6Requests::suspend's).
  [[nodiscard]] intel_mem::MemStatus suspend();
  // 15.7 resume: 7.1 steps 4 to 6, the GGTT rewritten from its shadow, the fences, 7.3, 14.3.
  [[nodiscard]] intel_mem::MemStatus resume();
  // 15.5 steps 1 to 9 (see the header comment). NotReady unless running. Timeout with report->wedged: the GPU is dead, nothing re-enabled.
  [[nodiscard]] intel_mem::MemStatus recover(ResetReport* report);

  bool running() const;
  intel_mem::GtStep failed_step() const;
  intel_mem::MemStatus failed_status() const;

  // 9.1 / 9.2: an object bound in the GGTT and at the same address in the aliasing PPGTT. `pages` are bus addresses of 4 KiB pages.
  [[nodiscard]] intel_mem::MemStatus bind(ArrayView<const uint64_t> pages, intel_mem::CacheLevel cache, const intel_mem::GgttPlacement& placement,
                                          uint64_t* address);
  [[nodiscard]] intel_mem::MemStatus bind_contiguous(uint64_t physical, uint64_t bytes, intel_mem::CacheLevel cache,
                                                     const intel_mem::GgttPlacement& placement, uint64_t* address);
  // Both mappings removed (back to scratch) and the range freed. BadArgument for an address bind() did not return.
  [[nodiscard]] intel_mem::MemStatus unbind(uint64_t address, uint64_t bytes);
  // True once per engine after the directory or its entries changed (or after resume / reset): that request emits the 10.4 sequence.
  bool consume_directory_reload(Engine engine);
  // After a reset or resume CCID is 0 and the next render request must load its context again (7.5, 15.5 step 10).
  bool consume_context_lost();
  // Gives a reload taken by consume_directory_reload() back (the request that took it could not be written).
  void rearm_directory_reload(Engine engine);

  // Runtime power management (15.1, 15.2, 15.7): "parked" when the last request retired (RPS at its idle frequency, RC6 requested at
  // once), "unparked" when work arrives. RC6 is touched only while it is enabled (RC_CONTROL not 0), RPS only while enabled. NotReady
  // unless running.
  [[nodiscard]] intel_mem::MemStatus park();
  [[nodiscard]] intel_mem::MemStatus unpark();
  bool parked() const;
  // 15.8: while the OA unit counts RC6 must stay off; park() then leaves RC6 alone (IntelGen6Oa saves and restores RC6 itself).
  void set_oa_active(bool active) { __atomic_store_n(&oa_active_, active, __ATOMIC_RELEASE); }
  bool oa_active() const { return __atomic_load_n(&oa_active_, __ATOMIC_ACQUIRE); }

  bool engine_in_use(Engine engine) const;
  const EngineMemory& engine_memory(Engine engine) const { return engines_mem_[static_cast<uint32_t>(engine) % kEngineCount]; }
  uint64_t pipe_control_scratch() const { return pc_scratch_ggtt_; }   // 10.2: the PIPE_CONTROL workaround target (GGTT)
  uint32_t directory_base() const;                                     // RING_PP_DIR_BASE (0 without the per-process GTT)
  uint64_t context_image_ggtt() const { return context_ggtt_; }
  uint64_t context_image_size() const { return context_.size(); }
  ByteView context_image_view() const { return context_.view(); }     // the default image's CPU view (LLC: no flush needed, 9.4)
  bool default_context_ready() const { return __atomic_load_n(&default_ready_, __ATOMIC_ACQUIRE); }
  void set_default_context_ready(bool ready) { __atomic_store_n(&default_ready_, ready, __ATOMIC_RELEASE); }
  uint8_t engine_mask() const;                                         // bit n = Engine n in use
  const SetupReport& setup_report() const { return setup_report_; }
  uint32_t verify_mismatches() const { return verify_mismatches_; }
  const intel_mem::StolenLayout& stolen() const;

  const Identity& identity() const { return identity_; }
  intel_mem::IntelMemUncore& uncore() { return uncore_; }
  IntelGen6Interrupts& interrupts() { return interrupts_; }
  IntelGen6Rps& rps() { return rps_; }
  IntelGen6Engines& engines() { return engines_; }
  intel_mem::IntelMemRc6& rc6() { return rc6_; }
  intel_mem::IntelMemGgtt* ggtt() { return ggtt_.get(); }
  intel_mem::IntelMemFences& fences() { return fences_; }

  // IIntelMemGtHooks.
  [[nodiscard]] intel_mem::MemStatus load_firmware(bool resume) override;
  [[nodiscard]] intel_mem::MemStatus start_engines(bool resume) override;
  [[nodiscard]] intel_mem::MemStatus apply_workarounds(bool resume) override;
  [[nodiscard]] intel_mem::MemStatus create_golden_contexts() override;
  void stop_engines() override;
  void unload_firmware() override;

 private:
  static intel_mem::IntelMemForcewake::Config forcewake_config(const Identity& identity);
  static InterruptOptions interrupt_options(const Identity& identity, const GtOptions& options);
  [[nodiscard]] intel_mem::MemStatus allocate_engine_memory();
  [[nodiscard]] intel_mem::MemStatus bind_buffer(const driver::DmaBuffer& buffer, intel_mem::CacheLevel cache, bool mappable, uint64_t* address);
  [[nodiscard]] intel_mem::MemStatus start_rings();
  [[nodiscard]] intel_mem::MemStatus power_up_after_engines();
  void stop_rings();
  void mark_lost();
  [[nodiscard]] intel_mem::MemStatus bind_locked(ArrayView<const uint64_t> pages, uint64_t physical, uint64_t bytes, intel_mem::CacheLevel cache,
                                                 const intel_mem::GgttPlacement& placement, uint64_t* address);

  Identity identity_;
  intel_mem::IntelMemDevice device_;
  GtPlatform platform_;
  GtOptions options_;
  intel_mem::IntelMemForcewake forcewake_;
  intel_mem::IntelMemUncore uncore_;
  intel_mem::IntelMemTlb tlb_;
  intel_mem::IntelMemFences fences_;
  intel_mem::IntelMemPcode mem_pcode_;
  IntelGen6Pcode pcode_;
  intel_mem::IntelMemRc6 rc6_;
  intel_mem::IntelMemRps ring_table_;   // only for the ring-frequency table of 15.3
  IntelGen6Setup setup_;
  IntelGen6Engines engines_;
  IntelGen6Interrupts interrupts_;
  IntelGen6Rps rps_;
  IntelGen6Reset reset_;
  UniquePointer<intel_mem::IntelMemGgtt> ggtt_;
  UniquePointer<intel_mem::IntelMemAliasingPpgtt> aliasing_;
  UniquePointer<intel_mem::IntelMemGt> gt_;

  driver::DmaBuffer scratch_;     // the GGTT scratch page (7.2 step 1)
  driver::DmaBuffer pc_scratch_;  // the PIPE_CONTROL workaround target (10.2)
  driver::DmaBuffer rings_[kEngineCount], status_[kEngineCount];
  driver::DmaBuffer context_;     // the default render context image (10.5)
  EngineMemory engines_mem_[kEngineCount];
  uint64_t pc_scratch_ggtt_ = 0, context_ggtt_ = 0;
  bool engine_memory_ready_ = false, rps_caps_ = false, rings_started_ = false;
  SetupReport setup_report_;
  uint32_t verify_mismatches_ = 0;
  ResetReport start_reset_;

  mutable kernel::Mutex life_;
  mutable kernel::Mutex memory_;
  uint8_t reload_mask_ = 0;
  bool context_lost_ = false;
  bool default_ready_ = false;   // atomics
  bool parked_ = false;          // life_
  bool oa_active_ = false;       // atomic
};

}  // namespace hardware::intel_gen6
