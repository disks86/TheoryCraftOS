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

// The GuC and HuC of a Gen9 GT (docs/Hardware/Intel/Gen9Skylake.md 8 and 15.9, checklist I7), through the GuCHuC unit's UcGuc
// (docs/Hardware/Intel/GuCHuC.md 7.1, 15.3). On Gen9 both are optional: rendering, compute and video run on execlists without them,
// and the GuC is loaded only to authenticate the HuC for the HuC-assisted media paths (15.9). The GT loads them only when its options
// ask for it (IntelSklGtOptions::uc.load, off by default as in the reference).
//
// What section 8 gives for Gen9, and who applies it:
//   - the files (8: skl_/bxt_/kbl_/glk_/cml_ GuC 70.1.1 and HuC 2.0.0 or 4.0.0; Coffee Lake the kbl files; Comet Lake the cml files from
//     revision 5, the kbl files below): selected by the GuCHuC unit from the platform built here (make_skl_uc_platform); skl_uc_files()
//     is the table of section 8, for the status text and the tests;
//   - the 1 MiB WOPCM with 24 KiB reserved on LP, the partition of steps 1 to 5 and the Gen9 layout checks, GUC_WOPCM_SIZE and
//     DMA_GUC_WOPCM_OFFSET written once and read back (with bit 1 when the GuC loads the HuC): the GuCHuC unit (IntelUcWopcm);
//   - before the upload GUC_SHIM_CONTROL = 0x8607, the doorbell bit of GT_PM_CONFIG (0x13816C, LP 0x138140), MISCCPCTL bit 4 and
//     GUC_ARAT_C6DIS = 0x1FF: the GuCHuC unit (UcLoader::prepare_shim) from the platform;
//   - "the upload may fail spuriously on Gen9: try up to 3 times, resetting the GuC between attempts": here (start(), resume() and
//     after_gt_reset() each make up to kUploadAttempts attempts; every attempt begins with the GuC reset of GDRST bit 5);
//   - GGTT addresses the GuC reads lie at or above the WOPCM size and below 0xFEE00000: IntelSklUcGgtt places every block so, and the GT
//     configures its GGTT with the GuC top (IntelSklGgttOptions::guc);
//   - the GuC-to-host interrupt: bank 2 bits 31:16 of the GT interrupts (14; GuCHuC.md 5.1: GUC2HOST is bit 31), enabled by the GT through
//     IntelSklInterrupts::set_guc_events while the GuC runs and handed to interrupt();
//   - HUC_STATUS2 (0xD3B0) bit 7, the HuC authenticated by the GuC: read by the GuCHuC unit's UcHuc and by huc_authenticated().
//
// What only this unit knows is supplied through IUcGucOwner:
//   - discovery (GuCHuC.md 7.1 step 5): Gen9 has no hardware configuration table; the engines the topology has, each with its GuC class,
//     physical and logical instance and MMIO base, and the registers the GuC restores after an engine reset (GuCHuC.md 8.4): the engine's
//     workaround list of 16.3 (masked registers flagged, steered ones with the default steering of 6.3) and its twelve FORCE_TO_NONPRIV
//     slots (16.4); the slice count for generic_gt_sysinfo;
//   - the golden contexts (7.1 step 6.5): one image per engine class, from the GT (IIntelSklUcHost): the render class's is the golden
//     render context of 7.1 step 10, the others the class's kernel context image as the GT built it;
//   - resets: the GuC never resets the GT itself. A crash, a fatal error or a broken channel asks the host (IIntelSklUcHost) for the full
//     GT reset of 15.6; the GT runs one and calls after_gt_reset(), which reloads the GuC (UcGuc::recover, whose GT reset step is the one
//     the GT has just done).
//
// Threading: start, stop, suspend, resume and after_gt_reset come from the GT's life-cycle (one at a time). interrupt() and poll() run in
// the GT's interrupt thread half or its wait loops; UcGuc allows them at any time. The IUcGucOwner callbacks marked "CT receive path"
// only set atomics and call the host's uc_reset_wanted() / uc_work_wanted(), which must not take a lock.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklWorkarounds.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcGuc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgtt.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_skl {

