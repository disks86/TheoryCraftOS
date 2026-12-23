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

// The PF side of SR-IOV on one GT (docs/Hardware/Intel/GuCHuC.SrIov.md 3, 4, 5): what the PF driver tells the GuC about its VFs and what
// it serves them over the relay.
//
//   3.1/3.2/3.3  provisioning: the VF configuration KLV buffer (uc_pf_build_vf_config(), every range of 3.2 checked), the push order
//                (UPDATE_VF_CFG(vfid, 0, 0) to clear, then one UPDATE_VF_CFG with everything), the applied-count check; the PF itself
//                (VFID 0) gets the whole GGTT outside the WOPCM;
//   3.4          the global vGT policies (UPDATE_VGT_POLICY) and, on graphics IP 12.00, GUEST_GTT_UPDATE_EN in VIRTUAL_CTRL_REG;
//   3.2          adverse events (GUC2PF_ADVERSE_EVENT): counted per VF and threshold;
//   4.2/4.3/4.4  the relay service: VF2PF_HANDSHAKE (relay version negotiation), VF2PF_QUERY_RUNTIME (the 4.4 registers, read once at
//                start), the debug test loop (only with set_debug_relay(true)); everything else is refused;
//   5            uc_pf_fair_share(): contiguous context and doorbell ranges and GGTT/LMEM shares for n VFs with xe's spares kept for the PF.
//
// Events reach this object through on_event() (the owner forwards the GuC events UcGuc does not handle); the relay's worker runs
// process_relay(). Life-cycle calls (enable, provision, policies) come from one worker; on_event() from the CT receive path.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcCt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFirmwareImage.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcRelay.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcSriov.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_uc {

enum class UcPfStatus : uint8_t {
  Ok,
  BadVf,           // a VF number outside 1..enabled VFs (0 where the PF itself is not allowed)
  BadConfig,       // a value outside its range (3.2): bad_key() names the KLV
  NotSupported,    // no SR-IOV on this platform, or no run-time register list for its graphics IP (4.4)
  OutOfMemory,     // no GGTT memory for the KLV buffer
  Transport,       // the CT exchange failed (ct_status())
  Rejected,        // the GuC applied fewer KLVs than were sent ("a key was rejected": the configuration is invalid)
  WrongPhase,
};
const char* uc_pf_status_name(UcPfStatus status);

inline constexpr uint32_t kUcMaxEngineGroups = 8;
inline constexpr uint32_t kUcMaxGucEngineClasses = 8;   // GuC engine classes 0..7 (render, video, video enhance, copy, other, compute, ...)

// Ranges of 3.2 and the caps xe applies.
inline constexpr uint32_t kUcVfMaxContexts = 65535;
inline constexpr uint32_t kUcVfMaxDoorbells = 255;
inline constexpr uint32_t kUcGucIdSpace = 65536;          // guc_ids 0..65535 (first context id + count must fit)
inline constexpr uint32_t kUcDoorbellSpace = 256;
inline constexpr uint32_t kUcVfMaxExecQuantumMs = 100'000;
inline constexpr uint32_t kUcVfMaxPreemptTimeoutUs = 100'000'000;
inline constexpr uint64_t kUcLmttPageBytes = 2ull << 20;   // LMEM sizes are multiples of the 2 MiB LMTT page
inline constexpr uint64_t kUcGgtt64kAlignment = 64ull << 10;
enum class UcVfPriority : uint8_t { Low = 0, Normal = 1, High = 2 };

// Thresholds of 3.2, in KLV key order 0x8A03..0x8A08, then 0x8A0D (firmware 70.53 and later).
enum class UcVfThreshold : uint8_t { CatError, EngineReset, PageFault, H2gStorm, IrqStorm, DoorbellStorm, MultiLrc, Count };
inline constexpr uint32_t kUcVfThresholds = static_cast<uint32_t>(UcVfThreshold::Count);
uint16_t uc_vf_threshold_key(UcVfThreshold threshold);

// What one VF gets on one GT. A zero GGTT size, LMEM size, context or doorbell count leaves that resource unprovisioned (its KLVs are
// left out, except the counts, which are always sent: xe's partial provisioning).
struct UcVfProvisioning {
  uint64_t ggtt_start = 0, ggtt_size = 0;   // on the media GT: the primary GT's numbers (the primary GT owns the GGTT)
  uint64_t lmem_size = 0;                   // discrete parts, primary GT only
  uint32_t first_context = 0, contexts = 0;
  uint32_t first_doorbell = 0, doorbells = 0;
  uint32_t tile_mask = 0;                   // 0: the KLV is not sent (single-tile parts)
  uint32_t exec_quantum_ms = 0;             // 0 = unlimited
  uint32_t preempt_timeout_us = 0;          // 0 = unlimited
  uint8_t group_count = 0;                  // engine groups configured (3.4): per-group arrays instead of the two single values
  uint32_t group_exec_quantum_ms[kUcMaxEngineGroups] = {};
  uint32_t group_preempt_timeout_us[kUcMaxEngineGroups] = {};
  UcVfPriority priority = UcVfPriority::Low;
  uint32_t thresholds[kUcVfThresholds] = {};
};

