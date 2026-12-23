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

// One Gen8 GT from reset to "a batch can run" and back (docs/Hardware/Intel/Gen8Broadwell.md 7, 10.6, 15.1 to 15.4), independent of
// the PCI function (the instance maps the BARs and hands them in; tests hand in device models).
//
// initialize() runs section 7 through the memory-and-submission unit's IntelMemGt, whose order is the document's with this unit's
// hooks at their places:
//   step 2      forcewake requests cleared, the uncore started (Cherryview GTFIFOCTL), every well held       IntelMemGt
//   step 4      stolen memory (GMCH control, BDSM, GEN6_STOLEN_RESERVED)                                     IntelMemGt
//   step 3      the GGTT: every entry on the scratch page except the firmware framebuffer, the PAT             IntelMemGt
//   step 5      the full GT reset                                                                          IntelMemGt
//   (8)         no firmware on Gen8                                                                        load_firmware: Ok
//   steps 6-9   start_engines: topology (5.9), the GT hardware setup of step 7 (16.2), the interrupt banks of 14.3 (step 8), and
//               for each engine its status page, the render engine's indirect-context batch (10.7) and execlist mode (10.2)
//   step 9.3    apply_workarounds: an engine whose RING_ESR was not 0 after the enable is reset and enabled again ("failure checks")
//   step 10     create_golden_contexts: the default image of each engine (10.6) and the engine's kernel context built from it; on the
//               render engine the 16.1 registers are read back from the kernel context (MI_STORE_REGISTER_MEM) and checked
//   steps 11-12 after IntelMemGt: the RPS limits, RC6 (15.1), RPS enabled (15.2); step 13 the wells released (IntelMemGt)
// A failing step undoes everything before it (IntelMemGt's undo, then the engines' memory freed); failed_step() names it.
//
// Default image recording (10.6, F7). For each engine: a context A built fresh (restore inhibit) runs one request whose privileged
// GGTT batch, on the render engine, loads the 16.1 registers (barrier, LRI, NOOP, barrier) and chains with MI_BATCH_BUFFER_START into
// the golden state batch (relocated to its GGTT address, padded, MI_BATCH_BUFFER_END; GoldenState "Rules for using it"); on the other
// engines the batch is a bare MI_BATCH_BUFFER_END. A second fresh context B then runs an empty request, so that A is switched out and
// saved; A's image from page 1 on is copied (IntelMemGoldenContext). A and B are freed. Each wait is bounded by
// default_context_timeout_us (7 "failure checks": a few hundred milliseconds).
//
// Interrupts: fast_interrupt() is the fast routine (DriverArchitecture.md 3.11: registers and atomics only); service() is the deferred
// half (CSB processing per engine, the frequency-scaling events, an engine reset for a command streamer error). Every wait calls
// service() itself, which polls the banks when no interrupt was delivered, so the GT works with and without an interrupt line and with
// and without a thread.
//
// suspend() (15.3): every engine waited idle, then RPS and RC6 off, and IntelMemGt::suspend (interrupts reset, engines stopped, wells
// released and the requests cleared). resume(): IntelMemGt::resume (forcewake, GGTT rewritten from its shadow, PAT, reset, engines and
// step 7 again), RC6 and RPS again; every context gets force restore on its next submission.
//
// Threading: initialize, stop, suspend and resume are called by one thread (the instance). submit()/wait() may be called from several
// threads (the schedulers lock themselves); fast_interrupt() from any core at any time.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacySideband.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Access.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8I915.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Interrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Objects.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Rc6.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Reset.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Rps.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Topology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemContext.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPcode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemTlb.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_gen8 {

