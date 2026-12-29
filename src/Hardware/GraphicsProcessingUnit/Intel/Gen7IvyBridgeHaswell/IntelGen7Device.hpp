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

// One Gen7 GT assembled from the unit's parts and brought up in the order of docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 7:
//
//   step 1   bus resources (probe_resources: BAR sizes, GMCH control, BSM, the stolen layout, Haswell's eDRAM)
//   step 2   forcewake reset and the GT FIFO (MemoryAndSubmission's IntelMemGt), FPGA_DBG / CLAIM_ER cleared (IntelGen7Unclaimed)
//   step 3   every well held (IntelMemGt) until step 12
//   step 5   GGTT with the scratch page (IntelMemGt)
//   step 4   the engines sanitized: every ring stopped, then a full GDRST reset (IntelGen7Reset). IntelMemGt runs its GGTT step first
//            and calls the family unit at its own step 8 position; the reset touches no GGTT entry, so the order makes no difference.
//   steps 6 to 9  through IntelGen7GtHooks: clock gating, GT setup, PPGTT enable and the aliasing PPGTT, the rings, the engine
//            workarounds. On the first start the GT's own GGTT objects are made here (the scratch page, the four status pages and
//            rings, the residual-clear batch), and with them the parts that need their addresses (commands, requests, completion,
//            the default context, the hang tracker).
//   step 10  interrupts (IntelGen7Interrupts, its own tree until the display is attached: attach_display())
//   step 11  the default render context (IntelGen7DefaultContext, recorded on the render ring through run())
//   step 12  forcewake released (IntelMemGt), then RC6, RPS and the ring/IA table (IntelGen7Power); the software counters (IntelGen7Pmu).
//
// A failing step leaves the hardware as quiet as it was found (IntelMemGt undoes the engines and the interrupts; a failed power-up
// undoes RC6); the object is then only good for destruction (initialize() is made once).
//
// Afterwards the device offers: submit() (request construction, address-space and context switches, the residual clear between two
// user contexts, the breadcrumb, hang tracking), wait(), the interrupt routine and its thread half, the periodic tick (heartbeat and
// hang recovery, the 5 ms counter sample, parking), and suspend() / resume() (section 18 item 20: idle, the render engine on the
// default context, power down, Bay Trail S0ix; on resume steps 2 to 10 and 12 and the fence registers).
//
// Threading: submit(), wait() and tick() may be called from any thread; one submission mutex covers the rings, the request tracker and
// the hang recovery. interrupt() runs in the interrupt routine (try_ accesses only); service() is its thread half. initialize(),
// shutdown(), suspend() and resume() are called by the owner, one at a time, with no submission running.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacySideband.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Access.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Completion.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7DefaultContext.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Hang.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Interrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Parity.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Pcode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Pmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Power.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Ppgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Requests.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Resources.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7S0ix.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Serialized.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Stolen.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemFence.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPcode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRing.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemTlb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_gen7 {

// What the device is built on (the instance maps and owns these).
struct Gen7DevicePlatform {
  driver::IRegisterSpace* registers = nullptr;   // BAR 0, the register half (0 to 0x1fffff)
  driver::IRegisterSpace* gtt = nullptr;         // BAR 0, the GGTT entries (0x200000 to 0x3fffff)
  driver::IRegisterSpace* config = nullptr;      // the function's configuration space (IntelGen7PciConfig)
  driver::ITimeSource* time = nullptr;
  allocators::IAllocator* allocator = nullptr;
  bool virtualized = false;                      // assigned to a virtual machine: stolen memory is not used
  uint32_t cpu_max_mhz = 0;                      // the IA column of the ring/IA table (Ivy Bridge needs it; 0: table skipped)
  GtSetupOptions gt_options;                     // section 7 step 7 (bit-6 swizzling, decided by the display side)
};

// The display's half of the shared interrupt (IntelGen7Display). Runs in the thread half (service()), never in the interrupt routine:
// DisplayLegacy's handler waits for the serialized BAR (section 16's concurrent-MMIO quirk), which the routine must not do.
class IIntelGen7DisplayHandler {
 public:
  // DisplayLegacy's whole handler (section 14's order); it calls IntelGen7Interrupts::gt_interrupt() at the GT step. True if the
  // display or the GT had an event.
  virtual bool display_interrupt() = 0;

