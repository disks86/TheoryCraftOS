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

// Survivability mode of the discrete parts (docs/Hardware/Intel/Xe2Xe3.md 15.6, 7.1 step 5).
//
// At boot (before the GTs are probed): the discrete ready wait of pcode (6.5 command 0x7E), then PCODE_SCRATCH(0) and the words it flags,
// then the decision of 15.6 (decide_survivability in IntelXe2Pcode): bring the GTs up, enter the mode, or fail the probe. In the mode only
// the CSC HECI interface, the SoC remapper with the telemetry region, the hardware monitor, the I2C controller without its interrupt and,
// when pcode set FDO mode, the on-card flash run (allowed()); nothing of the GTs, the GuC, the display or the memory manager.
//
// At run time: a CSC firmware error from the hardware-error interrupt (14.5.2, IXe2HwErrorSink) or a CSC firmware error in a Crescent
// Island RAS report (14.5.6) moves the device into runtime survivability: the scratch words are read again, the device is declared wedged
// with vendor-specific recovery, and a firmware flash is required. The interrupt side only records the request (csc_firmware_error is
// called in interrupt context); process_pending() does the reads and the wedge from a thread.
//
// The mode is never left by the driver: that needs a re-flash and a new probe (15.6 "Leaving the mode").
//
// Threading: boot_check() runs once, before anything else uses the object. The state and the published scratch words are atomics written
// once, so every query may run on any core while process_pending() runs; csc_firmware_error() is interrupt-safe (one atomic store).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2HwError.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Pcode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Platform.hpp"

namespace hardware::intel_xe2 {

// How a wedged device may be recovered (what the driver reports with the wedge).
enum class WedgeRecovery : uint8_t {
  VendorSpecific,     // 15.6: a firmware flash, then a new probe
  RebindOrBusReset,   // 15.9: an AMC alert; recovery by a rebind or a bus reset
  ColdReset,          // 14.5.6: an IEH power-management-unit error; only a cold reset recovers
  None,               // 14.5.6 step 4: the wedge mode "on any hang, no reset"; no recovery method
};
const char* wedge_recovery_name(WedgeRecovery recovery);

// Whoever owns the device's wedged state (the instance of M1). Called from a thread, never from interrupt context.
class IXe2WedgeSink {
 public:
  virtual void declare_wedged(WedgeRecovery recovery) = 0;

 protected:
  ~IXe2WedgeSink() = default;
};

// The parts of the driver that may run, as allowed() answers for them.
enum class Xe2Service : uint8_t {
  CscHeci,          // the MEI interface to the CSC (re-flashing through the firmware-update client)
  SocRemapper,      // the SoC remapper and the telemetry region (14.7)
  HardwareMonitor,  // pcode power limits, energy, temperatures, fans (15.7)
  Nvm,              // the on-card flash (15.8): in the mode only with FDO mode
  I2c,              // the I2C controller (15.9)
  I2cInterrupt,     // its interrupt: never in boot survivability
  Gt,               // the GTs, their engines and interrupts
  Guc,              // GuC, HuC, GSC firmware
  Display,
  MemoryManager,
  Count,
};

enum class SurvivabilityState : uint8_t {
  Normal,    // not in the mode
  Boot,      // entered at boot (15.6 "Entering at boot")
  Runtime,   // entered after a CSC firmware error (15.6 "Runtime survivability"); the device is wedged
};
const char* survivability_state_name(SurvivabilityState state);

enum class SurvivabilityCause : uint8_t { None, BootFailure, Forced, CscFatalError, RasCscFirmwareError };

struct SurvivabilityBoot {
  SurvivabilityDecision decision = SurvivabilityDecision::Normal;
  PcodeStatus pcode = PcodeStatus::Ok;   // the ready wait (Ok without one: integrated part or virtual function)
  bool waited = false;                   // the ready wait ran (discrete physical function)
};

class IntelXe2Survivability final : public IXe2HwErrorSink {
 public:
  // `platform` gives the properties (only discrete parts, Battlemage and Crescent Island, have the mode). `virtual_function`: the mode
  // is never entered on a VF, and 7.1 step 5 is for a physical function only.
  IntelXe2Survivability(IntelXe2Mmio& mmio, IntelXe2Pcode& pcode, IXe2WedgeSink& wedge, Xe2Platform platform, bool virtual_function);
  IntelXe2Survivability(const IntelXe2Survivability&) = delete;
  IntelXe2Survivability& operator=(const IntelXe2Survivability&) = delete;

