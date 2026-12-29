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

// The GuC and HuC of an Xe-LP GT (docs/Hardware/Intel/Gen12XeLP.md section 8, 7.1 step 11; checklist F1), through the GuCHuC unit's UcGuc
// (docs/Hardware/Intel/GuCHuC.md 7.1, 15.3) and, under GuC submission, its UcSubmission (GuCHuC.md 10).
//
// Section 8's policy (XeLpFeatures::guc_policy):
//   - Tiger Lake, Rocket Lake: neither is loaded; this object is never made.
//   - Alder Lake S (and Raptor Lake S): the GuC is loaded to authenticate the HuC; the engines stay on execlists. The GuC never schedules
//     a context, so the ADS carries no golden images (every class's size is 0: GuCHuC.md 8.4 "0: the class has none"), and SLPC is not
//     started (the host's RPS and RC6 run as on Tiger Lake). A missing or failing GuC leaves the GT on execlists without the HuC.
//   - DG1, Alder Lake P / N, every Raptor Lake U/P: GuC submission, the HuC, SLPC and GuC RC. A missing GuC file is fatal (GuCHuC.md 7.1
//     step 1): start() reports Missing and the GT's bring-up is deferred until the file system is up (DriverArchitecture.md 12).
//
// The Gen12 values the GuCHuC unit applies (the 0x190240 message registers, the 0x1901f0 doorbell, the GuC interrupt in 0x190038/0x1900e8,
// HUC_KERNEL_LOAD_INFO 0xc1dc, Wa_22012773006 and Wa_1607983814) follow from uc_platform() (IntelXeLpPlatform.cpp). This object supplies
// what only the family unit knows:
//   - discovery (GuCHuC.md 7.1 step 5): every present engine with its GuC class, physical and logical instance and MMIO base, and the
//     registers the GuC restores after an engine reset it does itself (8.4): the engine workarounds of 16.2 (masked ones flagged, steered
//     ones with the steering of 6.3) and the twelve FORCE_TO_NONPRIV slots of 16.4; the slice count and the decode boxes with SFC access;
//   - the golden contexts (7.1 step 6.5), recorded by the GT (IXeLpUcHost) by running one context per class through run_once();
//   - the GT reset of 15.3 "GuC hang", which the GT does (IXeLpUcHost::uc_reset_gt);
//   - the GuC's events: submission events to UcSubmission, the rest counted.
//
// Threading: start, stop, suspend, resume, after_gt_reset and run_once run under the GT's life-cycle mutex (IntelXeLpGt), one at a time.
// interrupt() may run at any time; UcGuc allows it. The IUcGucOwner and IUcSubmissionListener callbacks marked "CT receive path" only
// touch atomics and call the host's uc_reset_wanted(), which takes no lock.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcGuc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcSubmission.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgtt.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_xelp {

// Section 8: HUC_KERNEL_LOAD_INFO bit 0, the GuC's authentication of the HuC (GuCHuC.md 7.5, Gen11 and later).
inline constexpr uint32_t kHucLoadInfo = 0xc1dc;
inline constexpr uint32_t kHucAuthenticated = 1u << 0;

// The GuC engine class of an engine class (GuCHuC.md 8.4): render 0, video decode 1, video enhancement 2, copy 3. 0xff for another class.
uint8_t xelp_guc_class(intel_mem::EngineClass engine_class);
// The GuCHuC unit's options for a part (section 8): SLPC only with GuC submission (i915 starts SLPC only where the GuC submits).
intel_uc::UcGucOptions xelp_uc_options(const XeLpFeatures& features);
// What the ADS's golden image of a class holds: the image from its register-state page on, without the per-process status page and
// without the driver's two batch pages (10.2: 14 pages for render, 2 for the others, status page included), and the leading
// register-state block (10.2's table, through its MI_BATCH_BUFFER_END).
intel_uc::UcAdsGolden xelp_golden_size(const XeLpIdentity& identity, intel_mem::EngineClass engine_class);

// ---------------------------------------------------------------- what the GuC unit needs from the GT