struct Gen8GtPlatform {
  driver::IRegisterSpace* registers = nullptr;   // BAR 0's register half (MMIO offset 0 at offset 0)
  driver::IRegisterSpace* gtt = nullptr;         // BAR 0 + 8 MiB: the GGTT entries
  driver::IRegisterSpace* config = nullptr;      // the function's configuration space (GMCH control 0x50, BDSM 0x5c)
  driver::ITimeSource* time = nullptr;
  allocators::IAllocator* allocator = nullptr;
  uint64_t aperture_bytes = 0;                   // the length of BAR 2 (the mappable part of the GGTT)
  bool virtualized = false;                      // assigned to a virtual machine: stolen memory not used (4.1)
  // Cherryview: the IOSF sideband (6.5), shared with the display; null: the GT uses one of its own over `registers`.
  intel_display_legacy::Sideband* sideband = nullptr;
};

struct Gen8GtOptions {
  uint32_t kernel_ring_bytes = 16 * 1024;
  uint64_t preserve_start = 0, preserve_bytes = 0;   // the firmware framebuffer's GGTT range, kept (7 step 3)
  uint64_t default_context_timeout_us = 500'000;     // 7 "failure checks"
  bool standalone_interrupts = true;                 // false: a display object owns the master register (14.4)
};

// Which part of the bring-up failed.
enum class Gen8GtFailure : uint8_t {
  None,
  OutOfMemory,      // the scratch page or the GT's own objects
  BringUp,          // a step of IntelMemGt (mem_step() names it)
  FrequencyLimits,  // 15.2 step 1
  Rc6,              // 15.1
  Rps,              // 15.2 enable
};

class IntelGen8Gt final : private intel_mem::IIntelMemGtHooks, private IGen8ContextRebuild {
 public:
  static constexpr uint64_t kPollUs = 100;
  static constexpr uint32_t kBatchPages = 4;   // empty batch, WA read-back, WA prefix, golden state
  static constexpr uint32_t kReadbackOffset = 0x800;   // in the read-back page: the values the SRMs store

  // Null when memory runs out or a platform part is missing. Touches no register except, on Broadwell, HSW_EDRAM_CAP (5.9, outside
  // every forcewake range) for the memory-and-submission unit's device description.
  static UniquePointer<IntelGen8Gt> create(const Gen8DeviceInfo& device, uint8_t revision, const Gen8GtPlatform& platform,
                                           const Gen8GtOptions& options);
  IntelGen8Gt(const Gen8DeviceInfo& device, const intel_mem::IntelMemDevice& mem_device, const Gen8GtPlatform& platform,
              const Gen8GtOptions& options);
  ~IntelGen8Gt();
  IntelGen8Gt(const IntelGen8Gt&) = delete;
  IntelGen8Gt& operator=(const IntelGen8Gt&) = delete;

  // Section 7. Busy when running. On failure nothing is left enabled or allocated; failure() / mem_step() / failed_status() say why.
  [[nodiscard]] MemStatus initialize();
  // Everything off and freed. NotReady when not running.
  [[nodiscard]] MemStatus stop();
  // 15.3. suspend(): Timeout if an engine does not become idle (nothing is changed then); resume(): on failure the GT is stopped.
  [[nodiscard]] MemStatus suspend();
  [[nodiscard]] MemStatus resume();

  bool running() const { return __atomic_load_n(&running_, __ATOMIC_ACQUIRE); }
  Gen8GtFailure failure() const { return failure_; }
  intel_mem::GtStep mem_step() const { return gt_.failed_step(); }
  MemStatus failed_status() const { return failed_status_; }

  // The fast interrupt routine: true if the interrupt was this GT's (standalone mode; under a display the display calls
  // interrupts().gt_interrupt()). Signals nothing itself: the caller hands the rest to its deferred work, which calls service().
  bool fast_interrupt();
  // The deferred half (thread or wait loop): bank work, CSBs, PM events, engine resets for command streamer errors. With `poll`, the banks
  // are read here first (no interrupt line, or a wait that must not depend on one).
  [[nodiscard]] MemStatus service(bool poll);

