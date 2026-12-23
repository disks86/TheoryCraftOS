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

// The engine interrupts that submission needs (docs/Hardware/Intel/MemoryAndSubmission.md section 14), for every generation:
//
//  - gen 2 to 4: IER/IIR/IMR (16 bits wide on gen 2), render user interrupt bit 1, G4x video user bit 25;
//  - gen 5: GTIMR/GTIIR/GTIER, render user bit 0, video user bit 5;
//  - gen 6, 7: the same GT registers (render user 0, render error 3, video user 12, blitter user 22) and the PM registers (RPS events
//    bits 6, 5, 4, 2, 1; Haswell's video enhance user interrupt in bit 10);
//  - gen 8 to 10: the four GT banks (GEN8_GT_IMR/IIR/IER(n)) with a 16-bit field per engine, the master register 0x44200;
//  - gen 11 and later: the per-class enables, the per-instance masks, the master GEN11_GFX_MSTR_IRQ, the DW registers and the
//    selector/identity handshake, the class 4 ("other") sources;
//  - every generation from 6: RING_IMR of each engine (user interrupt unmasked while someone waits, context switch and error unmasked
//    permanently in execlist mode) and RING_HWSTAM = all-ones.
//
// The interrupt tree above the GT (display, hotplug, the gen 5 to 7 DEIER master, the PCI line) belongs to the family unit. It calls
// fast_check() from its interrupt routine (register reads and writes only: no lock, no wait) and service() from the thread half
// (which may wait: the gen 11 identity poll waits up to 100 us in 1 us steps).
//
// Every engine event is reported in the per-engine 16-bit layout of section 14 (bit 0 user interrupt, bit 3 error, bit 8 context switch,
// bit 11 semaphore wait), whatever bit the generation's register uses.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_mem {

class IntelMemUncore;

// The per-engine event bits (section 14).
inline constexpr uint16_t kEventUser = 1u << 0;
inline constexpr uint16_t kEventError = 1u << 3;
inline constexpr uint16_t kEventContextSwitch = 1u << 8;
inline constexpr uint16_t kEventSemaphoreWait = 1u << 11;

// RPS events of the PM registers (15.2 step 5): the same bits on gen 6 to 10 (PM registers, GT bank 2) and in the gen 11 PM field.
inline constexpr uint16_t kPmDownTimeout = 1u << 6, kPmUpThreshold = 1u << 5, kPmDownThreshold = 1u << 4;
inline constexpr uint16_t kPmUpEiExpired = 1u << 2, kPmDownEiExpired = 1u << 1;
inline constexpr uint16_t kPmRpsEvents = kPmDownTimeout | kPmUpThreshold | kPmDownThreshold | kPmUpEiExpired | kPmDownEiExpired;

// Which engines a GT has: bit n of a class's mask = instance n.
struct EngineSet {
  uint16_t render = 0;
  uint16_t video = 0;
  uint16_t video_enhance = 0;
  uint16_t copy = 0;
  uint16_t compute = 0;
  bool gsc = false;   // the GSC engine of the Meteor Lake media GT (class 4, instance 6 in the identity)

  uint16_t of(EngineClass engine_class) const;
  bool has(EngineClass engine_class, uint32_t instance) const { return instance < 16 && ((of(engine_class) >> instance) & 1u) != 0; }
};

// The class 4 sources a gen 11 identity names (section 14).
enum class OtherSource : uint8_t { Guc = 0, PowerManagement = 1, Heci2 = 3, Crypto = 4, GscEngine = 6, MediaGuc = 16, MediaPowerManagement = 17 };

struct EngineEvent {
  EngineClass engine_class = EngineClass::Render;
  uint8_t instance = 0;
  uint16_t events = 0;   // kEvent* bits
};
struct OtherEvent {
  uint8_t source = 0;    // OtherSource, or another class 4 instance the document does not name
  uint16_t events = 0;
};

struct InterruptReport {
  static constexpr uint32_t kMaxEngines = 32;
  static constexpr uint32_t kMaxOthers = 8;
  EngineEvent engines[kMaxEngines];
  uint32_t engine_count = 0;
  OtherEvent others[kMaxOthers];
  uint32_t other_count = 0;
  uint16_t pm_events = 0;          // RPS events (kPm*): PM registers, GT bank 2, or the gen 11 power-management identity (class 4, 1)
  uint16_t media_pm_events = 0;    // Meteor Lake and later: the media GT's power-management identity (class 4, instance 17)
  uint32_t lost_identities = 0;    // gen 11: an identity that never became valid (100 us): its event is lost
  uint32_t dropped = 0;            // events that did not fit in the arrays above

  // The events reported for one engine (0 if none).
  uint16_t events_of(EngineClass engine_class, uint32_t instance) const;
};

