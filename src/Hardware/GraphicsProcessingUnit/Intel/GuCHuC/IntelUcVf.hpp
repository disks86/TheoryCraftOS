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

// The GuC of one GT seen from inside an SR-IOV virtual function (docs/Hardware/Intel/GuCHuC.SrIov.md 1.1, 2, 4): the VF's counterpart of
// UcGuc. A VF never loads firmware and never touches the GuC load registers, the WOPCM, forcewake or GDRST: its GuC is running from the
// moment the device appears. init() runs the bootstrap of section 2:
//
//   1. VF2GUC_VF_RESET over MMIO, up to 10 attempts while the GuC does not answer in time;
//   2. VF2GUC_MATCH_VERSION with xe's accept rules (a repeated handshake must find the version of the first);
//   3. the configuration, one VF2GUC_QUERY_SINGLE_KLV per setting (GGTT range, LMEM on the primary GT of a discrete part, contexts,
//      doorbells, GMD_ID, group scheduling, paging engines), each checked for length and value;
//   4. the CT channel in GGTT memory inside the VF's GGTT range (the channel refuses blocks outside it);
//   5. the relay handshake with the PF driver (VF2PF_HANDSHAKE) and the run-time registers (VF2PF_QUERY_RUNTIME, pages of 16).
//
// After init() the owner submits exactly as on bare metal over ct(), with guc_ids 0..contexts-1. Events the VF object does not handle
// (submission, TLB, page faults) go to the owner; the relay's own events stay here.
//
// Interrupts (7): from graphics IP 12.50 a VF has no interrupt registers. The owner then gives the tile's UcMemirq pages in the resources;
// start_ct() registers this GuC's slots with the self-config KLVs 0x0901/0x0900 before the CT channel comes up (the VF never touches
// GUC_SG_INTR_ENABLE/MASK), and the owner calls handle_memirq() on the tile's interrupt. Below 12.50 the owner reads the GuC's vector from the
// VF's interrupt registers and calls handle_interrupt().
//
// Migration (9.2, steps 4 to 7): software interrupt 0 calls IUcVfOwner::migrated(); the owner stops submitting and calls
// recover_migration() on its worker: VF2GUC_RESFIX_START with a new non-zero marker (VF ABI 1.27 and later), the configuration queried
// again, the memirq pages, the CT channel and the GuC's memirq slots moved with the GGTT range when it moved, the owner's fix-ups (GGTT
// mappings shifted, the LRCs' status page and memirq pointers rewritten), then VF2GUC_RESFIX_DONE with the same marker; a VF_MIGRATED
// answer (migrated again meanwhile) starts over at RESFIX_START. Before VF ABI 1.27 there is no marker and no RESFIX_START. With a
// standalone media GT the owner recovers the primary GT first, then the media GT (xe: the compression data is restored on the primary GT).
//
// Threads: as UcGuc. init()/shutdown() are life-cycle calls on one worker; handle_interrupt() may run at any time (it drains the G2H ring);
// runtime_register() and config() may be read from any thread once init() returned Ok.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcCt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcMemirq.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcMmio.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcRelay.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcSriov.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_uc {

inline constexpr uint32_t kVfResetAttempts = 10;   // VF2GUC_VF_RESET is sent at most this often while the GuC does not answer in time
inline constexpr uint32_t kVfRuntimePage = 16;      // run-time register pairs asked for per VF2PF_QUERY_RUNTIME
inline constexpr uint32_t kVfRuntimeMax = 32;       // pairs kept (4.4 lists at most 15)
// 9.2 step 7 restarts the recovery for as long as the VF keeps being migrated; the unit gives up after this many rounds (status file).
inline constexpr uint32_t kVfRecoveryAttempts = 16;

enum class UcVfStatus : uint8_t {
  Ok,
  NotVf,            // VF_CAP_REG does not report a VF, or the platform has no SR-IOV
  Transport,        // an MMIO exchange failed (mmio_status(), error and hint in failure())
  ResetTimeout,     // VF2GUC_VF_RESET got no answer in 10 attempts
  ProtocolError,    // a malformed answer (MBZ bits, a GuC major above the one asked for, bad relay replies)
  NoPackage,        // the GuC speaks another VF ABI major: the firmware is unusable
  TooOld,           // the GuC's VF ABI is below the minimum (xe: "key not available")
  RemoteChanged,    // a repeated handshake or query found another version, GGTT size, LMEM size, context or doorbell count
  NotProvisioned,   // GGTT size, LMEM size or number of contexts is 0
  Overflow,         // a KLV answer longer than its key's value
  NoData,           // a KLV answer shorter than its key's value
  BadValue,         // a value out of its range (group scheduling not 0/1, a GGTT range that is not 4 KiB aligned or wraps)
  OutOfMemory,      // no GGTT memory for the CT buffers inside the VF's range
  Ct,               // the CT channel did not come up (ct_status())
  Relay,            // the relay to the PF failed (relay_status(), error and hint in failure())
  WrongPhase,
  NoMemirq,         // graphics IP 12.50 or later and no memirq pages in the resources: the VF has no other interrupt source
  Memirq,           // the memirq pages could not be moved or the GuC did not take its slots (memirq in failure())
  NotSupported,     // a migration recovery without memirq (software interrupt 0 cannot arrive)
  Owner,            // the owner's post-migration fix-ups failed
  MigrationLoop,    // RESFIX_DONE answered VF_MIGRATED kVfRecoveryAttempts times in a row
};
const char* uc_vf_status_name(UcVfStatus status);

