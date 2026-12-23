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

// GPU reset (docs/Hardware/Intel/MemoryAndSubmission.md 15.3) and hang detection (15.4):
//
//  - gen 3 / 965 and G33 / Pineview: the configuration byte 0xc0 handshakes; G4x with the VDECCLK gate; Ironlake through ILK_GDSR;
//  - gen 6 and later: GDRST with the domain bits of each generation, polled 2 ms twice (i915, before 12.70) or 5 ms once (xe), then 50 us;
//  - gen 8 and later: the streamers stopped first (STOP_RING, MODE_IDLE; Wa_22011802037's prefetch disable and forcewake-message wait on gen
//    11 and 12), the per-engine readiness handshake of RING_RESET_CTL (catastrophic error, request, ready, release), three attempts for a full
//    reset (the later ones going on without readiness), one for an engine reset; DG2's engine-by-engine reset before a full one;
//  - gen 11 and later: the SFC forced-lock rule for video engines, with Wa_14010733141's HCP path on gen 12;
//  - the Meteor Lake media GT's GSC handshake (Wa_14015076503) or the reset without the GSC when it is idle;
//  - gen 2: Unsupported (no driver ever reset those parts and nothing documents their reset registers).
//
// Everything the engines lose (section 7 from step 6 on) is re-applied by the caller afterwards (engine start, CSB reset, the running
// context's ring repair with IntelMemLogicalContext::reset_ring, the guilty context from the golden image).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_mem {

class IntelMemUncore;

struct ResetConfig {
  EngineSet engines;                               // the engines of this GT
  driver::IRegisterSpace* device_config = nullptr; // the GPU's PCI configuration space (gen 3, gen 4 and G4x: byte 0xc0)
  bool xe_flavour = false;                         // GDRST wait of the xe driver (5 ms once) instead of i915's (2 ms, twice before 12.70)
};

// What the last reset did, for the log and the tests.
struct ResetReport {
  uint32_t attempts = 0;          // GDRST attempts made (full reset: up to 3)
  uint32_t gdrst_value = 0;       // the last value written to GDRST (with any SFC bits)
  uint32_t not_ready = 0;         // engines (GDRST domain bits) that did not get ready in the last attempt
  uint32_t stop_timeouts = 0;     // engines whose streamer did not report idle after STOP_RING (the reset went on)
  uint32_t message_timeouts = 0;  // Wa_22011802037: engines whose forcewake message stayed pending
  uint32_t sfc_locked = 0;        // SFC reset bits added
};

class IntelMemReset {
 public:
  static constexpr uint32_t kGdrst = 0x941c;
  static constexpr uint32_t kConfigReset = 0xc0;                 // configuration byte (gen 3, 4, G4x)
  static constexpr uint32_t kVdecClkGateD = 0x620c, kVcpUnitClockGate = 1u << 4;
  static constexpr uint32_t kIlkGdsr = 0x12ca4;
  static constexpr uint32_t kPavpFuse1 = 0x911c;
  static constexpr uint32_t kHeciGs1 = 0x117c4c, kHeciCsr = 0x117004;
  static constexpr uint32_t kHeciGs1Reset = 1u << 0, kHeciCsrIg = 1u << 2, kHeciCsrReset = 1u << 4;
  // RING_RESET_CTL.
  static constexpr uint32_t kResetRequest = 1u << 0, kReadyForReset = 1u << 1, kCatastrophicError = 1u << 2;
  static constexpr uint32_t kPrefetchDisable = 1u << 10;          // RING_MODE, Wa_22011802037
  // Timeouts.
  static constexpr uint64_t kConfigTimeoutUs = 50'000, kConfigSettleUs = 50;
  static constexpr uint64_t kIlkTimeoutUs = 5'000;
  static constexpr uint64_t kGdrstI915TimeoutUs = 2'000, kGdrstXeTimeoutUs = 5'000, kGdrstSettleUs = 50;
  static constexpr uint64_t kReadyTimeoutUs = 700;
  static constexpr uint64_t kSfcAckTimeoutUs = 1'000;
  static constexpr uint64_t kStopBusyUs = 1'000, kStopSlowUs = 10'000;
  static constexpr uint64_t kMessageIdleTimeoutUs = 500;
  static constexpr uint64_t kGscSettleUs = 200'000;
  static constexpr uint32_t kFullResetAttempts = 3;

  IntelMemReset(IntelMemUncore& uncore, const ResetConfig& config);
  IntelMemReset(const IntelMemReset&) = delete;
  IntelMemReset& operator=(const IntelMemReset&) = delete;

  // The whole GT. Unsupported on gen 2; BadArgument on gen 3 / 4 without the configuration space; Timeout if the hardware never reported the
  // reset done (or, gen 8 and later, no attempt found the engines ready); NoWake / Dead if the GT does not answer. On the Meteor Lake media
  // GT with a GSC engine, `gsc_idle` resets every engine domain except the GSC's instead of the handshake and the full-reset bit.
  [[nodiscard]] MemStatus reset_full(bool gsc_idle = false);
  // The engines of `engines` alone (gen 8 and later; Unsupported before): stopped, made ready (one attempt: Timeout if one is not), their
  // locked SFCs added, reset through their GDRST domains, released. BadArgument for an engine this GT does not have.
  [[nodiscard]] MemStatus reset_engines(const EngineSet& engines);