 protected:
  IIntelGen7DisplayHandler() = default;
  ~IIntelGen7DisplayHandler() = default;
};

// The step a start failed at (status()).
enum class Gen7DeviceStep : uint8_t {
  None,
  Arguments,       // the platform is incomplete
  Resources,       // step 1
  Unclaimed,       // step 2: FPGA_DBG / CLAIM_ER
  Parts,           // the parts could not be made (memory)
  Gt,              // steps 2 to 11 (IntelMemGt names the inner step: gt_step())
  Stolen,          // the stolen allocator / the Bay Trail power context
  Power,           // step 12
  Running,
};
const char* gen7_device_step_name(Gen7DeviceStep step);

// One submission (section 10 "Submitting").
struct Gen7Submit {
  Engine engine = Engine::Render;
  ArrayView<const Gen7Batch> batches;        // may be empty
  const IntelGen7Ppgtt* space = nullptr;     // the request's address space; null: the aliasing PPGTT
  uint32_t context_image = 0;                // render: the context's image (0: the kernel's default context)
  bool context_image_valid = true;           // false: never used yet (restore inhibit on the first switch)
  uint64_t* l3_generation = nullptr;         // render: the remap generation the context has loaded (updated); null: none
  bool sol_reset = false;                    // render
  Gen7ContextHangState* hang = nullptr;      // the context's hang accounting (null: the kernel's own request, never blamed)
  uint32_t report_batch = 0, report_batch_bytes = 0;   // the batch a hang report copies
};