enum class UcVfStep : uint8_t { None, Detect, Reset, Version, Config, Memirq, Ct, Handshake, Runtime, ResfixStart, Fixups, ResfixDone };

struct UcVfConfig {
  uint64_t ggtt_start = 0, ggtt_size = 0;
  uint64_t lmem_size = 0;           // discrete parts, primary GT only (0 elsewhere)
  uint32_t contexts = 0, doorbells = 0;
  bool has_gmd_id = false;          // queried (graphics IP 12.70 and later) and answered
  uint32_t gmd_id = 0;
  bool has_group_scheduling = false;   // VF ABI 1.26 and later
  bool group_scheduling = false;
  bool has_paging_engines = false;  // VF ABI 1.36 and later
  uint32_t paging_engines = 0;
};

struct UcVfFailure {
  UcVfStep step = UcVfStep::None;
  UcMmioStatus mmio = UcMmioStatus::Ok;
  UcCtStatus ct = UcCtStatus::Ok;
  UcRelayStatus relay = UcRelayStatus::Ok;
  UcMemirqStatus memirq = UcMemirqStatus::Ok;
  uint16_t error = 0, hint = 0;     // the GuC's or the PF's failure answer
  uint16_t key = 0;                 // Config: the KLV key that failed
  UcVfAbiVersion offered;           // Version: what the GuC answered to the query with all fields 0 (all 0 when that failed too)
};

struct UcVfRuntimeRegister {
  uint32_t offset = 0, value = 0;
};

class IUcVfOwner {
 public:
  // An event the VF object does not handle itself (submission, TLB, page faults). CT receive path.
  virtual void on_guc_event(uint16_t action, uint32_t data0, ArrayView<const uint32_t> payload) = 0;
  virtual void on_fast_request_failed(uint16_t fence, uint16_t action, uint16_t error, uint16_t hint) = 0;
  // The CT channel broke: the VF must be bootstrapped again (init() after shutdown()). CT receive path.
  virtual void reset_requested() = 0;
  // A relay message from the PF is queued: schedule a worker that calls relay().process_incoming(). CT receive path.
  virtual void relay_work_ready() = 0;
  // Software interrupt 0 of the GuC: the VF was migrated (9). Stop submitting and schedule a worker that calls recover_migration().
  // Interrupt path.
  virtual void migrated() = 0;
  // 9.2 step 5, inside recover_migration() on the worker: shift every GGTT mapping by `ggtt_shift` bytes (new start - old start; 0 when
  // the range did not move) and fix the GGTT addresses inside context images: each LRC's hardware status page pointer, and, when
  // `memirq_moved`, the memirq pointers of the default contexts (uc_memirq_program_lrc with UcMemirq::engine_lrc). False on failure.
  [[nodiscard]] virtual bool migration_fixups(int64_t ggtt_shift, bool memirq_moved) = 0;

 protected:
  ~IUcVfOwner() = default;
};

struct UcVfResources {
  driver::IRegisterSpace* gt = nullptr;   // the VF's own register space (its BAR)
  driver::ITimeSource* time = nullptr;
  IUcGgtt* ggtt = nullptr;                // places blocks inside the VF's GGTT range (UcVfConfig)
  // The tile's memirq pages (7), initialised by the owner inside the VF's GGTT range; required from graphics IP 12.50 (uc_guc_uses_memirq),
  // null below it. Shared by the primary and the media GT's objects.
  UcMemirq* memirq = nullptr;
};

class UcVfGuc final : private IUcCtListener, private IUcRelayService {
 public:
  UcVfGuc(const UcVfResources& resources, IUcVfOwner& owner, const UcPlatform& platform);
  UcVfGuc(const UcVfGuc&) = delete;
  UcVfGuc& operator=(const UcVfGuc&) = delete;

  // Section 2, steps 1 to 5. Again after shutdown() (a reset): the handshake must then find the same version and configuration sizes.
  [[nodiscard]] UcVfStatus init();
  // CT down (HOST2GUC_CONTROL_CTB(0) when `tell_guc`), waiting relay requests ended.
  void shutdown(bool tell_guc);
  // The GuC's interrupt vector (from the VF's interrupt registers or from memirq, 7.3).
  void handle_interrupt(uint16_t vector);
  // 7.3 for this GT's GuC: when its memirq source byte is set, the vector is handled (the G2H ring is always drained) and software
  // interrupt 0 cleared after it. Returns whether the GuC's unit fired. Interrupt path.
  bool handle_memirq();