  // 7.1 step 5 with 15.6: on a discrete physical function the ready wait (`ready_timeout_us`, 180 s by default), then the scratch words
  // and the decision. `forced` is the administrator's switch. A mailbox that reads all-ones fails the probe (an all-ones word 0 would
  // otherwise read as a non-critical failure). Integrated parts and virtual functions: Normal without touching pcode. Call once.
  [[nodiscard]] SurvivabilityBoot boot_check(bool forced, uint64_t ready_timeout_us = IntelXe2Pcode::kDiscreteReadyUs);

  SurvivabilityState state() const { return static_cast<SurvivabilityState>(__atomic_load_n(&state_, __ATOMIC_ACQUIRE)); }
  bool active() const { return state() != SurvivabilityState::Normal; }
  SurvivabilityCause cause() const { return static_cast<SurvivabilityCause>(__atomic_load_n(&cause_, __ATOMIC_ACQUIRE)); }
  // Whether a part of the driver may run in the current state (and on this platform at all).
  bool allowed(Xe2Service service) const;
  // A firmware flash is needed before the device can work again (in either form of the mode).
  bool flash_required() const { return active(); }
  // pcode enabled the flash-descriptor override: the flash is writable directly, without the CSC (15.8).
  bool fdo_mode() const { return scratch_published() && scratch_.fdo_mode; }
  // The scratch words read by boot_check() or by the change to runtime survivability; false before either read them.
  [[nodiscard]] bool scratch(PcodeScratch* out) const;
  // The PCIe link-downgrade bit of the final ready-wait reply.
  bool link_downgrade() const { return link_downgrade_; }

  // 14.5.2 (IXe2HwErrorSink), interrupt context: records the request for process_pending().
  void csc_firmware_error(uint32_t error_bits) override;
  // 14.5.6: a CSC firmware error in a Crescent Island RAS report (thread context; the J5 path). Records the request like the above.
  void ras_csc_firmware_error();
  // Thread context: carries out a recorded request (reads the scratch words, enters runtime survivability, declares the device wedged
  // with vendor-specific recovery). True when it entered the mode now. A request while the mode is already active is dropped (counted).
  bool process_pending();
  bool pending() const { return __atomic_load_n(&pending_, __ATOMIC_ACQUIRE) != 0; }
  uint32_t dropped_requests() const { return __atomic_load_n(&dropped_, __ATOMIC_RELAXED); }

 private:
  bool scratch_published() const { return __atomic_load_n(&published_, __ATOMIC_ACQUIRE) == 1; }
  void publish(const PcodeScratch& scratch);
  void request(SurvivabilityCause cause);

  IntelXe2Mmio& mmio_;
  IntelXe2Pcode& pcode_;
  IXe2WedgeSink& wedge_;
  const Xe2Platform platform_;
  const bool supported_;
  const bool virtual_function_;
  bool link_downgrade_ = false;
  PcodeScratch scratch_;          // written once, before published_ is set
  uint8_t published_ = 0;         // 0 nothing, 2 being written, 1 published
  uint8_t state_ = static_cast<uint8_t>(SurvivabilityState::Normal);
  uint8_t cause_ = static_cast<uint8_t>(SurvivabilityCause::None);
  uint8_t pending_ = 0;           // the SurvivabilityCause of a recorded request, 0 for none
  uint8_t processing_ = 0;        // one process_pending() at a time
  uint32_t dropped_ = 0;
};

}  // namespace hardware::intel_xe2