struct InterruptConfig {
  EngineSet engines;
  // The driver submits through execlists itself (gen 8 and later without GuC submission): context switch, error and semaphore events are
  // enabled as well as the user interrupt, and RING_IMR keeps the context switch and error bits unmasked.
  bool execlists = false;
  // RPS events to enable in the PM registers (kPm* bits; 0 = none). The RPS code may change them later with set_pm_events().
  uint16_t pm_events = 0;
  // Meteor Lake and later: the interrupt registers at 0x190000 serve both GTs, so one object handles the engines of both. The video, video
  // enhance and GSC engines then sit on the media GT, and their RING_IMR is reached through this uncore (required when `engines` names one).
  IntelMemUncore* media_uncore = nullptr;
};

class IntelMemInterrupts {
 public:
  // Gen 2 to 4.
  static constexpr uint32_t kIer = 0x20a0, kIir = 0x20a4, kImr = 0x20a8;
  static constexpr uint32_t kI9xxRenderUser = 1u << 1, kG4xVideoUser = 1u << 25;
  // Gen 5 to 7.
  static constexpr uint32_t kGtImr = 0x44014, kGtIir = 0x44018, kGtIer = 0x4401c;
  static constexpr uint32_t kPmImr = 0x44024, kPmIir = 0x44028, kPmIer = 0x4402c;
  static constexpr uint32_t kIlkRenderUser = 1u << 0, kIlkVideoUser = 1u << 5;
  static constexpr uint32_t kSnbRenderUser = 1u << 0, kSnbRenderError = 1u << 3, kSnbVideoUser = 1u << 12, kSnbBlitterUser = 1u << 22;
  static constexpr uint32_t kHswVideoEnhanceUser = 1u << 10;   // in the PM registers
  // Gen 8 to 10.
  static constexpr uint32_t kGen8MasterIrq = 0x44200;
  static constexpr uint32_t kGen8MasterEnable = 1u << 31;
  static constexpr uint32_t kGen8MasterRender = 1u << 0, kGen8MasterBlitter = 1u << 1, kGen8MasterVideo0 = 1u << 2;
  static constexpr uint32_t kGen8MasterVideo1 = 1u << 3, kGen8MasterVideoEnhance = 1u << 6;
  static constexpr uint32_t gen8_imr(uint32_t bank) { return 0x44304 + 0x10 * bank; }
  static constexpr uint32_t gen8_iir(uint32_t bank) { return 0x44308 + 0x10 * bank; }
  static constexpr uint32_t gen8_ier(uint32_t bank) { return 0x4430c + 0x10 * bank; }
  // Gen 11 and later.
  static constexpr uint32_t kGen11Master = 0x190010;
  static constexpr uint32_t kGen11MasterEnable = 1u << 31, kGen11MasterDw0 = 1u << 0, kGen11MasterDw1 = 1u << 1;
  static constexpr uint32_t gen11_dw(uint32_t bank) { return 0x190018 + 4 * bank; }
  static constexpr uint32_t gen11_identity(uint32_t bank) { return 0x190060 + 4 * bank; }
  static constexpr uint32_t gen11_selector(uint32_t bank) { return 0x190070 + 4 * bank; }
  static constexpr uint32_t kGen11IdentityValid = 1u << 31;
  static constexpr uint64_t kIdentityTimeoutUs = 100;
  static constexpr uint32_t kRenderCopyEnable = 0x190030, kVideoEnable = 0x190034, kGucEnable = 0x190038, kPmEnable = 0x19003c;
  static constexpr uint32_t kCryptoEnable = 0x190040, kGunitEnable = 0x190044, kComputeEnable = 0x190048;
  static constexpr uint32_t kPmMask = 0x1900ec, kGunitMask = 0x1900f4;

  IntelMemInterrupts(IntelMemUncore& uncore, const InterruptConfig& config);
  IntelMemInterrupts(const IntelMemInterrupts&) = delete;
  IntelMemInterrupts& operator=(const IntelMemInterrupts&) = delete;

  // Everything off: enables 0 and masks all-ones (gen 11: in that order, as section 14 asks before programming), pending events cleared,
  // RING_HWSTAM all-ones and RING_IMR all-ones on every engine (gen 6 and later). Gen 8 and later: the master enable is cleared.
  // Dead if the device does not answer.
  [[nodiscard]] MemStatus reset();
  // Programs the engine events of the configuration (after reset()). RING_IMR follows the policy of section 14 (in execlist mode the
  // context switch and error bits are unmasked now). Gen 8 and later: sets the master enable last.
  [[nodiscard]] MemStatus enable();