  // The GDRST bit of an engine's domain on this generation (0 if it has none).
  uint32_t domain_bit(EngineClass engine_class, uint32_t instance) const;
  // Gen 11 and later: whether a video decode engine can reach an SFC (and which: its reset bit in `*sfc_bit`). `fuse` is HSW_PAVP_FUSE1 (12.55+).
  [[nodiscard]] bool vcs_has_sfc(uint32_t instance, uint32_t fuse, uint32_t* sfc_bit) const;
  [[nodiscard]] bool vecs_has_sfc(uint32_t instance, uint32_t fuse, uint32_t* sfc_bit) const;
  // Whether Wa_22011802037 (prefetch disable and the forcewake-message wait before a reset) applies.
  bool needs_message_wait() const;

  const ResetReport& report() const { return report_; }

 private:
  struct Prepared {
    uint32_t requested = 0;   // domain bits whose RESET_CTL request bit was set (released after the reset)
    uint32_t not_ready = 0;
  };
  struct SfcLock {
    uint32_t lock_reg = 0;     // the forced-lock register whose bit 0 was set (0: none)
    uint32_t reset_bit = 0;
  };
  static constexpr uint32_t kMaxSfcLocks = 16;

  [[nodiscard]] MemStatus reset_config_byte();
  [[nodiscard]] MemStatus reset_g4x();
  [[nodiscard]] MemStatus reset_ironlake();
  [[nodiscard]] MemStatus reset_gen6_full(bool gsc_idle);
  [[nodiscard]] MemStatus gdrst(uint32_t bits);
  [[nodiscard]] MemStatus stop_engines(const EngineSet& engines);
  [[nodiscard]] MemStatus prepare(const EngineSet& engines, Prepared* out);
  void release(const EngineSet& engines, uint32_t requested);
  [[nodiscard]] MemStatus lock_sfcs(const EngineSet& engines, SfcLock* locks, uint32_t* count, uint32_t* bits);
  [[nodiscard]] MemStatus lock_one(uint32_t usage_reg, uint32_t usage_bit, uint32_t lock_reg, uint32_t ack_reg, uint32_t ack_bit, bool other_engine,
                                   uint32_t reset_bit, SfcLock* locks, uint32_t* count, uint32_t* bits);
  void unlock_sfcs(const SfcLock* locks, uint32_t count);
  [[nodiscard]] MemStatus engine_reset_locked(const EngineSet& engines, bool require_ready);
  [[nodiscard]] MemStatus gsc_prepare();
  void gsc_finish();
  uint32_t domain_bits(const EngineSet& engines, bool skip_gsc) const;
  uint32_t msg_idle_register(EngineClass engine_class, uint32_t instance) const;
  [[nodiscard]] bool config_poll(uint8_t mask, uint8_t expected);

  IntelMemUncore& uncore_;
  ResetConfig config_;
  ResetReport report_;
  kernel::Mutex mutex_;   // one reset at a time
};

// ---------------------------------------------------------------- hang detection (15.4)

enum class HangVerdict : uint8_t {
  Idle,          // nothing pending
  Progressing,   // within its deadline, or past it but ACTHD / INSTDONE moved (or a request completed) since the last check
  Suspect,       // past its deadline with no earlier sample to compare: check again
  Hung,          // past its deadline and neither ACTHD nor INSTDONE moved since the last check: reset
};
enum class HangRecovery : uint8_t { EngineReset, DeviceReset };

class IntelMemHangCheck {
 public:
  IntelMemHangCheck(IntelMemUncore& uncore, EngineClass engine_class, uint32_t instance);

  // One periodic check. `completed` is the engine's last completed sequence number, `pending` whether requests are outstanding, and
  // `deadline_us` when the oldest of them should have finished (ITimeSource time). BadArgument for an engine the generation lacks.
  [[nodiscard]] MemStatus check(uint32_t completed, bool pending, uint64_t deadline_us, HangVerdict* verdict);
  // A heartbeat request is due: work is pending but nothing completed for `interval_us` (the engine may be in one long batch).
  bool heartbeat_due(uint32_t completed, bool pending, uint64_t interval_us);
  // How to recover: an engine reset from gen 8 on, the whole device before.
  HangRecovery recovery() const;
  // ACTHD (64 bits from gen 8) and INSTDONE as last sampled.
  uint64_t last_acthd() const { return acthd_; }
  uint32_t last_instdone() const { return instdone_; }

 private:
  [[nodiscard]] MemStatus sample(uint64_t* acthd, uint32_t* instdone);

  IntelMemUncore& uncore_;
  uint32_t base_ = 0;
  bool valid_ = false;
  bool sampled_ = false;
  uint64_t acthd_ = 0;
  uint32_t instdone_ = 0;
  uint32_t completed_ = 0;
  bool completed_seen_ = false;
  uint64_t last_progress_us_ = 0;
  uint32_t hb_completed_ = 0;
  bool hb_seen_ = false;
};

}  // namespace hardware::intel_mem