// Section 8: the Gen9 register values of the steps before the upload (applied by the GuCHuC unit; kept here so that the tests hold the
// two readings together), and the HuC status of GuCHuC.md 5.4.
namespace guc {
inline constexpr uint32_t kShimControl = 0xC064;
inline constexpr uint32_t kShimControlGen9 = 0x8607;     // bits 0, 1, 2, 9, 10, 15
inline constexpr uint32_t kGtPmConfigBigCore = 0x13816C;
inline constexpr uint32_t kGtPmConfigLp = 0x138140;
inline constexpr uint32_t kGtPmConfigDoorbell = 1u << 0;
inline constexpr uint32_t kMisccpctl = 0x9424;
inline constexpr uint32_t kMisccpctlGucDopClockGate = 1u << 4;
inline constexpr uint32_t kAratC6dis = 0xA178;
inline constexpr uint32_t kAratC6disGen9 = 0x1FF;
inline constexpr uint32_t kWopcmSize = 0xC050;            // bits 31:12 the size, bit 0 locked
inline constexpr uint32_t kWopcmSizeLocked = 1u << 0;
inline constexpr uint32_t kWopcmOffset = 0xC340;          // bits 31:14 the base, bit 0 valid, bit 1 the GuC loads the HuC
inline constexpr uint32_t kWopcmOffsetValid = 1u << 0;
inline constexpr uint32_t kWopcmOffsetHucAgent = 1u << 1;
inline constexpr uint32_t kWopcmBytes = 1u << 20;
inline constexpr uint32_t kLpContextReserve = 24u * 1024;
inline constexpr uint64_t kGgttTop = 0xFEE00000u;
inline constexpr uint32_t kHucStatus2 = 0xD3B0;
inline constexpr uint32_t kHucVerified = 1u << 7;
inline constexpr uint32_t kGdrstGuc = 1u << 5;            // GDRST (0x941C) bit 5 resets the GuC on Gen9
inline constexpr uint32_t kUploadAttempts = 3;
// Bank 2 of the GT interrupts carries the GuC's 16-bit vector in bits 31:16 (14); GUC2HOST is the vector's bit 15.
inline constexpr uint16_t kInterruptVector = intel_uc::kGucIntrGuc2Host;
}  // namespace guc

// The files of section 8 for a device.
struct SklUcFiles {
  const char* guc = "";
  const char* huc = "";
};
SklUcFiles skl_uc_files(const IntelSklIdentity& identity);

// The GuCHuC unit's description of a Gen9 GT: the platform, graphics and media IP 9.0, the stepping, the PCI identity, a render engine.
intel_uc::UcPlatform make_skl_uc_platform(const IntelSklIdentity& identity);
// The lowest GGTT address an object the GuC reads may have: the 1 MiB WOPCM (8: nothing below the GuC region size, which is smaller).
uint64_t skl_guc_ggtt_floor(const IntelSklIdentity& identity);
// The size of an engine's context image as the ADS golden context takes it, and its leading register-state block (the per-process
// status page and the register-state page, 7.3).
uint32_t skl_golden_image_bytes(const IntelSklIdentity& identity, Engine engine);
inline constexpr uint32_t kSklRegisterStateBytes = 2 * 4096;

// ---------------------------------------------------------------- what the GuC unit needs from the GT

// GGTT memory for the GuC (IUcGgtt): DMA memory below 2^39 (4), bound into the GGTT at or above the WOPCM and below 0xFEE00000, zeroed and
// written back to memory before the GuC can see it. At most kBlocks blocks at once.
class IntelSklUcGgtt final : public intel_uc::IUcGgtt {
 public:
  static constexpr uint32_t kBlocks = 24;
  IntelSklUcGgtt(intel_mem::IntelMemGgtt& ggtt, allocators::IAllocator& allocator) : ggtt_(ggtt), allocator_(allocator) {}
  ~IntelSklUcGgtt();
  IntelSklUcGgtt(const IntelSklUcGgtt&) = delete;
  IntelSklUcGgtt& operator=(const IntelSklUcGgtt&) = delete;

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
  void free_slot(Slot& slot);

  intel_mem::IntelMemGgtt& ggtt_;
  allocators::IAllocator& allocator_;
  mutable kernel::Mutex mutex_;
  Slot slots_[kBlocks];
};