  // The interrupt routine's part (no lock, no wait, raw register accesses only). Gen 8 and later: clears the master enable and returns the
  // master value in `*master`; gen 5 to 7: the GT (and PM) IIR, gen 2 to 4: the engine bits of IIR (OR-ed into one word: non-zero means
  // pending). True if something of the GT is pending; false otherwise, and then the master is enabled again at once (gen 8 and later)
  // when `restore_if_idle` is set. A device that reads all-ones is never "pending" (*master = all-ones, so the caller can tell).
  [[nodiscard]] bool fast_check(uint32_t* master, bool restore_if_idle = true);
  // The thread half: services what `master` says is pending, clears it, fills `report`, and (gen 8 and later) sets the master enable
  // again when `reenable_master` is set. Dead if the device stopped answering (the master is left disabled then).
  [[nodiscard]] MemStatus service(uint32_t master, InterruptReport* report, bool reenable_master = true);
  // Gen 8 and later: sets the master enable bit (after fast_check() without restore, once the family unit has handled its own bits).
  void enable_master();

  // RPS events (kPm* bits) to deliver from now on (gen 6 and later; Unsupported before). The bits outside kPmRpsEvents are kept as they were
  // (Haswell's video enhance user interrupt shares the PM registers).
  [[nodiscard]] MemStatus set_pm_events(uint16_t events);

  // Someone waits for a request on the engine: the user interrupt is unmasked while the count is above 0 (RING_IMR from gen 6, GTIMR on
  // gen 5; gen 2 to 4 keep it unmasked in the shared IMR from enable() on). BadArgument for an engine the configuration does not have.
  [[nodiscard]] MemStatus add_waiter(EngineClass engine_class, uint32_t instance);
  [[nodiscard]] MemStatus remove_waiter(EngineClass engine_class, uint32_t instance);
  uint32_t waiters(EngineClass engine_class, uint32_t instance) const;

  // The RING_IMR value of section 14 (1 = masked) for an engine: execlist mode keeps bits 8 and 3 unmasked, bit 0 only while waiting.
  static uint32_t ring_imr_value(bool execlists, bool waiting);
  // Gen 11: the enable field of an engine class (bit 0, plus 3, 8, 11 in execlist mode).
  uint16_t gen11_enable_field() const;
  // Gen 11: where the mask of an engine instance is (register, upper half?). False if section 14 has no field for it on this generation.
  [[nodiscard]] bool gen11_mask_field(EngineClass engine_class, uint32_t instance, uint32_t* reg, bool* upper) const;

  const InterruptConfig& config() const { return config_; }

 private:
  enum class Scheme : uint8_t { I9xx, Ironlake, SandyBridge, Gen8, Gen11 };
  static constexpr uint32_t kMaxInstances = 16;
  static constexpr uint32_t kClasses = 6;

  [[nodiscard]] MemStatus reset_gen11();
  [[nodiscard]] MemStatus enable_gen11();
  [[nodiscard]] MemStatus write_ring_imr_all(bool initial);
  [[nodiscard]] MemStatus write_ring_imr(EngineClass engine_class, uint32_t instance, bool waiting);
  [[nodiscard]] MemStatus update_user_gate(EngineClass engine_class, uint32_t instance, bool waiting);
  [[nodiscard]] bool service_gen8(uint32_t master, InterruptReport* report);    // false: the device read all-ones
  [[nodiscard]] bool service_gen11(uint32_t master, InterruptReport* report);
  void service_snb(uint32_t gt, InterruptReport* report);
  void decode_identity(uint32_t identity, InterruptReport* report);
  static void add_engine(InterruptReport* report, EngineClass engine_class, uint32_t instance, uint16_t events);
  static void add_other(InterruptReport* report, uint8_t source, uint16_t events);
  uint32_t gt_engine_bits() const;          // gen 5 to 7: the engine bits of GTIER
  uint32_t i9xx_engine_bits() const;        // gen 2 to 4
  uint32_t gen8_bank_bits(uint32_t bank) const;
  uint16_t pm_register_bits() const;        // gen 6 and later: what the PM registers enable (RPS events and Haswell's video enhance)
  uint32_t& waiter_slot(EngineClass engine_class, uint32_t instance) { return waiters_[static_cast<uint32_t>(engine_class)][instance]; }
  IntelMemUncore& uncore_for(EngineClass engine_class);

  IntelMemUncore& uncore_;
  InterruptConfig config_;
  Scheme scheme_;
  mutable kernel::Mutex mutex_;   // waiters, the PM events and the GTIMR copy
  uint32_t waiters_[kClasses][kMaxInstances] = {};
  uint32_t gtimr_ = 0xFFFFFFFFu;   // gen 5: what GTIMR holds
};

}  // namespace hardware::intel_mem
