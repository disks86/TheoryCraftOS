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

// The GuC of one GT as a whole (docs/Hardware/Intel/GuCHuC.md 7.1, 15.3): the object an Intel family unit creates per GT, which runs the
// bring-up order of 7.1 over the parts of this unit and keeps the GuC (and the DMA-loaded HuC) alive across suspend, resume and resets.
//
//   init()             7.1 steps 1 to 6: fetch the GuC, HuC and GSC files, allocate the log and the minimal ADS, program the WOPCM, the
//                      minimal load (minimal ADS, minimal boot parameters, boot, hwconfig over MMIO, CT), engine discovery by the owner,
//                      sanitize, then the full load (HuC DMA, full ADS, boot, interrupt, CT, golden contexts, opt-in and policy KLVs,
//                      SLPC and GuC RC, engine activity, HuC authentication, GSC hand-off). Phase Running.
//   load_gsc()         7.6 on the owner's worker (with the GSCCS context and GSC forcewake), then the HuC's second authentication.
//   handle_interrupt() 14: the GuC's vector from the GT's interrupt code; drains the G2H ring.
//   suspend()          15.3 "Suspend / unload": outstanding G2H, CT down, CLIENT_SOFT_RESET over MMIO, firmware not loaded, interrupt off.
//   resume()           15.3 "Resume": 7.1 step 6 again from the reset, then the owner re-registers its contexts.
//   recover()          15.3 "GuC hang": the owner's full GT reset, then the same reload.
//   runtime_suspend()  15.3 "Runtime suspend with the GuC kept loaded": CT stopped on the host side only, interrupt off.
//   runtime_resume()   interrupt on, the H2G ring cleared, CT going again.
//   unload()           suspend() plus the unload frequency request (15.1) and every shared object given back.
//
// What only the family unit knows comes through IUcGucOwner: engine discovery (7.1 step 5), the golden context images (step 6.5), the full
// GT reset, re-registering contexts after a reload, routing the GuC events this object does not handle (submission, TLB, page faults), and
// the workers (reset, log, GSC).
//
// Threads. The life-cycle calls (init, load_gsc, suspend, resume, recover, runtime_suspend, runtime_resume, unload) take one mutex and may
// come from any worker, one after the other. handle_interrupt() may run at any time on any CPU (it takes only the CT receive lock), and
// the owner may send over ct() from any thread while the phase is Running. The owner's callbacks marked "CT receive path" run with the CT
// receive lock held: they must not call ct().receive() or send blocking requests.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcAds.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcActivity.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcCt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFeatures.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFrequency.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcGsc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcHuc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcHwconfig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcLoader.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcLog.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcMmio.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcSlpc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcWopcm.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_uc {

// The lowest GGTT address this unit hands to the GuC before the WOPCM layout is known: the largest WOPCM size the platform can have (the
// table's size, or the size xe assumes for registers found locked). Every shared object is allocated at or above it.
uint32_t uc_guc_ggtt_floor(const UcPlatform& platform);

// The step of the bring-up or of a power transition that failed (or None).
enum class UcGucStep : uint8_t {
  None,
  Fetch,          // 7.1 step 1
  SharedObjects,  // step 2: log buffer, minimal ADS
  Wopcm,          // step 3
  MinimalBoot,    // step 4: upload and boot with the minimal ADS
  Hwconfig,       // step 4: GET_HWCONFIG
  MinimalCt,      // step 4: CT after the minimal boot
  Discovery,      // step 5: the owner's engine discovery
  Ads,            // step 6.2
  Boot,           // step 6.1/6.3: HuC DMA, GuC upload and boot
  Ct,             // step 6.4
  Golden,         // step 6.5
  Features,       // step 6.6: opt-in and policy KLVs
  Slpc,           // step 6.7
  GtReset,        // 15.3: the owner's GT reset
  SoftReset,      // 15.3: CLIENT_SOFT_RESET
  CtStop,         // 15.3: runtime suspend found requests outstanding, or the H2G ring could not restart
};
const char* uc_guc_step_name(UcGucStep step);