struct UcPfBuildContext {
  bool discrete = false, media_gt = false;
  bool ggtt_64k = false;          // the part needs 64 KiB GGTT pages: GGTT start and size 64 KiB aligned
  bool sched_if_idle = false;     // the vGT policy in force (the default priority is Normal with it, Low without)
  UcVersion guc;                  // the GuC firmware release (the multi-LRC threshold needs 70.53)
};

inline constexpr uint32_t kUcVfConfigMaxDwords = 64;

// Writes the KLVs of one full push (3.3 step 2) to `out`: GGTT start and size; first context id and count; first doorbell id and count;
// LMEM size; tile mask; the per-group quantum/timeout arrays or the single quantum and timeout; the priority (when it differs from the
// default); the thresholds. Returns BadConfig (and the key in `bad_key`) for a value outside its range of 3.2.
[[nodiscard]] UcPfStatus uc_pf_build_vf_config(const UcVfProvisioning& vf, const UcPfBuildContext& context, ArrayView<uint32_t> out,
                                               uint32_t* dwords, uint32_t* klvs, uint16_t* bad_key);

// Global vGT policies (3.4).
struct UcVgtPolicies {
  bool sched_if_idle = false;
  uint32_t adverse_sample_period_ms = 0;
  bool reset_after_vf_switch = false;
  bool send_engine_groups = false;   // send 0x8004 (an empty value turns grouping off)
  uint8_t group_count = 0;           // 0..8
  uint8_t classes = 0;               // GuC engine classes per group, 1..8
  uint32_t group_masks[kUcMaxEngineGroups][kUcMaxGucEngineClasses] = {};   // engine-instance mask per class
};
inline constexpr uint32_t kUcVgtPolicyMaxDwords = 2 + 2 + 2 + 1 + kUcMaxEngineGroups * kUcMaxGucEngineClasses;
[[nodiscard]] UcPfStatus uc_pf_build_vgt_policies(const UcVgtPolicies& policies, ArrayView<uint32_t> out, uint32_t* dwords, uint32_t* klvs);

// --- 5 Fair shares (xe keeps at least these for the PF).
inline constexpr uint64_t kUcPfSpareGgtt = 64ull << 20;
inline constexpr uint32_t kUcPfSpareContexts = 256;
inline constexpr uint32_t kUcPfSpareDoorbells = 0;
inline constexpr uint64_t kUcPfSpareLmem = 128ull << 20;

struct UcPfResources {
  uint64_t ggtt_start = 0, ggtt_end = 0;   // the GGTT the VFs may share (above the WOPCM, below the GuC's top)
  uint32_t contexts = kUcGucIdSpace;       // guc_ids of the GT
  uint64_t lmem = 0;                       // device-local memory the VFs may share (discrete, primary GT)
  bool ggtt_64k = false;
};
// Splits the resources into `vfs` equal contiguous shares after the PF's spares: VF n (1-based) gets contexts
// [spare + (n - 1) x share, ...), GGTT [start + spare + (n - 1) x share, ...) aligned to 4 KiB (64 KiB with ggtt_64k), LMEM shares in
// 2 MiB units, and no doorbells (xe gives doorbells only on request). False when a share would be empty.
[[nodiscard]] bool uc_pf_fair_share(const UcPfResources& resources, uint32_t vfs, uint32_t vf, UcVfProvisioning* out);

class IUcPfOwner {
 public:
  // A relay message from a VF is queued: schedule a worker that calls process_relay(). CT receive path.
  virtual void relay_work_ready() = 0;

 protected:
  ~IUcPfOwner() = default;
};

struct UcPfOptions {
  uint32_t vfs = 0;                 // VFs enabled (1..63)
  bool disclose_relay_errors = false;
  bool debug_relay = false;         // serve the 0xDEB1 test loop (debug builds of xe only)
};

class UcPfSriov final : private IUcRelayService {
 public:
  // `ct` is the PF GuC's channel; GGTT blocks for KLV buffers come from [ggtt_floor, ggtt_top).
  UcPfSriov(driver::IRegisterSpace& gt, driver::ITimeSource& time, UcCtChannel& ct, IUcGgtt& ggtt, IUcPfOwner& owner, const UcPlatform& platform,
            const UcVersion& guc, uint64_t ggtt_floor, uint64_t ggtt_top, const UcPfOptions& options);
  UcPfSriov(const UcPfSriov&) = delete;
  UcPfSriov& operator=(const UcPfSriov&) = delete;

