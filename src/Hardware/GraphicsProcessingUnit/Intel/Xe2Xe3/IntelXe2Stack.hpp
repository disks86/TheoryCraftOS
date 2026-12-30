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

// One Xe2/Xe3 device with what runs on it: IntelXe2Device (7.1) and the GuC submission backend IntelXe2Submission (10) with the
// migration VM of each GT that has a copy engine (9.8), joined as 7.1 and 7.2 need them. It is what the driver instance
// (IntelXe2Instance, M1) runs once it has mapped BAR 0, and what a test drives with device models.
//
// The backend needs the device's objects (identity, steering, the GuC's GGTT memory) and each GT's fuses, which exist only part-way
// through probe(); the first job it runs (the golden images, 7.2 step 19) comes before probe() returns. So the stack is the GTs'
// IXe2GtClient and builds the backend at the first call of a GT (the primary GT's golden recording), telling it then and at each later
// GT's first call what that GT has (set_gt_config: the fused engines, the indirect ring state of 10.5 for the GuC's interface version,
// mid-thread preemption); a GT's migration VM is built just before its create_migration (7.2 step 17).
//
// The backend's host (IXe2SubmissionHost) is the stack too: a GT's CT channel while its GuC exists, the GuC's submission interface
// version, the WOPCM floor, the workaround target of 16 for the GT, and request_gt_reset, which asks the GT for a reset on its worker
// (15.4, K4: IntelXe2Gt::request_reset).
//
// The SoC-level services (IntelXe2Services: the remapper, PMT telemetry, the device UID, MERT, the flash and the I2C controller with
// the AMC, 7.1 steps 17 and 21) are made once the device's probe() returned, in survivability mode too (15.6 says which run there), and
// given back before the device's removal. On a discrete part that runs, the allocator of its local memory (IntelXe2Vram over the usable
// part 9.1 probed, 7.1 step 16) is made with them; it is also what page offlining reserves corrupted pages in (14.5.6 step 6).
//
// The kernel's xe backend (IntelXe2XeBackend: objects, VMs, binds, exec queues; 9, 10, 17) is made with them on a part that runs,
// over the submission backend, the GuC TLB path of 9.4 (Xe2GucVmTlb), the local-memory allocators (on a small-BAR part split at the
// BAR into a CPU-visible allocator and the rest) and the primary GT's migration VM, which gets batch slots for its kernel jobs. It is
// the local-memory client of 15.3 unless the owner set another one. Clients inside the kernel (the 3D device, IntelXe2Graphics) and,
// with request R7, user processes use it; they are gone before stop().
//
// EU stall sampling (13.3) of the primary GT is made with them on a part that runs and has Xe-cores (IntelXe2EuStall over the device's
// register access, steering and wells and the GT's topology; the sample buffer is the opener's). A stream open at a suspend is closed
// there (the unit's registers do not survive it), and the stream object goes before the device's removal.
//
// Interrupts: handle_interrupt() is the line's routine (14.4, interrupt context); engine sources go to the backend, GuC sources to the
// GT (the device does that), MERT and I2C to the services; the others are counted here until their parts are wired (the status file,
// M1). Without a line the owner calls poll() (the device's interrupt registers, the CT channels, the backend's completions and the
// services' worker).
//
// Teardown order: the GTs first (they destroy the migration contexts through the backend and stop their GuCs), then the xe backend
// (its remaining exec queues killed, its page tables freed with nothing running), the submission backend and the migration VMs (release_memory, called by the device before it drops the GGTT memory the contexts live in), then the device's
// own objects.
//
// Threading: start, stop, suspend and resume one at a time from the owner; handle_interrupt from the interrupt line; poll and the
// backend's calls from any thread.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2EuStall.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Migrate.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Services.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Submission.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Vram.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2XeBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2XeFacts.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_xe2 {

