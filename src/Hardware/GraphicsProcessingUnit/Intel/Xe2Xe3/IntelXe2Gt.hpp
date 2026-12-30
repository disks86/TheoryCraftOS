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

// One GT of an Xe2/Xe3 device (docs/Hardware/Intel/Xe2Xe3.md 7.1 step 11, 7.2, 8, 15.3, 15.4): the early initialisation, the full
// initialisation in the order of 7.2, the restart sequence after a reset or a resume that lost state, and the GuC of the GT (the
// wave 1 library's UcGuc, GuCHuC.md 7.1) with this unit as its owner (IUcGucOwner).
//
//   early_init()  7.1 step 11: the GT's workaround and tuning lists are built later (they need the fuses); the GT well is taken, the
//                 steering register put in its multicast resting state and the PAT programmed, then the well is released.
//   init()        7.2 steps 1 to 20 (step 16, the page-fault batch pool, does not apply: this unit does not enable page faults).
//                 Steps 17 and 19 (the migration context and the default context images) need submission and are the client's
//                 (IXe2GtClient, the submission backend). A failure undoes every step that ran, in reverse.
//   suspend()     15.3 step 5 for this GT; resume() 15.3 step 5 (the restart sequence of 7.2, then the GuC).
//   fini()        unload: the GuC unloaded, power gating off, CG_DIS_CNTLBUS cleared, the status pages given back.
//
// The GuC (D6): discover() fills the ADS from the fuses, the hardware configuration table and the engine lists of 16; the golden
// images, the jobs after a reload and the submission events are the client's; reset_gt() is 15.4 steps 1 to 4; the reset, log and
// GSC work the GuC asks for runs on this GT's worker (DeferredWork, pumped by pump() when no thread could be started).
//
// Frequency (15.1): after every GuC load (init, reset, resume) frequency() is started on the GuC's SLPC (the ring-frequency table on
// the primary GT, the start-up rules, the user's limits put back); it is stopped whenever the GuC stops. It is also the
// IXe2FrequencyCap of the TD flush (9.7) for the primary GT.
//
// Threading: init, suspend, resume and fini are called one at a time by the device. The IUcGucOwner callbacks follow UcGuc's rules
// (the ones marked "CT receive path" only touch atomics and the TLB and client objects, and signal the worker).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcGuc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Firmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Forcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Ggtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2GtFrequency.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Interrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Quirks.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2RegisterList.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Steering.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Tlb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Topology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Uc.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_xe2 {

// What the submission backend of the unit does for a GT (the parts of 7.2 and 15.4 that run jobs).
class IXe2GtClient {
 public:
  // 7.2 step 19 and 10.4, during the GuC's first full load: run the default-image job of every class the GT has, copy each image into
  // ads.golden_context(guc class) and call ads.golden_written(). False aborts the load.
  [[nodiscard]] virtual bool record_golden_contexts(Gt gt, intel_uc::UcAds& ads) = 0;
  // 7.2 step 17: the kernel's migration context on the GT's copy engine (9.8). False aborts init.
  [[nodiscard]] virtual bool create_migration(Gt gt) = 0;
  // Undoes create_migration (init failing later, fini).
  virtual void destroy_migration(Gt gt) = 0;
  // 15.4 step 1, 15.3 step 2: stop the scheduler of this GT (no new work reaches the GuC).
  virtual void stop_scheduling(Gt gt) = 0;
  // 15.4 step 5, 15.3 step 5: the GuC was reloaded; re-register the contexts and resubmit or cancel their jobs.
  virtual void guc_restarted(Gt gt) = 0;
  // The reset did not complete: the GT is wedged; every job fails.
  virtual void wedged(Gt gt) = 0;
  // A GuC event for submission (10.7 of GuCHuC.md, page faults, ...): true when handled. CT receive path.
  virtual bool on_guc_event(Gt gt, uint16_t action, uint32_t data0, ArrayView<const uint32_t> payload) = 0;
  // A refused fast request: true when it was the client's. CT receive path.
  virtual bool on_fast_request_failed(Gt gt, uint16_t fence, uint16_t action, uint16_t error, uint16_t hint) = 0;
  // Every GT of the device is down (removal, or a probe undone after its GTs were made): give back all GGTT memory now, since the
  // device drops the GGTT and the GuC's memory right after this call. Default: the client keeps none.
  virtual void release_memory() {}