  // Submission for the layers above (G7 and the tests): a request in `context`'s ring with a batch, its fence.
  [[nodiscard]] MemStatus submit(IntelGen8Context& context, const Gen8Submission& submission, Gen8Fence* fence);
  // Waits for a fence (service(true) between looks). Timeout after `timeout_us`; Invalid if a reset cancelled the request.
  [[nodiscard]] MemStatus wait(Gen8Engine engine, const Gen8Fence& fence, uint64_t timeout_us);
  // A context of `engine` from the engine's default image, in the GT's kernel address space unless `vm` is given. Null when memory runs
  // out or the GT is not running. The GT keeps a pointer to it (for a reset rebuild) until it is destroyed through destroy_context().
  UniquePointer<IntelGen8Context> create_context(Gen8Engine engine, IntelGen8AddressSpace* vm = nullptr, uint32_t ring_bytes = 16 * 1024);
  void destroy_context(UniquePointer<IntelGen8Context>& context);
  // One periodic hang check of every engine (15.4) and the reset of those found hung. `*hung` gets them.
  [[nodiscard]] MemStatus heartbeat(Gen8EngineMask* hung);

  // What the bring-up found and built.
  const Gen8DeviceInfo& device() const { return device_; }
  const intel_mem::IntelMemDevice& mem_device() const { return mem_device_; }
  const Gen8Topology& topology() const { return topology_; }
  const intel_mem::StolenLayout& stolen() const { return gt_.stolen(); }
  Gen8EngineMask engines() const { return engines_mask_; }
  // The i915 facts of the running GT (section 17): its topology, the engines it brought up, the usable stolen memory as a kernel-private
  // region, and the system memory the caller gives. NotReady while the GT is not running; BadArgument as make_gen8_i915_facts.
  [[nodiscard]] MemStatus i915_facts(uint64_t system_memory_bytes, uint64_t system_memory_free, intel_mem::I915DeviceFacts* out) const;
  bool rc6_enabled() const { return rc6_on_; }
  bool rps_enabled() const { return rps_on_; }
  bool engine_reset_at_start(Gen8Engine engine) const;   // 9.3's ESR check found an error and the engine was reset
  ConstByteView default_image(Gen8Engine engine) const;   // empty before step 10 or for an engine the device lacks
  IntelGen8Context* kernel_context(Gen8Engine engine);
  IntelGen8Scheduler* scheduler(Gen8Engine engine);
  uint64_t engine_status_page(Gen8Engine engine) const;   // the GGTT address of the engine's status page
  uint64_t batch_ggtt(uint32_t page) const { return batches_.ggtt() + uint64_t{page} * 4096; }
  intel_mem::IntelMemUncore& uncore() { return uncore_; }
  intel_mem::IntelMemGgtt& ggtt() { return *ggtt_; }
  IntelGen8Interrupts& interrupts() { return interrupts_; }
  IntelGen8Rps* rps() { return rps_.has_value() ? &rps_.value() : nullptr; }
  IntelGen8Rc6* rc6() { return rc6_.has_value() ? &rc6_.value() : nullptr; }
  IntelGen8Recovery* recovery() { return recovery_.has_value() ? &recovery_.value() : nullptr; }
  IntelGen8AddressSpace* kernel_vm() { return kernel_vm_.has_value() ? &kernel_vm_.value() : nullptr; }

 private:
  struct Engine {
    bool present = false;
    Gen8GgttBuffer hwsp;                       // 4 KiB engine status page (step 9.1)
    Gen8GgttBuffer wa_batch;                   // render: the indirect-context batch (step 9.2)
    uint32_t wa_bytes = 0;
    Optional<intel_mem::IntelMemExeclistEngine> execlists;
    Optional<IntelGen8Scheduler> scheduler;
    Optional<intel_mem::IntelMemGoldenContext> golden;
    UniquePointer<IntelGen8Context> kernel;
    bool needs_reset = false;                  // ESR was not 0 after the last enable
    bool reset_at_start = false;
  };

