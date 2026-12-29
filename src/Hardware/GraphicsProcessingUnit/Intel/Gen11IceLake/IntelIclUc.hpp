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

// The GuC and HuC of a Gen11 GT (docs/Hardware/Intel/Gen11IceLake.md section 8, checklist L1), through the GuCHuC unit's UcGuc
// (docs/Hardware/Intel/GuCHuC.md 7.1, 15.3). On Gen11 both are optional: the unit submits through execlists whatever happens here, and
// the GuC is loaded only when the GT's options ask for it (IclGtOptions::uc), so that the HuC can be authenticated for the HuC-based
// HEVC/VP9 encode paths. The Gen11 values of section 8 (host-to-GuC scratch registers 0x190240 + 4n, the doorbell 0x1901F0, the GuC
// interrupt 0x8000 << 16 in 0x190038 unmasked in 0x1900E8, the HuC's authentication in 0xC1DC bit 0, the POLLCS boot flag of
// Wa_22012773006, the firmware names, the GGTT range the GuC may reach) follow from the platform description built here
// (make_icl_uc_platform) and are applied by the GuCHuC unit; this file supplies what only the family unit knows:
//
//   - discovery (GuCHuC.md 7.1 step 5): every present engine with its GuC class, physical and logical instance and MMIO base, and the
//     registers the GuC restores after an engine reset (8.4): the render engine's workaround rows of 16.2 and every engine's twelve
//     FORCE_TO_NONPRIV slots (10.7); generic_gt_sysinfo's slice count and VDBOX SFC mask;
//   - the golden contexts (7.1 step 6.5): the default images the GT captured at its step 12, one per engine class;
//   - resets: the GuC never resets the GT itself here. A crash, a fatal error or a broken channel asks the host (IIclUcHost) for the
//     full GT reset of 15.5; the GT runs it and then calls after_gt_reset(), which reloads the GuC (UcGuc::recover, whose GT reset step
//     is the one the GT has just done);
//   - the GuC's interrupt bits (class "other" instance 0 of the Gen11 tree) from the GT's thread half, and the GuC log drained there.
//
// Memory the GuC reads comes from IntelIclUcGgtt (system memory below 2^39, bound into the GGTT at or above the GuC's floor and below
// 0xFEE00000) and forcewake from IntelIclUcForcewake (every well of the GT held while the GuC unit asks).
//
// Threading: start, stop, suspend, resume and after_gt_reset run under the GT's life-cycle mutex. interrupt() and service() run in the
// GT's thread half; UcGuc allows them at any time. The IUcGucOwner callbacks marked "CT receive path" only set atomics and call the host's
// reset_wanted(), which must not take a lock.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcGuc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgtt.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_icl {

// Section 8 and 5.3: the Gen11 registers the GuCHuC unit drives for this family (kept here so the tests hold the two readings together).
inline constexpr uint32_t kGucScratch0 = 0x190240;        // host-to-GuC message registers 0x190240 + 4n, n = 0..3
inline constexpr uint32_t kGucScratchCount = 4;
inline constexpr uint32_t kGucDoorbell = 0x1901F0;        // the host writes 1 to notify the GuC
inline constexpr uint32_t kGucIntrEnable = 0x190038;      // GUC_SG_INTR_ENABLE, bits 31:16 the GuC's
inline constexpr uint32_t kGucIntrMask = 0x1900E8;        // GUC_SG_INTR_MASK, bits 31:16 the GuC's
inline constexpr uint32_t kIclGucToHost = 0x8000;         // the GuC-to-host event within the GuC's 16 bits
inline constexpr uint32_t kHucLoadInfo = 0xC1DC;          // HUC_KERNEL_LOAD_INFO: bit 0 the GuC authenticated the HuC
inline constexpr uint32_t kHucAuthenticated = 1u << 0;
inline constexpr uint32_t kGucTopAddress = 0xFEE00000;    // nothing the GuC reads lies at or above this GGTT address

// The firmware files of section 8 (the GuCHuC unit's file table selects them from the platform; the test checks both against these).
inline constexpr const char* kIclGucFile = "i915/icl_guc_70.1.1.bin";
inline constexpr const char* kEhlGucFile = "i915/ehl_guc_70.1.1.bin";   // Elkhart and Jasper Lake
inline constexpr const char* kIclHucFile = "i915/icl_huc_9.0.0.bin";
inline constexpr const char* kEhlHucFile = "i915/ehl_huc_9.0.0.bin";

// The GuCHuC unit's description of a Gen11 GT: platform, graphics and media IP 11.0, stepping, PCI identity, render engine, integrated.
intel_uc::UcPlatform make_icl_uc_platform(const IclDevice& device);
// The lowest GGTT address an object the GuC reads may have on this device (the GuCHuC unit's floor: at least the 2 MiB WOPCM of 4).
uint64_t icl_guc_ggtt_floor(const IclDevice& device);