 protected:
  ~IXe2GtClient() = default;
};

// Device-level parts a GT works with; all must be set and outlive the GT (the stolen memory, the log sink and the CSME may be null).
struct Xe2GtParts {
  IntelXe2Mmio* mmio = nullptr;
  IntelXe2Forcewake* forcewake = nullptr;
  IntelXe2Steering* steering = nullptr;
  IntelXe2Ggtt* ggtt = nullptr;
  IntelXe2Interrupts* interrupts = nullptr;
  IntelXe2Tlb* tlb = nullptr;
  intel_uc::IUcGgtt* uc_ggtt = nullptr;            // IntelXe2UcGgtt on the device
  driver::ITimeSource* time = nullptr;
  allocators::IAllocator* allocator = nullptr;
  driver::IFirmwareSource* firmware = nullptr;     // may be null until the file system is up (init then fails at step 15)
  IXe2GtClient* client = nullptr;
  intel_uc::IUcLogSink* log_sink = nullptr;        // where the GuC log goes when the GuC asks for a flush; null: read and dropped
  IntelXe2Pcode* pcode = nullptr;                  // the device's mailbox for the ring-frequency table (15.1); null: not sent
};

struct Xe2GtConfig {
  const Xe2Identity* identity = nullptr;
  Gt gt = Gt::Primary;
  bool msix = false;               // the device's interrupts are MSI-X (7.5, 10.3)
  bool flat_ccs = false;           // probed (7.1 step 15)
  bool gsc_firmware = false;       // a GSC file is available (7.4: without it gsccs0 is removed)
  bool psmi = false;               // the administrator's PSMI switch (8.2)
  bool multi_queue_disabled = false;
  uint32_t compute_engines_shared = 1;   // k of 7.6: how many compute engines share the cslices (1: the default)
  intel_uc::UcGucOptions guc;
};

// The step of 7.1 step 11 / 7.2 (or of the restart sequence) that failed.
enum class GtStep : uint8_t {
  None,
  Forcewake,       // a well did not wake
  Fuses,           // 7.2 steps 2, 3, 8: the fuses read all-ones or leave the GT without an engine
  Pat,             // 9.5: no table for the version
  Lists,           // 16: a workaround list did not fit
  Ggtt,            // step 6: the GGTT is not initialised (the device's 7.1 step 13)
  StatusPages,     // step 14: no memory or GGTT space for a status page
  Firmware,        // step 15: UcGuc::init failed (guc_error() says why)
  Migration,       // step 17: the client's migration context
  ComputeSlices,   // step 18: no valid compute slice assignment
  GtReset,         // 15.4 step 3 timed out or the device is dead
  WrongState,      // called in a state where the request does not apply
};
const char* gt_step_name(GtStep step);

enum class GtState : uint8_t { Off, EarlyDone, Running, Suspended, Wedged };
const char* gt_state_name(GtState state);

struct GtCounters {
  uint32_t resets = 0;             // full GT resets done (15.4)
  uint32_t failed_resets = 0;
  uint32_t unhandled_events = 0;   // GuC events neither the TLB code nor the client took
  uint32_t unhandled_fast_failures = 0;
  uint32_t log_flushes = 0;
  uint32_t gsc_loads = 0;
  uint32_t list_mismatches = 0;    // saved-list registers that did not read back (6.4)
};