// GGTT memory for the GuC (IUcGgtt): DMA memory below the part's DMA limit, bound into the GGTT with a GuC placement (at or above the WOPCM,
// below 0xfee00000), cached, zeroed and written back. DG1 asks for device-local memory for some blocks; the unit gives system memory
// (snooped on DG1, 9.1), which the GuC reaches the same way through the GGTT (status file). At most kBlocks blocks at once.
class IntelXeLpUcGgtt final : public intel_uc::IUcGgtt {
 public:
  static constexpr uint32_t kBlocks = 24;
  IntelXeLpUcGgtt(intel_mem::IntelMemGgtt& ggtt, allocators::IAllocator& allocator) : ggtt_(ggtt), allocator_(allocator) {}
  ~IntelXeLpUcGgtt();
  IntelXeLpUcGgtt(const IntelXeLpUcGgtt&) = delete;
  IntelXeLpUcGgtt& operator=(const IntelXeLpUcGgtt&) = delete;

  [[nodiscard]] bool allocate(uint64_t bytes, intel_uc::UcMemoryPlace place, intel_uc::UcGgttBlock* out) override;
  void release(const intel_uc::UcGgttBlock& block) override;
  void cpu_wrote(ConstByteView range) override { driver::dma_clean(range); }
  void device_wrote(ConstByteView range) override { driver::dma_invalidate(range); }

  uint32_t live() const;

 private:
  struct Slot {
    driver::DmaBuffer memory;
    uint64_t ggtt = 0;
    bool live = false;
  };
  intel_mem::IntelMemGgtt& ggtt_;
  allocators::IAllocator& allocator_;
  mutable kernel::Mutex mutex_;
  Slot slots_[kBlocks];
};

// Every well of the fused part (IUcForcewake) through the wave 1 forcewake object.
class IntelXeLpUcForcewake final : public intel_uc::IUcForcewake {
 public:
  explicit IntelXeLpUcForcewake(intel_mem::IntelMemForcewake& forcewake) : forcewake_(forcewake) {}
  [[nodiscard]] bool get_all() override;
  void put_all() override;

 private:
  intel_mem::IntelMemForcewake& forcewake_;
};

class IntelXeLpUc;

// What the GT does for the GuC.
class IXeLpUcHost {
 public:
  // GuC submission, first full load only (GuCHuC.md 7.1 step 6.5): run one context per present engine class through uc.run_once(), keep
  // each saved image as the class's default image (7.1 step 14) and copy it into ads.golden_context(class) (then ads.golden_written()).
  [[nodiscard]] virtual bool uc_record_golden(IntelXeLpUc& uc, intel_uc::UcAds& ads) = 0;
  // GuCHuC.md 15.3 "GuC hang": the full GT reset of 15.4 (none when the GT has just done one). True when the GT is reset.
  [[nodiscard]] virtual bool uc_reset_gt() = 0;
  // The GT must be reset and the GuC reloaded. CT receive path or interrupt path: no locks.
  virtual void uc_reset_wanted() = 0;

 protected:
  IXeLpUcHost() = default;
  ~IXeLpUcHost() = default;
};

struct XeLpUcResources {
  driver::IRegisterSpace* mmio = nullptr;   // the register half of BAR 0
  driver::ITimeSource* time = nullptr;
  allocators::IAllocator* allocator = nullptr;
  intel_uc::IUcGgtt* ggtt = nullptr;
  intel_uc::IUcForcewake* forcewake = nullptr;
  driver::IFirmwareSource* firmware = nullptr;   // null: start() reports the files missing
};

enum class XeLpUcState : uint8_t {
  Off,       // not started, or stopped
  Running,   // loaded; huc_state() has the HuC's
  Missing,   // no GuC file (or no firmware source)
  Failed,    // the load failed (failure() names the GuCHuC step); everything the attempt allocated is released
};
const char* xelp_uc_state_name(XeLpUcState state);