// Every forcewake well of the GT (IUcForcewake) through the memory-and-submission unit's forcewake object.
class IntelSklUcForcewake final : public intel_uc::IUcForcewake {
 public:
  explicit IntelSklUcForcewake(intel_mem::IntelMemForcewake& forcewake) : forcewake_(forcewake) {}
  [[nodiscard]] bool get_all() override;
  void put_all() override;

 private:
  intel_mem::IntelMemForcewake& forcewake_;
};

// What the GT does for the GuC.
class IIntelSklUcHost {
 public:
  // Copies the default image of `engine` (7.1 step 10 for the render engine; the kernel context image for the others) into `out`, which
  // is skl_golden_image_bytes() long. False when the GT has none.
  [[nodiscard]] virtual bool uc_default_image(Engine engine, ByteView out) const = 0;
  // The GuC must be reloaded after a full GT reset (15.6): the GT runs one as soon as it can, then calls after_gt_reset(). CT receive
  // path or interrupt path: no locks.
  virtual void uc_reset_wanted() = 0;
  // The GuC's log has data: the GT calls service() from its worker. CT receive path: no locks.
  virtual void uc_work_wanted() = 0;

 protected:
  IIntelSklUcHost() = default;
  ~IIntelSklUcHost() = default;
};

struct IntelSklUcResources {
  driver::IRegisterSpace* mmio = nullptr;   // BAR 0 (the GuC registers lie in the register half)
  driver::ITimeSource* time = nullptr;
  allocators::IAllocator* allocator = nullptr;
  intel_uc::IUcGgtt* ggtt = nullptr;
  intel_uc::IUcForcewake* forcewake = nullptr;
  driver::IFirmwareSource* firmware = nullptr;   // null: start() reports the files missing
};

struct IntelSklUcOptions {
  bool load = false;     // 8 and 15.9: not loaded by default; the GT then never creates this object
  bool huc = true;       // load the HuC and have the GuC authenticate it (false: the GuC alone)
  uint32_t attempts = guc::kUploadAttempts;   // 8: up to three upload attempts (1 to 3)
  uint8_t log_level = 0;
  intel_uc::UcLogSections log;
};

// Why the GT runs without the GuC (or Running).
enum class SklUcState : uint8_t {
  Off,        // not wanted, or stopped
  Running,    // loaded; the HuC's state is in huc_state()
  Missing,    // no GuC file for this platform (or no firmware source)
  Failed,     // every attempt failed (failure() names the GuCHuC step); the GT runs on execlists without it
};
const char* skl_uc_state_name(SklUcState state);

class IntelSklUc final : private intel_uc::IUcGucOwner, private intel_uc::IUcLogSink {
 public:
  // Every pointer of `resources` must be set and outlive the object; `topology` is the GT's after its step 3.
  IntelSklUc(const IntelSklUcResources& resources, IIntelSklUcHost& host, const IntelSklIdentity& identity, const IntelSklTopology& topology,
             const IntelSklUcOptions& options);
  ~IntelSklUc() { stop(); }
  IntelSklUc(const IntelSklUc&) = delete;
  IntelSklUc& operator=(const IntelSklUc&) = delete;

  // GuCHuC.md 7.1 with the Gen9 values, after the GT runs (its golden render image exists). Up to options.attempts attempts while the
  // upload or the boot fails (8). Running, Missing or Failed; the GT runs whatever the result. Missing and Failed release everything.
  SklUcState start();
  // Unload: the GuC soft-reset over MMIO and every shared object given back. Idempotent.
  void stop();
  // Before the GT suspends (15.3 "Suspend"): CLIENT_SOFT_RESET over MMIO. A GuC that does not answer is reloaded from reset anyway.
  void suspend();
  // After the GT resumed: the load again (with the attempts of 8).
  SklUcState resume();
  // After the GT's full reset (15.6: the GuC was reset with it): the load again (with the attempts of 8). Failed leaves the GT on
  // execlists.
  SklUcState after_gt_reset();

  // The GuC's 16-bit vector from bank 2 bits 31:16 (14), from the GT's thread half.
  void interrupt(uint16_t vector);
  // From the GT's wait loops and its thread half: SOFT_SCRATCH(15) (crash and exception before CT exists, 8.10) and, without a
  // delivered interrupt, the G2H ring.
  void poll(bool interrupts_delivered);
  // The GT's worker: the GuC log drained when the GuC said it is filling up. Not on the CT receive path.
  void service();