// ---------------------------------------------------------------- what the GuC unit needs from the GT

// GGTT memory for the GuC (IUcGgtt): a DMA buffer below 2^39 (4) bound into the GGTT with a GuC placement (at or above the WOPCM, below
// 0xFEE00000), cached PTEs (the GuC snoops system memory through the GGTT on Gen11 integrated parts like the engines do: 9.1's cached
// PAT index), zeroed and written back to memory. At most kBlocks blocks at once.
class IntelIclUcGgtt final : public intel_uc::IUcGgtt {
 public:
  static constexpr uint32_t kBlocks = 24;
  IntelIclUcGgtt(intel_mem::IntelMemGgtt& ggtt, allocators::IAllocator& allocator) : ggtt_(ggtt), allocator_(allocator) {}
  ~IntelIclUcGgtt();
  IntelIclUcGgtt(const IntelIclUcGgtt&) = delete;
  IntelIclUcGgtt& operator=(const IntelIclUcGgtt&) = delete;

  [[nodiscard]] bool allocate(uint64_t bytes, intel_uc::UcMemoryPlace place, intel_uc::UcGgttBlock* out) override;
  void release(const intel_uc::UcGgttBlock& block) override;
  void cpu_wrote(ConstByteView range) override { driver::dma_clean(range); }
  void device_wrote(ConstByteView range) override { driver::dma_invalidate(range); }

  uint32_t live() const;   // blocks allocated and not released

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

// Every forcewake well of the GT (IUcForcewake) through intel_mem's forcewake object.
class IntelIclUcForcewake final : public intel_uc::IUcForcewake {
 public:
  explicit IntelIclUcForcewake(intel_mem::IntelMemForcewake& forcewake) : forcewake_(forcewake) {}
  [[nodiscard]] bool get_all() override;
  void put_all() override;

 private:
  intel_mem::IntelMemForcewake& forcewake_;
};

// What the GT does for the GuC.
class IIclUcHost {
 public:
  // The default image the GT captured for `engine` (7.1 step 12); empty when it has none.
  virtual ConstByteView uc_default_image(IclEngine engine) const = 0;
  // The GuC must be reloaded after a full GT reset (15.5): the GT runs one as soon as it can and then calls after_gt_reset(). CT
  // receive path or interrupt path: no locks.
  virtual void uc_reset_wanted() = 0;

 protected:
  IIclUcHost() = default;
  ~IIclUcHost() = default;
};

struct IclUcResources {
  driver::IRegisterSpace* mmio = nullptr;   // BAR 0
  driver::ITimeSource* time = nullptr;
  allocators::IAllocator* allocator = nullptr;
  intel_uc::IUcGgtt* ggtt = nullptr;
  intel_uc::IUcForcewake* forcewake = nullptr;
  driver::IFirmwareSource* firmware = nullptr;   // null: start() reports the files missing
};

struct IclUcOptions {
  bool load = false;     // 8: not loaded by default (the reference's choice for Gen11); the GT then never creates this object
  bool huc = true;       // load and authenticate the HuC with the GuC (false: the GuC alone)
  uint8_t log_level = 0;
  intel_uc::UcLogSections log;
};

// Why the GT runs without the GuC (or None while it runs).
enum class IclUcState : uint8_t {
  Off,        // not wanted (IclUcOptions::load false), or stopped
  Running,    // loaded; the HuC's state is in huc_state()
  Missing,    // no GuC file for this platform (or no firmware source)
  Failed,     // the load failed (failure() names the GuCHuC step); the GT runs on execlists without it
};
const char* uc_state_name(IclUcState state);

class IntelIclUc final : private intel_uc::IUcGucOwner, private intel_uc::IUcLogSink {
 public:
  // Every pointer of `resources` must be set and outlive the object; `topology` is the GT's after its step 4.
  IntelIclUc(const IclUcResources& resources, IIclUcHost& host, const IclDevice& device, const IclTopology& topology,
             const IclUcOptions& options);
  ~IntelIclUc() { stop(); }
  IntelIclUc(const IntelIclUc&) = delete;
  IntelIclUc& operator=(const IntelIclUc&) = delete;

  // GuCHuC.md 7.1 with the Gen11 values, after the GT has its default images. Running, Missing or Failed (failure() has the step); the
  // GT runs whatever the result. Missing and Failed release everything the attempt allocated.
  IclUcState start();
  // Unload: the GuC soft-reset over MMIO and every shared object given back. Idempotent.
  void stop();
  // Before the GT suspends (15.3 "Suspend"): CLIENT_SOFT_RESET; resume() reloads after the GT resumed. A GuC that did not answer is
  // treated as gone (resume reloads it from reset anyway).
  void suspend();
  IclUcState resume();
  // After the GT's full reset (15.5: the GuC firmware was lost with it): 7.1 step 6 again. Failed leaves the GT on execlists.
  IclUcState after_gt_reset();