// What run_once() did with one context.
struct XeLpUcRunReport {
  uint32_t guc_id = intel_uc::kUcGucIdInvalid;
  intel_uc::UcSubmitStatus submit = intel_uc::UcSubmitStatus::Ok;
  bool enabled = false;       // SCHED_CONTEXT_MODE_DONE(1) arrived
  bool completed = false;     // the breadcrumb arrived
  bool switched_out = false;  // SCHED_CONTEXT_MODE_DONE(0) arrived: the image is saved
  bool deregistered = false;  // DEREGISTER_CONTEXT_DONE arrived: the id and the image are free again
  uint64_t waited_us = 0;     // from the enable to the breadcrumb
};

class IntelXeLpUc final : private intel_uc::IUcGucOwner, private intel_uc::IUcSubmissionListener, private intel_uc::IUcLogSink {
 public:
  static constexpr uint64_t kPollUs = 100;

  // Every pointer of `resources` must be set (firmware may be null) and outlive the object; `engines` are the GT's present engines after
  // its step 4, in the order of present_engines(). The policy must not be None.
  IntelXeLpUc(const XeLpUcResources& resources, IXeLpUcHost& host, const XeLpIdentity& identity, const XeLpTopology& topology,
              ArrayView<const XeLpEngine> engines);
  ~IntelXeLpUc() { stop(); }
  IntelXeLpUc(const IntelXeLpUc&) = delete;
  IntelXeLpUc& operator=(const IntelXeLpUc&) = delete;

  // GuCHuC.md 7.1 (UcGuc::init) with the Xe-LP values. Running, Missing or Failed (failure() names the step). Missing and Failed release
  // everything the attempt allocated.
  XeLpUcState start();
  // Unload (GuCHuC.md 15.3): the GuC soft-reset over MMIO and every shared object given back. Idempotent.
  void stop();
  // 15.5 suspend step 2 (GuCHuC.md 15.3 "Suspend"): CLIENT_SOFT_RESET. A GuC that did not answer is treated as gone; Transport is returned.
  [[nodiscard]] intel_uc::UcGucError suspend();
  // 15.5 resume: 7.1 step 6 again from the reset the sanitise did. Running or Failed.
  XeLpUcState resume();
  // After the GT's full reset (15.4), or when the GuC must be reloaded (RC6 context loss, a GuC hang): UcGuc::recover, whose GT reset is
  // the host's uc_reset_gt(). Every context the GuC knew is forgotten (GuCHuC.md 15.3: the host re-registers what still has work).
  XeLpUcState after_gt_reset();

  // The GuC's 16 interrupt bits (class "other" instance 0, 14.1), from the GT's interrupt path; also how a polling driver drains the G2H
  // ring (kGucIntrGuc2Host).
  void interrupt(uint16_t bits);
  // The polling half: the G2H ring drained, the mode-change limits checked, the log handed back when the GuC asked.
  void service();

  // GuC submission (GuCHuC.md 10.2, 10.3): registers a context with `descriptor` on the logical instance `logical` of the engine's class,
  // enables it, waits up to `timeout_us` for `*breadcrumb` to read `value` (the context's last command writes it), then disables it (the
  // GuC switches it out and saves the image), deregisters it and waits for each completion. Ok, Timeout (the breadcrumb never came: the
  // context is disabled with a 1 us preemption timeout and deregistered, and a GT reset is asked for), NotReady (no GuC submission),
  // Invalid (a completion arrived in the wrong order or the GuC banned the context), or the transport's failure.
  [[nodiscard]] intel_mem::MemStatus run_once(const XeLpEngine& engine, uint8_t logical, uint64_t descriptor, ArrayView<uint32_t> breadcrumb,
                                              uint32_t value, uint64_t timeout_us, XeLpUcRunReport* report);