  // IIntelMemGtHooks.
  [[nodiscard]] MemStatus load_firmware(bool resume) override;
  [[nodiscard]] MemStatus start_engines(bool resume) override;
  [[nodiscard]] MemStatus apply_workarounds(bool resume) override;
  [[nodiscard]] MemStatus create_golden_contexts() override;
  void stop_engines() override;
  void unload_firmware() override;
  // IGen8ContextRebuild.
  [[nodiscard]] MemStatus rebuild(Gen8SchedContext& context) override;

  [[nodiscard]] MemStatus prepare_engine(Gen8Engine engine);
  [[nodiscard]] MemStatus enable_engine(Gen8Engine engine);
  [[nodiscard]] MemStatus write_batches();
  [[nodiscard]] MemStatus record_default_image(Gen8Engine engine);
  [[nodiscard]] MemStatus start_kernel_context(Gen8Engine engine);
  [[nodiscard]] MemStatus check_context_workarounds();
  [[nodiscard]] MemStatus power_on();
  [[nodiscard]] MemStatus wait_idle(uint64_t timeout_us);
  void power_off();
  void note_busy();
  [[nodiscard]] MemStatus reset_engines(Gen8EngineMask engines);
  [[nodiscard]] MemStatus service_locked(bool poll);
  void note_idle_if_done();
  [[nodiscard]] MemStatus wait_engine_idle(Gen8Engine engine, uint64_t timeout_us);
  [[nodiscard]] MemStatus run_kernel_request(Gen8Engine engine, uint64_t batch);
  intel_mem::IntelMemGtParts gt_parts();
  void release_engines();
  void forget_context(IntelGen8Context* context);
  [[nodiscard]] MemStatus fail(Gen8GtFailure failure, MemStatus status);
  [[nodiscard]] bool register_context(IntelGen8Context* context);
  Engine& slot(Gen8Engine engine) { return engines_[static_cast<uint32_t>(engine)]; }

  const Gen8DeviceInfo& device_;
  intel_mem::IntelMemDevice mem_device_;
  Gen8GtPlatform platform_;
  Gen8GtOptions options_;
  intel_mem::IntelMemForcewake forcewake_;
  intel_mem::IntelMemUncore uncore_;
  intel_mem::IntelMemTlb tlb_;
  UniquePointer<intel_mem::IntelMemGgtt> ggtt_;
  intel_mem::IntelMemReset reset_;
  intel_mem::IntelMemPcode pcode_;
  Optional<intel_display_legacy::Sideband> own_sideband_;
  Optional<IntelGen8Sideband> sideband_;
  IntelGen8Interrupts interrupts_;
  intel_mem::IntelMemGt gt_;
  Optional<IntelGen8AddressSpace> kernel_vm_;   // the PPGTT of the kernel contexts (all scratch)
  Optional<IntelGen8Rps> rps_;
  Optional<IntelGen8Rc6> rc6_;
  Optional<IntelGen8Recovery> recovery_;
  driver::DmaBuffer scratch_;
  Gen8GgttBuffer batches_;
  Engine engines_[kGen8EngineCount];
  // Every context a reset may have to rebuild. A short list under a mutex: the Concurrent* containers need the CPU object, which a unit
  // does not get; it is touched only when a context is created or destroyed and by a reset.
  kernel::Mutex service_mutex_;            // one service() / heartbeat reset / RC6-RPS busy transition at a time
  mutable kernel::Mutex contexts_mutex_;
  List<IntelGen8Context*> contexts_;
  Gen8Topology topology_;
  Gen8EngineMask engines_mask_ = 0;
  Gen8GtFailure failure_ = Gen8GtFailure::None;
  MemStatus failed_status_ = MemStatus::Ok;
  bool running_ = false;
  bool rc6_on_ = false, rps_on_ = false;
  bool interrupts_on_ = false;
  bool suspended_ = false;
  uint8_t busy_ = 0;   // atomic: some engine has work (RC6 / RPS idle tracking)
};

}  // namespace hardware::intel_gen8