  // The GuC's 16 interrupt bits (class 4 instance 0 of the Gen11 tree, 14.3 step 6), from the GT's thread half.
  void interrupt(uint16_t bits);
  // The thread half's follow-up: the GuC log drained when the GuC said it is filling up. Not on the CT receive path.
  void service();

  IclUcState state() const { return static_cast<IclUcState>(__atomic_load_n(&state_, __ATOMIC_ACQUIRE)); }
  // The HuC's firmware state (Running: authenticated by the GuC; HUC_KERNEL_LOAD_INFO bit 0 then reads 1).
  intel_uc::UcFirmwareState huc_state() const;
  // HUC_KERNEL_LOAD_INFO bit 0 as the hardware reports it now (false while the GuC is not running).
  bool huc_authenticated();
  // I915_PARAM_HUC_STATUS: 1 while the GuC authenticated the HuC; otherwise the negative errno of the HuC's state when the last
  // start, resume or recovery ended (-EOPNOTSUPP when it was not wanted, -ENOPKG when its file is missing, -EIO when the load failed).
  int32_t huc_user_status() const;
  const intel_uc::UcGucFailure& failure() const { return failure_; }
  const intel_uc::UcGucDegraded* degraded() const { return guc_.has_value() ? &guc_->degraded() : nullptr; }
  intel_uc::UcGuc* guc() { return guc_.has_value() ? &*guc_ : nullptr; }
  const intel_uc::UcPlatform& platform() const { return platform_; }
  // Counters for the status line and tests.
  uint32_t resets_asked() const { return __atomic_load_n(&resets_asked_, __ATOMIC_RELAXED); }
  uint32_t unexpected_events() const { return __atomic_load_n(&unexpected_events_, __ATOMIC_RELAXED); }
  uint32_t refused_requests() const { return __atomic_load_n(&refused_requests_, __ATOMIC_RELAXED); }
  uint64_t log_bytes() const { return __atomic_load_n(&log_bytes_, __ATOMIC_RELAXED); }
  uint32_t reloads() const { return reloads_; }
  // The register list the GuC restores for `engine` (8.4), as given to the ADS (empty for an engine the topology lacks).
  ArrayView<const intel_uc::UcMmioReg> engine_registers(IclEngine engine) const;

 private:
  static constexpr uint32_t kMaxEngineRegisters = 48;

  // IUcGucOwner
  [[nodiscard]] bool discover(ConstByteView hwconfig, intel_uc::UcGucGtDescription* out) override;
  [[nodiscard]] bool record_golden_contexts(intel_uc::UcAds& ads) override;
  [[nodiscard]] bool reset_gt() override;
  void guc_restarted() override;
  void reset_requested(intel_uc::UcGucResetCause cause) override;
  void on_guc_event(uint16_t action, uint32_t data0, ArrayView<const uint32_t> payload) override;
  void on_fast_request_failed(uint16_t fence, uint16_t action, uint16_t error, uint16_t hint) override;
  void log_work_ready() override;
  void gsc_load_ready() override;
  // IUcLogSink
  void on_log_data(intel_uc::UcLogSection section, ConstByteView first, ConstByteView second, bool whole) override;

  void set_state(IclUcState state) { __atomic_store_n(&state_, static_cast<uint8_t>(state), __ATOMIC_RELEASE); }
  IclUcState settle(intel_uc::UcGucError error);
  void build_engine_list();

  IclUcResources resources_;
  IIclUcHost& host_;
  IclDevice device_;
  IclTopology topology_;
  IclUcOptions options_;
  intel_uc::UcPlatform platform_;
  Optional<intel_uc::UcGuc> guc_;
  intel_uc::UcGucFailure failure_;
  intel_uc::UcAdsEngine engines_[kIclEngineCount];
  uint32_t engine_count_ = 0;
  IclEngine engine_of_[kIclEngineCount] = {};     // the IclEngine of engines_[i]
  intel_uc::UcMmioReg registers_[kIclEngineCount][kMaxEngineRegisters];
  uint32_t register_count_[kIclEngineCount] = {};
  uint8_t state_ = static_cast<uint8_t>(IclUcState::Off);
  uint8_t huc_user_ = static_cast<uint8_t>(intel_uc::UcHucUserStatus::Disabled);   // atomic: set by settle()
  bool in_gt_reset_ = false;      // after_gt_reset() runs recover(): the GT reset it asks for has been done
  uint32_t resets_asked_ = 0;     // atomic
  uint32_t reset_pending_ = 0;    // atomic: asked and not yet handled by after_gt_reset()
  uint32_t log_pending_ = 0;      // atomic
  uint32_t unexpected_events_ = 0, refused_requests_ = 0;   // atomic
  uint64_t log_bytes_ = 0;        // atomic
  uint32_t reloads_ = 0;
};

}  // namespace hardware::intel_icl
