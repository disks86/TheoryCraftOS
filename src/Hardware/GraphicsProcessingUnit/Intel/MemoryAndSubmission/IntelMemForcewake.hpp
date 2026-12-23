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

// Forcewake (docs/Hardware/Intel/MemoryAndSubmission.md 6.2): from gen 6 on most GT registers sit in power wells that turn off by
// themselves; a register is reliable only while a request for its well is acknowledged. This class owns the wells of one GT: which exist on
// the platform, their request and acknowledge registers, a reference count per well, the wake protocol with the gen 9 fallback, the gen 6
// to 8 thread-status wait, the 1 ms hold after the last user, and the reset-time clear with the Ivy Bridge ECOBUS probe.
//
// The existing intel_gt::Forcewake (IntelForcewake.hpp) drives the three gen 9 wells with a bounded read loop and no fallback; this class
// is the complete protocol for every generation and does not share its counts (see the status file).
//
// Threading: every public call takes the instance's mutex; the wake waits (up to 50 ms per step) happen under it, so a second user of a
// well that is being woken finds it awake. Not for interrupt context: the interrupt registers need no forcewake (6.1).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewakeTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_mem {

// One bit per well, the bits of the Forcewake companion's tables (fwtable::kRender, ...).
using DomainMask = uint16_t;
enum class Domain : uint8_t {
  Render = 0, Gt = 1, Media = 2,
  Vdbox0 = 3, Vdbox1, Vdbox2, Vdbox3, Vdbox4, Vdbox5, Vdbox6, Vdbox7,
  Vebox0 = 11, Vebox1, Vebox2, Vebox3,
  Gsc = 15,
};
inline constexpr uint32_t kDomainCount = 16;
constexpr DomainMask domain_bit(Domain domain) { return static_cast<DomainMask>(1u << static_cast<uint32_t>(domain)); }

enum class ForcewakeStatus : uint8_t {
  Ok,
  Timeout,    // the acknowledge did not arrive (or did not clear) in time, fallback included; the request was withdrawn
  Dead,       // an acknowledge register read all-ones: MMIO is not working (device removed or in reset)
  NoDomain,   // a well the platform does not have
};
const char* forcewake_status_name(ForcewakeStatus status);

struct ForcewakeRegisters {
  uint32_t request = 0;
  uint32_t ack = 0;
};

class IntelMemForcewake {
 public:
  // Masked request values (6.2): bit 0 is the kernel's bit, bit 15 the fallback bit.
  static constexpr uint32_t kRequestSet = 0x00010001;
  static constexpr uint32_t kRequestClear = 0x00010000;
  static constexpr uint32_t kFallbackSet = 0x80008000;
  static constexpr uint32_t kFallbackClear = 0x80000000;
  static constexpr uint32_t kKernelAck = 1u << 0;
  static constexpr uint32_t kFallbackAck = 1u << 15;
  static constexpr uint32_t kResetGen6 = 0xffff0000;    // gen 6 to 11: every bit the driver may own
  static constexpr uint32_t kResetGen12 = 0xefff0000;   // gen 12 and later: bit 12 is not a forcewake bit
  static constexpr uint64_t kAckTimeoutUs = 50'000;
  static constexpr uint64_t kAckPollUs = 10;
  static constexpr uint32_t kFallbackPasses = 10;
  static constexpr uint64_t kThreadStatusTimeoutUs = 5'000;
  static constexpr uint64_t kHoldUs = 1'000;             // a well stays awake this long after its last user
  static constexpr uint32_t kGtThreadStatus = 0x13805c;  // bits 2:0 busy (gen 6 to 8)
  static constexpr uint32_t kEcobus = 0xa180;            // bit 5: FORCEWAKE_MT_ENABLE
  static constexpr uint32_t kEcobusMtEnable = 1u << 5;
  static constexpr uint32_t kSnbRequest = 0xa18c, kSnbAck = 0x130090;
  static constexpr uint32_t kMtRequest = 0xa188, kIvbMtAck = 0x130040;

  struct Config {
    IntelMemDevice device;
    bool media_gt = false;                               // the second GT of Meteor Lake and later (its registers at + 0x380000)
    MediaEngineMask engines = {0xFF, 0x0F};              // gen 11+: which video wells exist (media_engines_from_fuse)
  };

  // `bar0` is the whole register BAR (offsets from its start); `time` is used for every wait.
  IntelMemForcewake(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const Config& config);
  IntelMemForcewake(const IntelMemForcewake&) = delete;
  IntelMemForcewake& operator=(const IntelMemForcewake&) = delete;

  ForcewakeScheme scheme() const { return scheme_; }
  // The wells this GT has. 0 on gen 2 to 5 (no wells).
  DomainMask domains() const { return present_; }
  // The request and acknowledge registers of a well (offsets from BAR 0, the media GT's offset included). False if it does not exist.
  [[nodiscard]] bool registers_of(Domain domain, ForcewakeRegisters* out) const;
  // Ivy Bridge only: true after reset() found the multi-threaded scheme disabled and fell back to the Sandy Bridge pair.
  bool ivb_fell_back() const { return ivb_fell_back_; }

  // At driver start and before suspend (6.2): clears every request register with a masked write of all the bits the driver may own (Sandy
  // Bridge: writes 0), runs the Ivy Bridge probe, and forgets every count. Returns Dead if the device does not answer (all-ones).
  [[nodiscard]] ForcewakeStatus reset();

  // Takes a reference on each well of `mask` (bits of wells the GT lacks are ignored, as for the companion's ALL), waking those that are
  // asleep. On failure nothing is held that was not held before.
  [[nodiscard]] ForcewakeStatus get(DomainMask mask);
  // Drops a reference. A well whose count reaches 0 stays awake for kHoldUs (release_idle() lets it go), so that the next access is fast.
  void put(DomainMask mask);
  // Drops a reference and lets the well sleep at once when its count reaches 0 (before suspend, on driver stop).
  void put_now(DomainMask mask);
  // Lets every unused well whose hold has expired sleep. Call it from the owner's periodic work; get() and put() also call it.
  void release_idle();
  // Wells that are awake right now (held or in their hold time), and the count of one well, for tests and diagnostics.
  DomainMask awake() const;
  uint32_t users(Domain domain) const;
  // How many wakes needed the gen 9 fallback, and how many failed.
  uint32_t fallback_wakes() const { return fallback_wakes_; }
  uint32_t failed_wakes() const { return failed_wakes_; }

 private:
  enum class WaitResult : uint8_t { Ok, Timeout, Dead };
  WaitResult wait_ack(uint32_t ack, uint32_t bit, bool set, uint64_t timeout_us);
  ForcewakeStatus wake_locked(Domain domain);
  void sleep_locked(Domain domain);
  bool fallback_locked(const ForcewakeRegisters& r, bool want_set);
  void release_idle_locked(uint64_t now);
  uint32_t gt_offset() const { return media_gt_ ? kMediaGtOffset : 0u; }

  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  IntelMemDevice device_;
  ForcewakeScheme scheme_;
  bool media_gt_;
  DomainMask present_ = 0;
  bool ivb_fell_back_ = false;

  mutable kernel::Mutex mutex_;
  DomainMask awake_ = 0;                    // acknowledged by the hardware
  uint32_t users_[kDomainCount] = {};
  uint64_t hold_until_[kDomainCount] = {};  // for wells with no user: when the hold ends
  uint32_t fallback_wakes_ = 0;
  uint32_t failed_wakes_ = 0;
};

}  // namespace hardware::intel_mem