struct Xe2StackParts {
  driver::IRegisterSpace* bar0 = nullptr;     // BAR 0 from its start, at least 16 MiB
  driver::ITimeSource* time = nullptr;
  allocators::IAllocator* allocator = nullptr;
  driver::IFirmwareSource* firmware = nullptr;
  intel_uc::IUcGgtt* uc_ggtt = nullptr;       // null: the device's own IntelXe2UcGgtt
  IXe2WedgeSink* wedge = nullptr;             // told after the stack recorded the wedge; may be null
  intel_uc::IUcLogSink* log_sink = nullptr;
  IXe2UserProcesses* processes = nullptr;     // the kernel xe backend's process side (null: kernel clients only, request R7)
};

struct Xe2StackOptions {
  Xe2DeviceOptions device;
  uint64_t job_timeout_us = kXe2JobTimeoutUs;
  bool worker = true;                         // start the backend's completion thread (false: completions only from poll and waits)
  // 15.3 runtime suspend: whether the platform lets the device enter D3cold, and the local memory in use below which it may (above
  // it the light path keeps memory). The threshold is Linux's default (see the status file).
  bool d3cold_allowed = false;
  uint64_t d3cold_vram_threshold_bytes = uint64_t{300} << 20;
  // The kernel's xe backend (IntelXe2XeBackend over the submission backend, 9 and 10) made once the device runs, and the batch slots
  // its kernel jobs (clears of new local memory, moves) take in the primary GT's migration VM (9.8).
  bool xe_backend = true;
  uint32_t migrate_batch_slots = 8;
};

// Which runtime-suspend path was taken (15.3): Light keeps memory and only the GuC and interrupts stop; D3cold evicted local memory
// first, so the platform may cut the power; Refused: the device was not running.
enum class Xe2RuntimePath : uint8_t { Refused, Light, D3cold };

// Interrupt sources that reached the stack and have no handler wired yet (M1 in the status file); MERT and I2C only while the services
// do not have the part.
struct Xe2StackCounters {
  uint32_t gsc_proxy = 0, kcr = 0, csc_heci = 0, display = 0, i2c = 0, system_controller = 0, mert = 0, gunit_misc = 0, unknown = 0;
  uint32_t wedges = 0, gt_reset_requests = 0, client_calls_without_backend = 0;
  uint32_t eviction_failures = 0, restore_failures = 0, runtime_light = 0, runtime_d3cold = 0;
  uint32_t eu_stall_streams_closed = 0;       // EU stall streams closed by a suspend (15.3, 13.3)
};

class IntelXe2Stack final : private IXe2GtClient, public IXe2SubmissionHost, private IXe2InterruptSink, private IXe2WedgeSink {
 public:
  IntelXe2Stack(const Xe2StackParts& parts, const Xe2StackOptions& options);
  ~IntelXe2Stack();
  IntelXe2Stack(const IntelXe2Stack&) = delete;
  IntelXe2Stack& operator=(const IntelXe2Stack&) = delete;

  // 7.1 with the backend. True when the device runs, or stopped in survivability mode (device().state() says which). False: nothing
  // is left (device, backend, VMs) and device().failed_step() says where it stopped; start() may be called again.
  [[nodiscard]] bool start(const Xe2PciInfo& pci);
  // Removal (7.1 in reverse, 15.5 at the end when the options ask for it). Safe in any state.
  void stop();
  // 15.3. suspend(): on a discrete part first step 4, every buffer of the local-memory client moved to system memory (the power goes
  // with system sleep); a failed eviction refuses the suspend and leaves the device running. Then the GTs, interrupts and the
  // services. The submission backend holds work back while the GuCs are down and resubmits after (IXe2GtClient). resume(lost):
  // the services, the device (after a power loss steps 1 to 3: pcode, the GGTT from its copies; IntelXe2Device::resume), then step
  // 6, the evicted buffers back into local memory (a failure there is counted: they stay valid in system memory). A resume the device
  // refuses leaves it suspended: the owner stops and starts the stack again (the re-probe).
  [[nodiscard]] bool suspend();
  [[nodiscard]] bool resume(bool lost_state);
  // Runtime suspend (15.3): D3cold when the options allow it and, on a discrete part, the local memory in use is below the threshold
  // and all of it could be evicted; otherwise the light path. The owner may cut the power only after D3cold. runtime_resume(lost) is
  // resume(lost) (the evicted buffers return only when they were evicted).
  [[nodiscard]] Xe2RuntimePath runtime_suspend();
  [[nodiscard]] bool runtime_resume(bool lost_state) { return resume(lost_state); }
  // The memory backend whose local-memory buffers 15.3 moves (null: none, nothing is evicted). Set while the device is not suspended.
  void set_local_memory_client(IXe2LocalMemoryClient* client) { __atomic_store_n(&memory_client_, client, __ATOMIC_RELEASE); }
  IXe2LocalMemoryClient* local_memory_client() const { return __atomic_load_n(&memory_client_, __ATOMIC_ACQUIRE); }
  // 15.3 after a wake: whether the device lost its state while suspended (D3cold). The device fills every GGTT entry (9.2: none is left
  // non-present), so entry 0 reading non-present, or all-ones (no answer), means the entries were lost. False when not suspended.
  bool state_lost();