  // --- 9 Migration
  // Memirq and VF ABI 1.27 or later (9).
  bool migration_supported() const { return memirq_ != nullptr && uc_vf_abi_at_least(version_, 1, 27); }
  // Software interrupt 0 is still set in the memirq page (a recovery is due or running).
  bool migration_pending() const { return memirq_ != nullptr && memirq_->guc_migration_pending(platform_); }
  // 9.2 steps 4 to 7, on the owner's worker while it submits nothing.
  [[nodiscard]] UcVfStatus recover_migration();
  uint32_t recoveries() const { return recoveries_; }
  uint16_t last_marker() const { return last_marker_; }

  // The steps on their own (init() runs them in order).
  [[nodiscard]] UcVfStatus reset_guc_state();
  [[nodiscard]] UcVfStatus match_version();
  [[nodiscard]] UcVfStatus query_config();
  [[nodiscard]] UcVfStatus start_ct();
  [[nodiscard]] UcVfStatus relay_handshake();
  [[nodiscard]] UcVfStatus query_runtime();

  bool running() const { return __atomic_load_n(&running_, __ATOMIC_ACQUIRE) != 0; }
  const UcVfConfig& config() const { return config_; }
  // Where the GGTT range moved by on the last repeated query (9.2 step 5): new start - old start; 0 the first time.
  int64_t ggtt_shift() const { return ggtt_shift_; }
  const UcVfAbiVersion& version() const { return version_; }
  uint16_t relay_major() const { return relay_major_; }
  uint16_t relay_minor() const { return relay_minor_; }
  const UcVfFailure& failure() const { return failure_; }
  // A run-time register the PF served (4.4); 0 for any other register.
  uint32_t runtime_register(uint32_t offset) const;
  uint32_t runtime_count() const { return runtime_count_; }

  UcMmioTransport& mmio() { return mmio_; }
  // Valid once start_ct() succeeded.
  UcCtChannel* ct() { return ct_.has_value() ? &*ct_ : nullptr; }
  UcRelay* relay() { return relay_.has_value() ? &*relay_ : nullptr; }

 private:
  // IUcCtListener
  void on_event(uint16_t action, uint32_t data0, ArrayView<const uint32_t> payload) override;
  void on_fast_request_failed(uint16_t fence, uint16_t action, uint16_t error, uint16_t hint) override;
  void on_broken(UcCtBreak reason) override;
  // IUcRelayService: the PF sends VFs no requests (xe); anything that comes is refused.
  UcRelayAnswer serve(uint32_t origin, ArrayView<const uint32_t> message, ArrayView<uint32_t> response) override;
  void relay_work_ready() override { owner_.relay_work_ready(); }

  [[nodiscard]] UcVfStatus fail(UcVfStep step, UcVfStatus status);
  [[nodiscard]] UcVfStatus mmio_failed(UcVfStep step, UcMmioStatus status, const UcMmioReply& reply);
  [[nodiscard]] UcMmioStatus version_query(const UcVfAbiVersion& wanted, UcVfAbiVersion* found, UcMmioReply* reply);
  [[nodiscard]] UcVfStatus query_klv(uint16_t key, uint32_t dwords, uint32_t* value);
  [[nodiscard]] UcVfStatus register_memirq();
  [[nodiscard]] UcVfStatus resfix(uint16_t action, uint16_t marker, UcVfStep step);

  driver::IRegisterSpace& gt_;
  driver::ITimeSource& time_;
  IUcGgtt& ggtt_;
  UcMemirq* const memirq_;
  IUcVfOwner& owner_;
  const UcPlatform platform_;
  UcMmioTransport mmio_;
  Optional<UcCtChannel> ct_;
  Optional<UcRelay> relay_;
  uint64_t ct_floor_ = 0, ct_top_ = 0;   // the range the channel was built for
  uint64_t memirq_registered_ = 0;       // the memirq page the GuC was given (0: none yet)
  uint8_t marker_counter_ = 0;           // RESFIX markers are 1 + this (never 0)
  uint16_t last_marker_ = 0;
  uint32_t recoveries_ = 0;

  kernel::Mutex lifecycle_mutex_;
  uint32_t running_ = 0;
  bool handshaken_ = false;          // a version was agreed before (repeated handshakes must find it again)
  bool configured_ = false;          // a configuration was read before
  UcVfAbiVersion version_;
  UcVfConfig config_;
  int64_t ggtt_shift_ = 0;
  uint16_t relay_major_ = 0, relay_minor_ = 0;
  UcVfRuntimeRegister runtime_[kVfRuntimeMax];
  uint32_t runtime_count_ = 0;
  UcVfFailure failure_;
};

}  // namespace hardware::intel_uc