  SklUcState state() const { return static_cast<SklUcState>(__atomic_load_n(&state_, __ATOMIC_ACQUIRE)); }
  // The HuC's firmware state (Running: authenticated by the GuC; HUC_STATUS2 bit 7 then reads 1).
  intel_uc::UcFirmwareState huc_state() const;
  // HUC_STATUS2 bit 7 as the hardware reports it now (false while the GuC is not running).
  bool huc_authenticated();
  // I915_PARAM_HUC_STATUS (17): 1 while the GuC authenticated the HuC; otherwise the negative errno of the HuC's state when the last
  // start, resume or recovery ended (-EOPNOTSUPP when not wanted, -ENOPKG when its file is missing, -EIO when the load failed).
  int32_t huc_user_status() const;
  const intel_uc::UcGucFailure& failure() const { return failure_; }
  const intel_uc::UcGucDegraded* degraded() const { return guc_.has_value() ? &guc_->degraded() : nullptr; }
  intel_uc::UcGuc* guc() { return guc_.has_value() ? &*guc_ : nullptr; }
  const intel_uc::UcPlatform& platform() const { return platform_; }
  // Attempts the last start, resume or recovery made (1 to options.attempts).
  uint32_t attempts() const { return attempts_; }
  uint32_t resets_asked() const { return __atomic_load_n(&resets_asked_, __ATOMIC_RELAXED); }
  uint32_t unexpected_events() const { return __atomic_load_n(&unexpected_events_, __ATOMIC_RELAXED); }
  uint32_t refused_requests() const { return __atomic_load_n(&refused_requests_, __ATOMIC_RELAXED); }
  uint64_t log_bytes() const { return __atomic_load_n(&log_bytes_, __ATOMIC_RELAXED); }
  uint32_t reloads() const { return reloads_; }
  // The register list the GuC restores for `engine` (8.4), as given to the ADS (empty for an engine the topology lacks).
  ArrayView<const intel_uc::UcMmioReg> engine_registers(Engine engine) const;

 private:
  static constexpr uint32_t kMaxEngineRegisters = IntelSklWaList::kCapacity + kNonPrivSlots;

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

  void set_state(SklUcState state) { __atomic_store_n(&state_, static_cast<uint8_t>(state), __ATOMIC_RELEASE); }
  SklUcState settle(intel_uc::UcGucError error);
  void build_engine_list();
  // An attempt failed in a way section 8 says may be spurious (the upload or the boot), so another attempt is worth making.
  bool retryable(intel_uc::UcGucError error) const;

  IntelSklUcResources resources_;
  IIntelSklUcHost& host_;
  IntelSklIdentity identity_;
  IntelSklTopology topology_;
  IntelSklUcOptions options_;
  intel_uc::UcPlatform platform_;
  Optional<intel_uc::UcGuc> guc_;
  intel_uc::UcGucFailure failure_;
  intel_uc::UcAdsEngine engines_[kEngineCount];
  uint32_t engine_count_ = 0;
  Engine engine_of_[kEngineCount] = {};     // the Engine of engines_[i]
  intel_uc::UcMmioReg registers_[kEngineCount][kMaxEngineRegisters];
  uint32_t register_count_[kEngineCount] = {};
  uint8_t state_ = static_cast<uint8_t>(SklUcState::Off);
  uint8_t huc_user_ = static_cast<uint8_t>(intel_uc::UcHucUserStatus::Disabled);   // atomic: set by settle()
  bool in_gt_reset_ = false;      // after_gt_reset() runs recover(): the GT reset it asks for has been done
  uint32_t attempts_ = 0;
  uint32_t resets_asked_ = 0;     // atomic
  uint32_t reset_pending_ = 0;    // atomic: asked and not yet handled by after_gt_reset()
  uint32_t log_pending_ = 0;      // atomic
  uint32_t unexpected_events_ = 0, refused_requests_ = 0;   // atomic
  uint64_t log_bytes_ = 0;        // atomic
  uint32_t reloads_ = 0;
};

}  // namespace hardware::intel_skl