  // The interrupt line's routine (14.4). False: not this device's.
  bool handle_interrupt();
  // Without an interrupt line: the device's interrupt registers, the GTs' workers, the CT channels and the backend's completions.
  void poll();

  IntelXe2Device& device() { return device_; }
  const IntelXe2Device& device() const { return device_; }
  // The backend once a GT has made it (during start()); null before and after stop().
  IntelXe2Submission* submission() { return __atomic_load_n(&submission_ptr_, __ATOMIC_ACQUIRE); }
  const IntelXe2Migrate* migrate(Gt gt) const;
  // The SoC-level services from start() on (also in survivability mode); null before and after stop().
  IntelXe2Services* services() { return __atomic_load_n(&services_ptr_, __ATOMIC_ACQUIRE); }
  // EU stall sampling of the primary GT (13.3) from start() on: null in survivability mode, on a GT without Xe-cores, and after stop().
  IntelXe2EuStall* eu_stall() { return __atomic_load_n(&eu_stall_ptr_, __ATOMIC_ACQUIRE); }
  // The local-memory allocator of a running discrete part from start() on; null on integrated parts, in survivability mode, after
  // stop(), and when its set-up failed (vram_status() says why: OutOfMemory for its bookkeeping, BadArgument for an empty region).
  IntelXe2Vram* vram() { return vram_.has_value() && vram_->ready() ? &*vram_ : nullptr; }
  VramStatus vram_status() const { return vram_status_; }
  bool running() const { return device_.state() == DeviceState::Running; }
  bool wedged() const { return __atomic_load_n(&wedged_, __ATOMIC_ACQUIRE); }
  WedgeRecovery wedge_recovery() const { return static_cast<WedgeRecovery>(__atomic_load_n(&wedge_recovery_, __ATOMIC_ACQUIRE)); }
  Xe2StackCounters counters() const;
  // The kernel's xe backend (9, 10, 17) of a running device from start() on, also the local-memory client of 15.3: null in
  // survivability mode, when the options leave it out, after stop(), and when it could not be made (xe_status() says why: -ENOMEM,
  // -ENODEV without a submission backend or TLB path, -ENOSPC for a discrete part without its local-memory allocator).
  IntelXe2XeBackend* xe_backend() { return __atomic_load_n(&xe_ptr_, __ATOMIC_ACQUIRE); }
  int32_t xe_status() const { return xe_status_; }
  // On a small-BAR part (9.1) the CPU-visible part of local memory, which objects that need visible memory are placed in; vram() is
  // then the rest. Null otherwise.
  IntelXe2Vram* visible_vram() { return visible_vram_.has_value() && visible_vram_->ready() ? &*visible_vram_ : nullptr; }

  // What the xe user interface (17) reports, from the running device: IntelXe2XeFacts' inputs (both GTs with their topology, clock
  // and the compute engines CCS mode exposes, the probed local memory of a discrete part, the GuC submission version and the primary
  // GT's hwconfig table, which stay valid until stop()); make_xe_config gives what it allows. `system_memory_bytes` is the RAM the OS
  // lets user buffers use; `observation` whether the observation ioctl is offered. False when the device is not running.
  [[nodiscard]] bool xe_facts_inputs(uint64_t system_memory_bytes, bool observation, Xe2XeFactsInputs* out);