enum class UcGucError : uint8_t {
  Ok,
  NotSupported,     // no GuC on this GT, or the administrator turned it off: the family unit uses execlists
  FirmwareMissing,  // no GuC file (fatal where the GT needs GuC submission; fetch again after the file system is up)
  FirmwareBad,      // the GuC file does not parse or has the wrong version
  OutOfMemory,
  Hardware,         // the WOPCM, the upload or the boot failed (failure() has the details)
  Transport,        // an MMIO or CT exchange with the GuC failed
  Owner,            // the owner's discovery, golden contexts or GT reset failed
  WrongPhase,       // not allowed in the current phase
  Busy,             // runtime_suspend(): requests are outstanding; try again later
};
const char* uc_guc_error_name(UcGucError error);

enum class UcGucPhase : uint8_t {
  Off,               // before init(), or after unload()
  Running,           // loaded, CT up, submission possible
  Suspended,         // after suspend(): the GuC was soft-reset and is not loaded
  RuntimeSuspended,  // after runtime_suspend(): the GuC is loaded, the host side of CT is stopped
  Failed,            // a load failed; recover() or resume() tries again, unload() cleans up
};
const char* uc_guc_phase_name(UcGucPhase phase);

enum class UcGucResetCause : uint8_t {
  CtBroken,     // the CT channel broke (8.6); ct().break_reason() says why
  Crash,        // NOTIFY_CRASH_DUMP_POSTED or NOTIFY_EXCEPTION, or the same bits in SOFT_SCRATCH(15) (8.10)
  FatalError,   // the GuC raised its fatal-error interrupt (14)
};

// Details of the last failure: the step and the status of the part that failed there.
struct UcGucFailure {
  UcGucStep step = UcGucStep::None;
  UcFetchResult fetch = UcFetchResult::Ok;
  UcLogStatus log = UcLogStatus::Ok;
  UcAdsStatus ads = UcAdsStatus::Ok;
  UcWopcmError wopcm = UcWopcmError::None;
  UcBootResult boot;
  UcBootParamError params = UcBootParamError::None;
  UcHwconfigStatus hwconfig = UcHwconfigStatus::Ok;
  UcCtStatus ct = UcCtStatus::Ok;
  UcSlpcStatus slpc = UcSlpcStatus::Ok;
  UcMmioStatus mmio = UcMmioStatus::Ok;
};

// Parts that failed without stopping the GuC (the GT runs without them). Cleared at the start of every full load.
struct UcGucDegraded {
  bool huc_upload = false;        // the HuC DMA failed: the GuC was loaded without it
  bool huc_auth = false;          // the GuC did not authenticate the HuC (huc_status says why)
  UcHucStatus huc_status = UcHucStatus::Ok;
  bool slpc = false;              // SLPC did not start (slpc_status); the host keeps its own frequency request
  UcSlpcStatus slpc_status = UcSlpcStatus::Ok;
  bool gucrc = false;             // GuC RC was refused: the host keeps RC6
  bool activity = false;          // engine activity buffers not registered
  UcActivityStatus activity_status = UcActivityStatus::Ok;
};

// The GT as engine discovery found it (7.1 step 5). Filled by the owner.
struct UcGucGtDescription {
  UcAdsConfig ads;          // `platform` is set by UcGuc; the engine list and the steered-register list must outlive the UcGuc
  UcAdsFill fill;           // `guc_release` is set by UcGuc
  UcOptInInputs opt_in;     // `submission` is set by UcGuc
  bool l2flush_opt = false; // FEATURE bit 15 (media GT of an L2-flush-optimised device)
  bool pxp_ctl = false;     // FEATURE bit 1 (i915: PXP platforms before Meteor Lake)
};

struct UcGucOptions {
  bool disable_guc = false, disable_huc = false, disable_gsc = false;   // the administrator's switches (8.11 "disabled")
  UcLogSections log;
  uint8_t log_level = 0;
  bool slpc = true;               // SLPC and GuC RC where the fused limits are known (Gen12 and later)
  UcSlpcOptions slpc_options;
  bool engine_activity = true;    // the 0x550C buffers (xe platforms)
  uint32_t activity_functions = 0;
};