class IntelXe2Gt final : private intel_uc::IUcGucOwner {
 public:
  IntelXe2Gt(const Xe2GtParts& parts, const Xe2GtConfig& config);
  ~IntelXe2Gt();
  IntelXe2Gt(const IntelXe2Gt&) = delete;
  IntelXe2Gt& operator=(const IntelXe2Gt&) = delete;

  // 7.1 step 11 (steps 11.1 and 11.3 need the fuses and run in init()). False: a well did not wake or no PAT table.
  [[nodiscard]] bool early_init();
  // 7.2. On failure everything this call did is undone (the state is back to EarlyDone) and failed_step() names the step.
  [[nodiscard]] bool init();
  // 15.3 step 5: under every well the GuC is stopped, power gating disabled, CG_DIS_CNTLBUS cleared (7.2 step 4).
  [[nodiscard]] bool suspend();
  // 15.3 step 5 of resume: the restart sequence of 7.2, the GuC reloaded, power gating back on. `lost_state`: the registers were lost
  // (D3cold, FLR); a GSC firmware is then loaded again too.
  [[nodiscard]] bool resume(bool lost_state);
  // 15.4: a full GT reset and the reload, from a worker (also what the GuC's reset request runs). False: the GT is wedged.
  [[nodiscard]] bool reset();
  // Asks for reset() on the GT's worker (the submission backend's request_gt_reset, 15.4). Any context: an atomic and a signal. Done only
  // while the GT runs; without a worker thread the next pump() runs it.
  void request_reset();
  // Unload (also safe in any state; the GT is Off afterwards).
  void fini();

  // The GSC (7.1 step 21): the GSC object needs the GSC engine of the submission backend, so it is attached once that exists. A load the
  // GuC asked for before is done then.
  void attach_gsc(intel_uc::UcGsc* gsc, intel_uc::IUcCsmeProxy* csme);
  // The interrupt path: the GuC's vector (IntelXe2Interrupts' guc_interrupt). Any context the GuC library allows.
  void guc_interrupt(uint16_t bits);
  // Runs pending worker requests in the caller (when no thread could be started; wait loops call it).
  void pump() { (void)worker_.pump(); }

  GtState state() const { return static_cast<GtState>(__atomic_load_n(&state_, __ATOMIC_ACQUIRE)); }
  GtStep failed_step() const { return failed_step_; }
  intel_uc::UcGucError guc_error() const { return guc_error_; }
  Gt gt() const { return config_.gt; }
  const Xe2Topology& topology() const { return topology_; }
  const Xe2SteerTargets& steer_targets() const { return targets_; }
  const Xe2Clock& clock() const { return clock_; }
  EngineMask engine_mask() const { return topology_.engines; }
  const CcsModeResult& ccs_mode() const { return ccs_; }
  bool thread_group_preemption() const { return topology_.mid_thread_preemption_fused_off; }
  const Xe2RegisterList& gt_list() const { return gt_list_; }
  const Xe2RegisterList& engine_list(EngineId id) const { return engine_lists_[static_cast<uint32_t>(id)]; }
  const Xe2Whitelist& whitelist(EngineId id) const { return whitelists_[static_cast<uint32_t>(id)]; }
  // The GGTT address of an engine's hardware status page (0 when it has none).
  uint64_t status_page(EngineId id) const { return hws_[static_cast<uint32_t>(id)].ggtt; }
  // The GuC; null before init() made it.
  intel_uc::UcGuc* guc() { return uc_.has_value() ? &*uc_ : nullptr; }
  const intel_uc::UcPlatform& guc_platform() const { return uc_platform_; }
  const intel_uc::UcGucGtDescription& description() const { return description_; }
  GtCounters counters() const;
  IntelXe2GtFrequency& frequency() { return frequency_; }
  // What starting the frequency control reported at the last GuC load (NotRunning before it, or when the GuC runs without SLPC).
  FrequencyStatus frequency_status() const { return static_cast<FrequencyStatus>(__atomic_load_n(&frequency_status_, __ATOMIC_ACQUIRE)); }