  XeLpUcState state() const { return static_cast<XeLpUcState>(__atomic_load_n(&state_, __ATOMIC_ACQUIRE)); }
  bool submission() const { return submission_mode_; }
  // Whether the GuC runs SLPC (15.3: then it replaces the host's RPS) and controls RC6 (15.2: RC_CONTROL bit 18 only).
  bool slpc_running();
  bool guc_controls_rc6();
  intel_uc::UcFirmwareState huc_state() const;
  // HUC_KERNEL_LOAD_INFO bit 0 as the hardware reports it now (false while the GuC is not running).
  bool huc_authenticated();
  const intel_uc::UcGucFailure& failure() const { return failure_; }
  const intel_uc::UcPlatform& platform() const { return platform_; }
  intel_uc::UcGuc* guc() { return guc_.has_value() ? &*guc_ : nullptr; }
  intel_uc::UcSubmission* guc_submission() { return submit_.has_value() ? &*submit_ : nullptr; }
  bool reset_wanted() const { return __atomic_load_n(&reset_pending_, __ATOMIC_ACQUIRE) != 0; }
  uint32_t resets_asked() const { return __atomic_load_n(&resets_asked_, __ATOMIC_RELAXED); }
  uint32_t unexpected_events() const { return __atomic_load_n(&unexpected_events_, __ATOMIC_RELAXED); }
  uint32_t refused_requests() const { return __atomic_load_n(&refused_requests_, __ATOMIC_RELAXED); }
  uint64_t log_bytes() const { return __atomic_load_n(&log_bytes_, __ATOMIC_RELAXED); }
  // The registers of an engine in the ADS save/restore list (for the tests).
  ArrayView<const intel_uc::UcMmioReg> engine_registers(uint32_t engine) const;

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
  // IUcSubmissionListener (CT receive path)
  void on_mode_done(intel_uc::UcGucContext& context, bool enabled) override;
  void on_deregistered(intel_uc::UcGucContext& context) override;
  void on_banned(intel_uc::UcGucContext& context, intel_uc::UcBanReason reason) override;
  void on_unattributed_cat_error(uint32_t error_type) override;
  void on_gt_reset(intel_uc::UcGtResetReason reason, uint32_t a, uint32_t b, uint32_t c) override;
  void on_group_synced(intel_uc::UcGucContext& primary) override;
  // IUcLogSink
  void on_log_data(intel_uc::UcLogSection section, ConstByteView first, ConstByteView second, bool whole) override;

  XeLpUcState settle(intel_uc::UcGucError error);
  void set_state(XeLpUcState state) { __atomic_store_n(&state_, static_cast<uint8_t>(state), __ATOMIC_RELEASE); }
  void build_engines();
  void ask_reset();
  [[nodiscard]] bool make_submission();
  // Polls until `done()` or `timeout_us`, draining the G2H ring between polls.
  template <typename Done>
  bool wait(uint64_t timeout_us, Done done);
  void drop_context();

  XeLpUcResources resources_;
  IXeLpUcHost& host_;
  const XeLpIdentity identity_;
  const XeLpTopology topology_;
  const intel_uc::UcPlatform platform_;
  const bool submission_mode_;
  intel_uc::UcGucOptions options_;
  XeLpEngine engines_[kMaxXeLpEngines];
  intel_uc::UcAdsEngine ads_engines_[kMaxXeLpEngines];
  static constexpr uint32_t kMaxRegisters = 40;
  intel_uc::UcMmioReg registers_[kMaxXeLpEngines][kMaxRegisters];
  uint32_t register_count_[kMaxXeLpEngines] = {};
  uint32_t engine_count_ = 0;
  bool engines_ok_ = true;
  Optional<intel_uc::UcGuc> guc_;
  Optional<intel_uc::UcSubmission> submit_;
  intel_uc::UcGucFailure failure_;
  // The context run_once() drives (GuCHuC.md 10: alive until DEREGISTER_CONTEXT_DONE).
  intel_uc::UcGucContext context_;
  uint32_t context_events_ = 0;   // kEvent* bits, set on the CT receive path
  bool in_gt_reset_ = false;
  uint8_t state_ = static_cast<uint8_t>(XeLpUcState::Off);
  uint32_t reset_pending_ = 0, resets_asked_ = 0, unexpected_events_ = 0, refused_requests_ = 0, log_pending_ = 0;
  uint64_t log_bytes_ = 0;
};

}  // namespace hardware::intel_xelp