class IUcGucOwner {
 public:
  // 7.1 step 5: the minimal load is done; finish engine discovery with the hwconfig table (empty when the GT has none). False aborts.
  [[nodiscard]] virtual bool discover(ConstByteView hwconfig, UcGucGtDescription* out) = 0;
  // 7.1 step 6.5, first full load only: run a context once per engine class, copy its image into ads.golden_context(class) and call
  // ads.golden_written(class). The images are kept for later loads. False aborts.
  [[nodiscard]] virtual bool record_golden_contexts(UcAds& ads) = 0;
  // 15.3 "GuC hang": a full GT reset (GDRST with all domains, the per-generation documents). False: the reset did not complete.
  [[nodiscard]] virtual bool reset_gt() = 0;
  // After every reload that followed a reset or a resume (never after the first load): re-register and re-enable every context that still
  // has work and resubmit its unfinished jobs (15.3). The GuC is Running.
  virtual void guc_restarted() = 0;
  // The GT must be reset and the GuC reloaded: schedule a worker that calls recover(). CT receive path (or interrupt path).
  virtual void reset_requested(UcGucResetCause cause) = 0;
  // An event this object does not handle itself (submission 10.7, TLB 9.1, page faults 9.2, G2G, ...). CT receive path.
  virtual void on_guc_event(uint16_t action, uint32_t data0, ArrayView<const uint32_t> payload) = 0;
  // A fast request was refused by the GuC (route it to whoever sent it, e.g. UcSubmission::fast_request_failed). CT receive path.
  virtual void on_fast_request_failed(uint16_t fence, uint16_t action, uint16_t error, uint16_t hint) = 0;
  // The log has data to read or a capture to parse: schedule a worker that calls log().flush() or log().read_capture(). CT receive path.
  virtual void log_work_ready() = 0;
  // 7.1 step 6.10: a GSC firmware is ready to load: schedule a worker that calls load_gsc().
  virtual void gsc_load_ready() = 0;

 protected:
  ~IUcGucOwner() = default;
};

// The hardware and services of one GT.
struct UcGucResources {
  driver::IRegisterSpace* gt = nullptr;
  driver::ITimeSource* time = nullptr;
  allocators::IAllocator* allocator = nullptr;
  IUcGgtt* ggtt = nullptr;
  IUcForcewake* forcewake = nullptr;
  driver::IFirmwareSource* firmware = nullptr;   // may be null until the file system is up (init() then reports FirmwareMissing)
};

class UcGuc final : private IUcCtListener {
 public:
  // The pointers in `resources` must be set and outlive the object.
  UcGuc(const UcGucResources& resources, IUcGucOwner& owner, const UcPlatform& platform, const UcGucOptions& options);
  ~UcGuc() = default;
  UcGuc(const UcGuc&) = delete;
  UcGuc& operator=(const UcGuc&) = delete;

  // 7.1 (from Off or Failed with nothing loaded yet).
  [[nodiscard]] UcGucError init();
  // 7.6 and the second HuC authentication (7.5), on the owner's worker. `csme` null: the proxy is not started (no mei component yet).
  [[nodiscard]] UcGscStatus load_gsc(UcGsc& gsc, IUcCsmeProxy* csme);
  // 14: the GuC's interrupt vector.
  void handle_interrupt(uint16_t vector);
  // Reads SOFT_SCRATCH(15) (Gen9 polling, or when CT is down) and asks for a reset on a crash or an exception.
  void poll_scratch();

  [[nodiscard]] UcGucError suspend();
  // After D3cold or an FLR, which the GSC firmware does not survive, the owner calls UcGsc::lost_power() first; the GSC worker that the
  // reload starts (gsc_load_ready()) then loads it again. After a plain suspend it finds the firmware still running and skips the load.
  [[nodiscard]] UcGucError resume();
  [[nodiscard]] UcGucError recover();
  [[nodiscard]] UcGucError runtime_suspend();
  [[nodiscard]] UcGucError runtime_resume();
  void unload();