  // Reads the run-time registers (4.4) and, on graphics IP 12.00, sets GUEST_GTT_UPDATE_EN (3.4). NotSupported without SR-IOV or a list.
  [[nodiscard]] UcPfStatus enable();

  // 3.3: clear, then one full push, then the applied-count check. `vfid` 1..vfs.
  [[nodiscard]] UcPfStatus provision(uint32_t vfid, const UcVfProvisioning& vf);
  // UPDATE_VF_CFG(vfid, 0, 0): every setting of that VF cleared. `vfid` 0..vfs.
  [[nodiscard]] UcPfStatus clear(uint32_t vfid);
  // The PF itself (VFID 0): GGTT start and size covering [ggtt_start, ggtt_start + size) (the whole GGTT outside the WOPCM).
  [[nodiscard]] UcPfStatus provision_pf(uint64_t ggtt_start, uint64_t ggtt_size);
  // 3.4 (and the default priority the next pushes compare against).
  [[nodiscard]] UcPfStatus set_policies(const UcVgtPolicies& policies);

  // CT receive path: true when the event was this object's (relay, adverse event).
  bool on_event(uint16_t action, uint32_t data0, ArrayView<const uint32_t> payload);
  // Worker: serves the queued relay messages.
  void process_relay() { relay_.process_incoming(); }

  UcRelay& relay() { return relay_; }
  uint16_t bad_key() const { return bad_key_; }
  UcCtStatus ct_status() const { return ct_status_; }
  uint32_t applied() const { return applied_; }   // the GuC's applied count of the last push
  // Adverse events counted per VF (1..63) and threshold.
  uint32_t adverse_events(uint32_t vfid, UcVfThreshold threshold) const;
  // The relay version negotiated with a VF (0.0: none yet).
  bool negotiated(uint32_t vfid, uint16_t* major, uint16_t* minor) const;
  // Drops what the PF keeps about a VF (its FLR, 6.2 step 4): relay state, negotiated version, adverse-event counters.
  void forget(uint32_t vfid);
  uint32_t runtime_count() const { return runtime_count_; }

 private:
  UcRelayAnswer serve(uint32_t origin, ArrayView<const uint32_t> message, ArrayView<uint32_t> response) override;
  void relay_work_ready() override { owner_.relay_work_ready(); }
  [[nodiscard]] UcPfStatus send_klvs(uint16_t action, bool with_vfid, uint32_t vfid, ArrayView<const uint32_t> klvs, uint32_t count);
  UcRelayAnswer serve_handshake(uint32_t vfid, ArrayView<const uint32_t> message, ArrayView<uint32_t> response);
  UcRelayAnswer serve_runtime(uint32_t vfid, ArrayView<const uint32_t> message, ArrayView<uint32_t> response);
  UcRelayAnswer serve_testloop(uint32_t vfid, ArrayView<const uint32_t> message, ArrayView<uint32_t> response);

  driver::IRegisterSpace& gt_;
  driver::ITimeSource& time_;
  UcCtChannel& ct_;
  IUcGgtt& ggtt_;
  IUcPfOwner& owner_;
  const UcPlatform platform_;
  const UcVersion guc_;
  const uint64_t floor_, top_;
  const UcPfOptions options_;
  UcRelay relay_;

  kernel::Mutex lifecycle_mutex_;
  bool sched_if_idle_ = false;
  uint16_t bad_key_ = 0;
  UcCtStatus ct_status_ = UcCtStatus::Ok;
  uint32_t applied_ = 0;
  uint32_t runtime_offsets_[sizeof(sriov::UcRuntimeList::offsets) / sizeof(uint32_t)] = {};
  uint32_t runtime_values_[sizeof(sriov::UcRuntimeList::offsets) / sizeof(uint32_t)] = {};
  uint32_t runtime_count_ = 0;
  bool runtime_ready_ = false;

  // Per VF (index = VFID; 0 unused): touched by the relay worker and the CT receive path.
  mutable kernel::Mutex vf_mutex_;
  struct VfState {
    uint16_t relay_major = 0, relay_minor = 0;
    uint32_t adverse[kUcVfThresholds] = {};
    uint64_t testloop_last_us = 0;   // the debug test loop's last reply (BUSY and RETRY are answered within 2 x 2.5 s of it)
    bool testloop_seen = false;
  };
  VfState vf_[kUcMaxVfs + 1];
};

}  // namespace hardware::intel_uc