class IntelGen7Device final : private intel_mem::IIntelMemGtHooks,
                              private IIntelGen7GtStages,
                              private IIntelGen7GgttObjects,
                              private IIntelGen7RenderRing,
                              private IIntelGen7ResetHooks,
                              private IIntelGen7HangHooks,
                              private IIntelGen7RpsEvents {
 public:
  static constexpr uint32_t kMaxObjects = 64;                 // GGTT objects of the GT itself
  static constexpr uint64_t kRunTimeoutUs = 1'000'000;        // the default context recording, the suspend switch
  static constexpr uint64_t kIdleTimeoutUs = 2'000'000;       // suspend: the engines finish their work
  static constexpr uint64_t kParkAfterUs = 10'000;            // no request for this long: the GT is parked (RPS idle, RC6 deepest)

  IntelGen7Device(const Gen7Variant& variant, const Gen7DevicePlatform& platform);
  ~IntelGen7Device();
  IntelGen7Device(const IntelGen7Device&) = delete;
  IntelGen7Device& operator=(const IntelGen7Device&) = delete;

  // Section 7. Busy when already made once (successfully or not); see failed_step() / gt_step() / failed_status() on failure.
  [[nodiscard]] intel_mem::MemStatus initialize();
  // RPS, RC6 and the counters off, the engines stopped, the interrupts reset. Idempotent.
  void shutdown();
  [[nodiscard]] intel_mem::MemStatus suspend();
  // NotReady unless suspended. On failure the device is lost (running() false).
  [[nodiscard]] intel_mem::MemStatus resume();

  bool running() const { return __atomic_load_n(&running_, __ATOMIC_ACQUIRE); }
  bool suspended() const { return suspended_; }
  Gen7DeviceStep failed_step() const { return failed_step_; }
  intel_mem::GtStep gt_step() const { return mem_gt_.has_value() ? mem_gt_.value().failed_step() : intel_mem::GtStep::None; }
  intel_mem::MemStatus failed_status() const { return failed_status_; }

  // Submits a request. BadArgument for an engine the chip lacks or a context field off the render engine; NotReady when not running;
  // Busy when the context is banned; NoSpace when the ring or the tracker is full (wait for earlier requests and retry); Dead when the
  // device is lost. `*fence` is the request's completion fence on its engine.
  [[nodiscard]] intel_mem::MemStatus submit(const Gen7Submit& request, uint64_t* fence);
  [[nodiscard]] driver::FenceStatus wait(Engine engine, uint64_t fence, uint64_t timeout_us);
  [[nodiscard]] bool finished(Engine engine, uint64_t fence) const;

  // The interrupt routine (try_ accesses only): true if the device raised it (the caller then signals service()).
  [[nodiscard]] bool interrupt();
  // The thread half: waiters woken, the L3 parity procedure, the RPS work.
  void service();
  // The periodic work (every IntelGen7Pmu::kPeriodNs): the counter sample, heartbeats and hang recovery, parking.
  void tick();

  // For the layers on top and for tests (valid while running; null otherwise).
  const Gen7Variant& variant() const { return variant_; }
  const Gen7Resources& resources() const { return resources_; }
  const intel_mem::StolenLayout* stolen() const { return mem_gt_.has_value() ? &mem_gt_.value().stolen() : nullptr; }
  intel_mem::IntelMemGgtt& ggtt() { return ggtt_; }
  intel_mem::IntelMemForcewake& forcewake() { return forcewake_; }
  IntelGen7SerializedBar& bar() { return bar_; }
  IntelGen7Ppgtt* aliasing_ppgtt() { return ppgtt_.has_value() ? &ppgtt_.value() : nullptr; }
  IntelGen7Interrupts* interrupts() { return interrupts_.has_value() ? &interrupts_.value() : nullptr; }
  IntelGen7Completion* completion() { return completion_.has_value() ? &completion_.value() : nullptr; }
  IntelGen7DefaultContext* default_context() { return default_context_.has_value() ? &default_context_.value() : nullptr; }
  IntelGen7Hang* hang() { return hang_.has_value() ? &hang_.value() : nullptr; }
  IntelGen7Power* power() { return power_.has_value() ? &power_.value() : nullptr; }
  IntelGen7Pmu* pmu() { return pmu_.has_value() ? &pmu_.value() : nullptr; }
  IntelGen7Rps* rps() { return rps_.has_value() ? &rps_.value() : nullptr; }
  IntelGen7L3Remap* l3_remap() { return remap_.has_value() ? &remap_.value() : nullptr; }
  IntelGen7Stolen& stolen_allocator() { return stolen_; }
  const IntelGen7GtHooks* gt_hooks() const { return gt_hooks_.has_value() ? &gt_hooks_.value() : nullptr; }
  uint32_t status_page_ggtt(Engine engine) const { return memory_.status_page[static_cast<uint32_t>(engine) & 3u]; }
  uint32_t ring_ggtt(Engine engine) const { return memory_.ring[static_cast<uint32_t>(engine) & 3u]; }
  uint32_t scratch_ggtt() const { return scratch_.ggtt; }
  uint32_t residual_clear_ggtt() const { return residual_.ggtt; }
  uint64_t power_context() const { return power_context_; }
  bool parked() const { return parked_; }
  uint32_t objects_in_use() const;
  // The L3 parity errors the thread half found (each added to the remap table).
  uint32_t parity_errors() const { return __atomic_load_n(&parity_errors_, __ATOMIC_ACQUIRE); }

  // The display (status file H1). attach_display(): after DisplayLegacy installed its interrupts, the tree is handed to it and its
  // handler runs from service(); interrupt() then claims the device's own vector without a register access. detach_display(): the
  // handler is taken away (waits for a call in progress); the tree stays the display's until release_display_tree(), called after
  // DisplayLegacy uninstalled its interrupts (DEIER = 0), which clears the display sets and turns the master on again. In between the
  // thread half runs the GT step alone. release_display_tree() also restores the GT's tree when it never left (a failed display
  // bring-up may have written DEIER = 0). NotReady when not running; Busy when a handler is attached (attach: already; release: still).
  [[nodiscard]] intel_mem::MemStatus attach_display(IIntelGen7DisplayHandler& handler);
  void detach_display();
  [[nodiscard]] intel_mem::MemStatus release_display_tree();
  bool display_attached() const;
  // A scan-out buffer (section 9, 12): `bytes` rounded up to pages, bound in the mappable GGTT at `alignment` (a power of two of at least
  // a page) with the scan-out cache level of the chip, the zeroed pages cleaned to memory (the display does not snoop). `*bus` is the
  // buffer's bus address. Ok, BadArgument, OutOfMemory or NoSpace; release with release_object().
  [[nodiscard]] intel_mem::MemStatus allocate_scanout(uint32_t bytes, uint64_t alignment, Gen7GgttObject* out, uint64_t* bus);

  // The GGTT objects of the GT (IIntelGen7GgttObjects), public for the layers on top (context images, batch buffers).
  [[nodiscard]] intel_mem::MemStatus allocate_object(uint32_t bytes, Gen7Usage usage, Gen7GgttObject* out) { return allocate(bytes, usage, out); }
  void release_object(const Gen7GgttObject& object) { release(object); }

 private:
  struct Object {
    driver::DmaBuffer memory;
    uint32_t ggtt = 0;
    uint32_t bytes = 0;   // the mapped size (pages)
    bool used = false;
  };
  // What one engine has in its ring, oldest first (fence and the ring offset after it), for the ring's HEAD.
  struct EngineQueue {
    uint64_t fence[kMaxTrackedRequests] = {};
    uint32_t end[kMaxTrackedRequests] = {};
    uint32_t first = 0, count = 0;
    const IntelGen7Ppgtt* space = nullptr;   // the address space the engine has loaded (null: unknown, load the next one)
    uint64_t space_generation = 0;
    uint64_t last_fence = 0;
  };

  // IIntelMemGtHooks.
  [[nodiscard]] intel_mem::MemStatus load_firmware(bool resume) override;
  [[nodiscard]] intel_mem::MemStatus start_engines(bool resume) override;
  [[nodiscard]] intel_mem::MemStatus apply_workarounds(bool resume) override;
  [[nodiscard]] intel_mem::MemStatus create_golden_contexts() override;
  void stop_engines() override;
  void unload_firmware() override {}
  // IIntelGen7GtStages.
  [[nodiscard]] intel_mem::MemStatus enable_interrupts() override;
  void disable_interrupts() override;
  [[nodiscard]] intel_mem::MemStatus create_default_context() override;
  // IIntelGen7GgttObjects.
  [[nodiscard]] intel_mem::MemStatus allocate(uint32_t bytes, Gen7Usage usage, Gen7GgttObject* out) override;
  void release(const Gen7GgttObject& object) override;
  // IIntelGen7RenderRing.
  [[nodiscard]] intel_mem::MemStatus run(ArrayView<const uint32_t> commands) override;
  // IIntelGen7ResetHooks.
  [[nodiscard]] intel_mem::MemStatus reinit_gt() override;
  [[nodiscard]] intel_mem::MemStatus bring_up_engine(Engine engine, uint32_t head) override;
  [[nodiscard]] intel_mem::MemStatus restore_fences() override;
  [[nodiscard]] intel_mem::MemStatus restore_l3_remap() override;
  [[nodiscard]] intel_mem::MemStatus restore_interrupts() override;
  [[nodiscard]] intel_mem::MemStatus power_up() override;
  void force_context_reload() override { force_reload_ = true; }
  // IIntelGen7HangHooks.
  intel_mem::IntelMemRing* ring(Engine engine) override;
  [[nodiscard]] intel_mem::MemStatus submit_heartbeat(Engine engine, Gen7TrackedRequest* out) override;
  [[nodiscard]] bool copy_gpu_memory(uint32_t ggtt, uint32_t bytes, ByteBuffer& out) override;
  // IIntelGen7RpsEvents.
  void set_rps_events(uint16_t events) override;

  [[nodiscard]] intel_mem::MemStatus fail(Gen7DeviceStep step, intel_mem::MemStatus status);
  [[nodiscard]] intel_mem::MemStatus make_parts();
  [[nodiscard]] intel_mem::MemStatus make_engine_memory();
  [[nodiscard]] intel_mem::MemStatus bind_object(const Object& object, Gen7Usage usage);
  [[nodiscard]] intel_mem::MemStatus allocate_placed(uint32_t bytes, Gen7Usage usage, const intel_mem::GgttPlacement& placement,
                                                     Gen7GgttObject* out, uint64_t* bus);
  // With submit_mutex_ held. `track`: hand the request to the hang tracker (the heartbeat hook leaves that to its caller).
  [[nodiscard]] intel_mem::MemStatus submit_locked(const Gen7Submit& request, bool track, uint64_t* fence, Gen7RequestSpan* span);
  [[nodiscard]] intel_mem::MemStatus write_tail(Engine engine);
  void retire_locked(Engine engine);
  void queue_push(Engine engine, uint64_t fence, uint32_t end);
  [[nodiscard]] intel_mem::MemStatus wait_idle(uint64_t timeout_us);
  [[nodiscard]] intel_mem::MemStatus switch_to_default_context();
  void reset_engine_state();
  void unpark_locked();
  EngineQueue& queue(Engine engine) { return queues_[static_cast<uint32_t>(engine) & 3u]; }
  bool valid_engine(Engine engine) const { return static_cast<uint32_t>(engine) < kEngineCount && has_engine(variant_, engine); }

  // Read-mostly configuration.
  Gen7Variant variant_;
  Gen7DevicePlatform platform_;
  driver::ITimeSource& time_;
  allocators::IAllocator& allocator_;
  Gen7Resources resources_;

  // Register access (made in the constructor).
  IntelGen7SerializedBar bar_;
  intel_mem::IntelMemForcewake forcewake_;
  intel_mem::IntelMemUncore uncore_;
  IntelGen7UncoreMmio mmio_;
  IntelGen7RawMmio raw_;   // the serialized BAR without forcewake: registers outside the wells, the counters
  intel_mem::IntelMemTlb tlb_;
  intel_mem::IntelMemGgtt ggtt_;
  intel_mem::IntelMemFences fences_;
  IntelGen7GgttDirectorySlots slots_;
  intel_mem::IntelMemPcode mailbox_;
  intel_display_legacy::Sideband sideband_transport_;
  IntelGen7Sideband sideband_;
  IntelGen7Unclaimed unclaimed_;
  IntelGen7SerializedIrqBar irq_bar_;
  IntelGen7Stolen stolen_;
  IntelGen7PpgttScratch ppgtt_scratch_;
  driver::DmaBuffer ggtt_scratch_page_;   // what every unused GGTT entry points at (section 7 step 5)

  // Made by initialize() once the chip's facts are known (the eDRAM flag changes cache values and the GT setup).
  Optional<IntelGen7Pcode> pcode_;
  Optional<IntelGen7Rps> rps_;
  Optional<IntelGen7Reset> reset_;
  Optional<IntelGen7Rings> rings_;
  Optional<IntelGen7Interrupts> interrupts_;
  Optional<IntelGen7L3Remap> remap_;
  Optional<IntelGen7S0ix> s0ix_;
  Optional<IntelGen7Ppgtt> ppgtt_;

  // The GT's GGTT objects (elements never move: Object addresses stay valid).
  mutable kernel::Mutex objects_mutex_;
  Object objects_[kMaxObjects];
  Gen7GgttObject scratch_, residual_;
  Gen7GgttObject status_objects_[kEngineCount], ring_objects_[kEngineCount];
  Gen7EngineMemory memory_;

  // Made at the first start_engines (they need the objects' addresses).
  Optional<IntelGen7StatusPageMemory> pages_;
  Optional<IntelGen7PipeControl> pipe_control_;
  Optional<IntelGen7Commands> commands_;
  Optional<IntelGen7Requests> requests_;
  Optional<IntelGen7Completion> completion_;
  Optional<IntelGen7GtHooks> gt_hooks_;
  Optional<IntelGen7DefaultContext> default_context_;
  Optional<IntelGen7Hang> hang_;
  intel_mem::IntelMemRing rings_mem_[kEngineCount];
  Gen7ResidualClear residual_clear_;

  // Made after the GT is up (step 12).
  uint64_t power_context_ = 0;
  Optional<IntelGen7Rc6> rc6_;
  Optional<IntelGen7Power> power_;
  Optional<IntelGen7Pmu> pmu_;

  // The display's handler (display_mutex_: the thread half holds it while the handler runs).
  mutable kernel::Mutex display_mutex_;
  IIntelGen7DisplayHandler* display_ = nullptr;

  // The submission path (submit_mutex_).
  alignas(kCacheLineBytes) kernel::Mutex submit_mutex_;
  EngineQueue queues_[kEngineCount];
  uint32_t current_image_ = 0;     // the render engine's current context image (0: unknown)
  bool force_reload_ = false;
  bool parked_ = false;
  uint64_t last_activity_us_ = 0;
  uint64_t last_tick_us_ = 0;

  // Life cycle.
  Optional<intel_mem::IntelMemGt> mem_gt_;
  bool made_ = false;
  bool running_ = false;   // atomic (read by the interrupt routine)
  bool suspended_ = false;
  bool lost_ = false;
  uint32_t parity_errors_ = 0;   // atomic
  Gen7DeviceStep failed_step_ = Gen7DeviceStep::None;
  intel_mem::MemStatus failed_status_ = intel_mem::MemStatus::Ok;
};

}  // namespace hardware::intel_gen7