  UcGucPhase phase() const { return static_cast<UcGucPhase>(__atomic_load_n(&phase_, __ATOMIC_ACQUIRE)); }
  const UcGucFailure& failure() const { return failure_; }
  const UcGucDegraded& degraded() const { return degraded_; }
  uint32_t loads() const { return loads_; }   // full loads that reached Running
  // Gen9: the GuC cannot interrupt the host; the owner polls handle_interrupt(kGucIntrGuc2Host) every kCtSafeModePollUs.
  bool needs_polling() const { return !interrupts_.supported(); }

  UcCtChannel& ct() { return ct_; }
  UcMmioTransport& mmio() { return mmio_; }
  UcGucLog& log() { return log_; }
  UcHuc& huc() { return huc_; }
  const UcHwconfig& hwconfig() const { return hwconfig_; }
  const UcAds& ads() const { return ads_; }
  UcSlpc* slpc() { return slpc_.has_value() ? &*slpc_ : nullptr; }
  UcEngineActivity& activity() { return activity_; }
  const UcFirmware& guc_firmware() const { return guc_fw_; }
  const UcFirmware& huc_firmware() const { return huc_fw_; }
  const UcFirmware& gsc_firmware() const { return gsc_fw_; }
  const UcWopcmLayout& wopcm() const { return wopcm_; }
  const UcFusedFrequencies* fused() const { return have_fused_ ? &fused_ : nullptr; }
  uint64_t ggtt_floor() const { return floor_; }
  uint64_t ggtt_top() const { return kGucGgttTop; }

 private:
  // IUcCtListener
  void on_event(uint16_t action, uint32_t data0, ArrayView<const uint32_t> payload) override;
  void on_fast_request_failed(uint16_t fence, uint16_t action, uint16_t error, uint16_t hint) override;
  void on_broken(UcCtBreak reason) override;

  [[nodiscard]] UcGucError fetch_all();
  [[nodiscard]] UcGucError program_wopcm();
  [[nodiscard]] UcGucError minimal_load();
  [[nodiscard]] UcGucError full_load(bool first);
  [[nodiscard]] UcGucError boot(const UcBootOptions& options, bool with_huc);
  [[nodiscard]] UcGucError fail(UcGucStep step, UcGucError error);
  void after_boot_extras();
  void sanitize();
  void set_phase(UcGucPhase phase) { __atomic_store_n(&phase_, static_cast<uint8_t>(phase), __ATOMIC_RELEASE); }
  [[nodiscard]] UcGucError reload_locked(bool reset_gt);

  driver::IRegisterSpace& gt_;
  driver::ITimeSource& time_;
  IUcGgtt& ggtt_;
  IUcForcewake& forcewake_;
  driver::IFirmwareSource* firmware_source_;
  IUcGucOwner& owner_;
  const UcPlatform platform_;
  const UcGucOptions options_;
  const uint64_t floor_;

  UcMmioTransport mmio_;
  UcCtChannel ct_;
  UcGucInterrupts interrupts_;
  UcLoader loader_;
  UcFirmware guc_fw_, huc_fw_, gsc_fw_;
  UcAds minimal_ads_, ads_;
  UcHwconfig hwconfig_;
  UcGucLog log_;
  Optional<UcSlpc> slpc_;
  UcEngineActivity activity_;
  UcHuc huc_;
  UcWopcmLayout wopcm_;
  UcFusedFrequencies fused_;
  bool have_fused_ = false;
  UcGucGtDescription description_;
  bool golden_recorded_ = false;
  bool slpc_wanted_ = false;

  kernel::Mutex lifecycle_mutex_;
  uint8_t phase_ = static_cast<uint8_t>(UcGucPhase::Off);
  uint32_t reset_asked_ = 0;   // a reset was requested and recover() has not run yet (asked once per load)
  UcGucFailure failure_;
  UcGucDegraded degraded_;
  uint32_t loads_ = 0;
};

}  // namespace hardware::intel_uc