 private:
  // IUcGucOwner
  bool discover(ConstByteView hwconfig, intel_uc::UcGucGtDescription* out) override;
  bool record_golden_contexts(intel_uc::UcAds& ads) override;
  bool reset_gt() override;
  void guc_restarted() override;
  void reset_requested(intel_uc::UcGucResetCause cause) override;
  void on_guc_event(uint16_t action, uint32_t data0, ArrayView<const uint32_t> payload) override;
  void on_fast_request_failed(uint16_t fence, uint16_t action, uint16_t error, uint16_t hint) override;
  void log_work_ready() override;
  void gsc_load_ready() override;

  struct StatusPage {
    driver::DmaBuffer memory;
    uint64_t ggtt = 0;
  };

  static void work(void* context);
  void run_work();
  [[nodiscard]] bool fail(GtStep step);
  void set_state(GtState state) { __atomic_store_n(&state_, static_cast<uint8_t>(state), __ATOMIC_RELEASE); }
  [[nodiscard]] bool read_topology();
  [[nodiscard]] bool build_lists();
  void build_ads_engines();
  [[nodiscard]] bool allocate_status_pages();
  void release_status_pages();
  // The register part of the restart sequence (7.2 last paragraph): everything but the firmware. Caller holds every well.
  void restart_registers();
  void program_engines();
  [[nodiscard]] bool program_compute_slices();
  void enable_power_gating();
  void start_tlb();
  void adjust_idle_delays();
  void start_frequency();
  void stop_frequency();
  [[nodiscard]] bool reset_locked();
  void undo_init(bool guc_made, bool migration_made);
  uint32_t write_back_pat() const;

  Xe2GtParts parts_;
  Xe2GtConfig config_;
  const Xe2Identity& identity_;
  const Xe2GtWorkarounds gt_wa_;
  const Xe2GtWorkarounds primary_wa_;
  IntelXe2UcForcewake uc_forcewake_;
  IntelXe2GtRegisters gt_registers_;
  intel_uc::UcPlatform uc_platform_;

  Xe2Topology topology_;
  Xe2SteerTargets targets_;
  Xe2Clock clock_;
  CcsModeResult ccs_;
  Xe2RegisterList gt_list_;
  Xe2RegisterList engine_lists_[kEngineCount];
  Xe2Whitelist whitelists_[kEngineCount];
  intel_uc::UcMmioReg ads_registers_[kEngineCount][Xe2RegisterList::kCapacity];
  intel_uc::UcAdsEngine ads_engines_[kEngineCount];
  uint32_t ads_engine_count_ = 0;
  intel_uc::UcGucGtDescription description_;
  StatusPage hws_[kEngineCount];
  bool rcu_mode_written_ = false;

  Optional<intel_uc::UcGuc> uc_;
  Optional<IntelXe2UcSlpc> slpc_;
  IntelXe2GtFrequency frequency_;
  uint8_t frequency_status_ = static_cast<uint8_t>(FrequencyStatus::NotRunning);
  intel_uc::UcGsc* gsc_ = nullptr;
  intel_uc::IUcCsmeProxy* csme_ = nullptr;
  driver::DeferredWork worker_;
  bool worker_started_ = false;
  // Worker requests (set from the CT receive path, taken by the worker).
  uint32_t want_reset_ = 0, want_log_ = 0, want_gsc_ = 0;

  kernel::Mutex lifecycle_mutex_;   // init, suspend, resume, reset, fini, attach_gsc, the worker's GSC load
  uint8_t state_ = static_cast<uint8_t>(GtState::Off);
  GtStep failed_step_ = GtStep::None;
  intel_uc::UcGucError guc_error_ = intel_uc::UcGucError::Ok;
  GtCounters counters_;   // atomics
};

}  // namespace hardware::intel_xe2