  // IXe2SubmissionHost (public: the parts of the device the backend reads, and the GT reset it asks for).
  intel_uc::UcCtChannel* guc_ct(Gt gt) override;
  intel_uc::UcVersion guc_submission_version(Gt gt) override;
  uint64_t guc_ggtt_floor(Gt gt) override;
  [[nodiscard]] bool workaround_target(Gt gt, Xe2WaTarget* out) override;
  void request_gt_reset(Gt gt) override;

 private:
  // IXe2GtClient
  [[nodiscard]] bool record_golden_contexts(Gt gt, intel_uc::UcAds& ads) override;
  [[nodiscard]] bool create_migration(Gt gt) override;
  void destroy_migration(Gt gt) override;
  void stop_scheduling(Gt gt) override;
  void guc_restarted(Gt gt) override;
  void wedged(Gt gt) override;
  bool on_guc_event(Gt gt, uint16_t action, uint32_t data0, ArrayView<const uint32_t> payload) override;
  bool on_fast_request_failed(Gt gt, uint16_t fence, uint16_t action, uint16_t error, uint16_t hint) override;
  void release_memory() override { drop_backend(); }
  // IXe2InterruptSink
  void engine_interrupt(EngineId engine, uint16_t bits) override;
  void guc_interrupt(Gt gt, uint16_t bits) override;
  void other_interrupt(Xe2IrqOther source, uint16_t bits) override;
  void hardware_error(uint32_t severities) override;
  void tile0_interrupt(Xe2Tile0Source source) override;
  void gunit_misc_interrupt(uint32_t identity) override;
  void unknown_identity(uint32_t word, uint32_t identity) override;
  // IXe2WedgeSink
  void declare_wedged(WedgeRecovery recovery) override;

  static uint32_t index(Gt gt) { return gt == Gt::Media ? 1u : 0u; }
  // The backend, made at the first GT call; the GT's part of its configuration set at that GT's first call. False: out of memory or
  // the GT is not there.
  [[nodiscard]] bool prepare(Gt gt);
  [[nodiscard]] bool build_migrate(Gt gt);
  // 7.1 step 16 with the backend: local memory's allocators (split at the BAR on a small-BAR part) and the kernel xe backend.
  void make_memory();
  void drop_vram();
  [[nodiscard]] int32_t make_xe_backend();
  void drop_xe_backend();
  void drop_backend();
  void stop_services();
  void make_eu_stall();
  void drop_eu_stall();
  // 15.3: an open EU stall stream does not survive the power state change; it is closed (counted).
  void close_eu_stall();
  static void bump(uint32_t& counter) { (void)__atomic_fetch_add(&counter, 1u, __ATOMIC_RELAXED); }

  Xe2StackParts parts_;
  Xe2StackOptions options_;
  Optional<IntelXe2Migrate> migrate_[2];
  Optional<IntelXe2Submission> submission_;
  IntelXe2Submission* submission_ptr_ = nullptr;   // published once submission_ is made; the interrupt path reads it
  Optional<IntelXe2Vram> vram_;
  Optional<IntelXe2Vram> visible_vram_;
  VramStatus vram_status_ = VramStatus::NotReady;
  Optional<Xe2GucVmTlb> vm_tlb_;
  Optional<IntelXe2XeBackend> xe_;
  IntelXe2XeBackend* xe_ptr_ = nullptr;            // published once xe_ is made
  int32_t xe_status_ = 0;
  Optional<IntelXe2Services> services_;
  IntelXe2Services* services_ptr_ = nullptr;       // published once services_ started; the interrupt path reads it
  Optional<IntelXe2EuStall> eu_stall_;
  IntelXe2EuStall* eu_stall_ptr_ = nullptr;        // published once eu_stall_ is made
  bool gt_configured_[2] = {};
  IXe2LocalMemoryClient* memory_client_ = nullptr;
  bool evicted_ = false;                           // the client's buffers were moved out at the last suspend
  IntelXe2Device device_;                          // last: destroyed first, while the backend and the VMs still exist
  bool wedged_ = false;
  uint8_t wedge_recovery_ = static_cast<uint8_t>(WedgeRecovery::None);
  Xe2StackCounters counters_;
};

}  // namespace hardware::intel_xe2
