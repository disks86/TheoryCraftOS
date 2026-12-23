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

// The A612 RGMU under KGSL (docs/Hardware/Qualcomm/AdrenoGmu.md section 15.12 "RGMU under KGSL"): KGSL loads and runs the reduced GMU's
// firmware (`a612_rgmu.bin`, a raw ITCM image), and the AHB fence and the keepalive are real on it. This file holds
//
// - the RGMU-only registers (a short table in section 15.12, not in the Registers companion);
// - the register sequences: start (steps 1-7 of KGSL's power-up), stop (the power-down before clocks and domains), the fault halt;
// - the two RGMU interrupt lines: `kgsl_oob` (GMU2HOST bits 31:24, bit 24 a firmware error) and `kgsl_rgmu` (the AO block's FENCE_ERR);
// - AdrenoGmuRgmuPower, which wraps the sequences in the CX domain and the clocks (`gmu` at 200 MHz, `core`) with an undo on failure.
//
// Step 8 of the power-up (the OOB GPU request with the RGMU bit set, then the A6xx start with the A640-style GBIF list and QoS value) is
// begin_gpu_init() with an AdrenoGmuOob bound for PowerControl::Rgmu, called by the family unit as on every chip.
//
// The interrupt routines only read and write GMU registers and atomics (any core, interrupt context). Everything else waits through the
// ITimeSource and runs in a thread; the GMU instance serializes it.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisterMap.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuResume.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuSlumber.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_gmu {

// RGMU-only registers, GMU register-window dword numbers (section 15.12).
namespace rgmu_reg {
inline constexpr uint32_t kRgmuCxIntrGenEn = 0x1f80f;
inline constexpr uint32_t kRgmuCxTimer0 = 0x1f834, kRgmuCxTimer1 = 0x1f835;
inline constexpr uint32_t kRgmuCxPccCtrl = 0x1f838;
inline constexpr uint32_t kRgmuCxPccInitResult = 0x1f839;
inline constexpr uint32_t kRgmuCxPccBkptCfg = 0x1f83a, kRgmuCxPccBkptAddr = 0x1f83b, kRgmuCxPccStatus = 0x1f83c, kRgmuCxPccDebug = 0x1f83d;
inline constexpr uint32_t kGmuAoRgmuGlmSleepCtrl = 0x23b80;
inline constexpr uint32_t kGmuAoRgmuGlmSleepStatus = 0x23b81;
inline constexpr uint32_t kGmuAoRgmuGlmHwCrcDisable = 0x23b82;
// RBBM_BLOCK_GX_RETENTION_CNTL, a GPU register. Its offset is not in the document; 0x50 is KGSL's a6xx_reg.h (consulted fact, status file).
inline constexpr uint32_t kRbbmBlockGxRetentionCntl = 0x50;
}  // namespace rgmu_reg

inline constexpr uint32_t kRgmuIntrGenEnValue = 0x20060;        // bits 5, 6 (timers) and 17 (host-to-RGMU)
inline constexpr uint32_t kRgmuHost2GmuEn2 = 0x00ff0000;        // OOB set bits 23:16 reach the RGMU
inline constexpr uint32_t kRgmuHost2GmuEn3 = 0xff000000;        // OOB clear bits 31:24
inline constexpr uint32_t kRgmuAoInterruptEn = 1u << 3;
inline constexpr uint32_t kRgmuIfpcHysteresis = 0xa << 16 | 0x1680;
inline constexpr uint32_t kRgmuFenceRange = 0x80a008a0;          // as A6xx (section 7.4 step 7)
inline constexpr uint32_t kRgmuOobErrors = 0xff000000;           // GMU2HOST bits 31:24: RGMU error messages
inline constexpr uint32_t kRgmuFirmwareError = 1u << 24;         // handled as a GMU fault
inline constexpr uint32_t kRgmuAoFenceError = 1u << 3;
inline constexpr uint32_t kRgmuGlmSleepValid = 1u << 7;          // GLM_SLEEP_CTRL "sleep request valid"
inline constexpr uint32_t kRgmuGlmCrcDisableAck = 1u << 1;       // GLM_SLEEP_STATUS
inline constexpr uint32_t kRgmuGxOff = 1u << 6;                  // SPTPRAC_PWR_CLK_STATUS: the GX GDSC reports off
inline constexpr uint64_t kRgmuClockHz = 200'000'000;
// Waits: the firmware init (100 ms), the BCL-off acknowledgement (10 ms), the GX GDSC off with IFPC (100 ms). The document gives the limits but
// not the poll intervals; 100 us is used for all three (decision).
inline constexpr uint64_t kRgmuInitTimeoutUs = 100'000, kRgmuGlmTimeoutUs = 10'000, kRgmuGxOffTimeoutUs = 100'000, kRgmuPollUs = 100;

// ------------------------------------------------------------------------------------------------------------------- interrupts

enum RgmuFault : uint32_t {
  kRgmuFaultFirmware = 1u << 0,   // GMU2HOST bit 24: the firmware reported an error; recover as for a GMU fault
};

class AdrenoGmuRgmuInterrupts {
 public:
  void bind(AdrenoGmuRegisterMap& map) { map_ = &map; }
  // Step 7: both status registers cleared, GMU2HOST_INTR_MASK = ~0xff000000, AO_HOST_INTERRUPT_MASK = ~FENCE_ERR. The caller enables the lines.
  void unmask();
  // Both masks all-ones, then both status registers cleared (the caller disabled the lines first).
  void mask_all();
  // `kgsl_oob`: GMU2HOST_INTR_INFO; any of bits 31:24 is an RGMU error message, cleared; bit 24 raises kRgmuFaultFirmware. Other bits (the OOB
  // acknowledgements 23:16, polled by AdrenoGmuOob) are left alone. False: no error bit pending.
  bool on_oob_line();
  // `kgsl_rgmu`: AO_HOST_INTERRUPT_STATUS; FENCE_ERR is counted with AHB_FENCE_STATUS and cleared. False: nothing pending.
  bool on_rgmu_line();

  uint32_t take_faults() { return __atomic_exchange_n(&faults_, 0, __ATOMIC_ACQ_REL); }
  uint32_t error_messages() const { return __atomic_load_n(&errors_, __ATOMIC_RELAXED); }
  uint32_t last_error_bits() const { return __atomic_load_n(&last_error_bits_, __ATOMIC_RELAXED); }
  uint32_t fence_errors() const { return __atomic_load_n(&fence_errors_, __ATOMIC_RELAXED); }
  uint32_t last_fence_status() const { return __atomic_load_n(&last_fence_status_, __ATOMIC_RELAXED); }
  uint32_t unhandled() const { return __atomic_load_n(&unhandled_, __ATOMIC_RELAXED); }

 private:
  AdrenoGmuRegisterMap* map_ = nullptr;
  uint32_t faults_ = 0, errors_ = 0, last_error_bits_ = 0, fence_errors_ = 0, last_fence_status_ = 0, unhandled_ = 0;
};

// ------------------------------------------------------------------------------------------------------------------- sequences

enum class RgmuStatus : uint8_t {
  Ok,
  NotRgmu,        // the chip is not the A612 RGMU
  Window,         // the `gmu` window does not reach the AO GLM registers (0x23b80-0x23b82)
  BadImage,       // the firmware file is not a raw ITCM image (AdrenoGmuImage::parse_raw)
  LoadFailed,     // the image could not be written into the ITCM
  InitTimeout,    // PCC_INIT_RESULT bit 0 did not come within 100 ms (the core was halted again)
};
const char* rgmu_status_name(RgmuStatus status);

struct RgmuStartReport {
  RgmuStatus status = RgmuStatus::Ok;
  uint32_t firmware_version = 0;   // GENERAL_0 after the init
  uint32_t init_result = 0;        // PCC_INIT_RESULT as last read
  bool ok() const { return status == RgmuStatus::Ok; }
};
// Steps 1-7 of KGSL's RGMU power-up (clocks and CX on): retention and the ITCM image, IFPC hysteresis and enable (when `ifpc`), the interrupt
// enables, the fence range and allow mode, BCL hardware on, the core released and its init awaited, then the interrupts unmasked through `irq`.
[[nodiscard]] RgmuStartReport rgmu_start(AdrenoGmuRegisterMap& map, const ChipInfo& chip, ConstByteView firmware, bool ifpc,
                                         driver::ITimeSource& time, AdrenoGmuRgmuInterrupts& irq);

struct RgmuStopReport {
  bool bcl_timeout = false;      // GLM_SLEEP_STATUS bit 1 did not come within 10 ms (the sequence went on)
  bool gbif_timeout = false;     // GBIF_HALT_ACK bit 1 did not come (KGSL's 100 ms; the halt request was still released)
  bool gx_timeout = false;       // with IFPC: the GX GDSC did not report off within 100 ms
  bool ok() const { return !bcl_timeout && !gbif_timeout && !gx_timeout; }
};
// KGSL's RGMU power-down up to the clocks: power counters off, BCL hardware off and its acknowledgement, the sleep-valid bit cleared, the GBIF
// arbiter halted and released, with IFPC the wait for GX off, RBBM_BLOCK_GX_RETENTION_CNTL = 0. Every step runs whatever an earlier wait gave.
RgmuStopReport rgmu_stop(AdrenoGmuRegisterMap& map, bool ifpc, driver::ITimeSource& time);

// On a fault (KGSL): halt the core (PCC_CTRL = 0) and put the fence in allow mode, so the host can reach GX registers for the snapshot.
void rgmu_fault_halt(AdrenoGmuRegisterMap& map);

// GX is on when SPTPRAC_PWR_CLK_STATUS bit 6 is clear.
bool rgmu_gx_is_on(AdrenoGmuRegisterMap& map);

// ------------------------------------------------------------------------------------------------------------------- power

// The RGMU power cycle around the sequences: CX domain, the `gmu` clock at 200 MHz, every GMU-node clock (`gmu`, `core`) in binding order,
// rgmu_start, the lines enabled; down: lines off, interrupts masked, rgmu_stop, clocks off in reverse, CX off. A failure at any step of the
// power-up undoes the earlier ones in reverse.
class AdrenoGmuRgmuPower {
 public:
  void bind(AdrenoGmuRegisterMap& map, const ChipInfo& chip, driver::ITimeSource& time, const GmuPlatform& platform, AdrenoGmuRgmuInterrupts& irq,
            IAdrenoGmuLines& lines) {
    map_ = &map;
    chip_ = &chip;
    time_ = &time;
    platform_ = platform;
    irq_ = &irq;
    lines_ = &lines;
  }
  enum class Step : uint8_t { None, Input, CxDomain, ClockRate, Clock, Start };
  struct Report {
    Step failed = Step::None;
    driver::ResourceStatus resource = driver::ResourceStatus::Ok;
    RgmuStartReport start{};
    RgmuStopReport stop{};
    bool ok() const { return failed == Step::None && resource == driver::ResourceStatus::Ok; }
  };
  [[nodiscard]] Report power_up(ConstByteView firmware, bool ifpc);
  // Returns the first resource failure; the remaining steps still run.
  Report power_down();
  // Section 15.12 "on a fault": the fault halt, then the power-down (the caller powers up again).
  Report recover();
  bool powered() const { return powered_; }

 private:
  void undo();
  AdrenoGmuRegisterMap* map_ = nullptr;
  const ChipInfo* chip_ = nullptr;
  driver::ITimeSource* time_ = nullptr;
  GmuPlatform platform_{};
  AdrenoGmuRgmuInterrupts* irq_ = nullptr;
  IAdrenoGmuLines* lines_ = nullptr;
  bool cx_ = false, powered_ = false, ifpc_ = false;
  uint32_t clocks_ = 0;
};

}  // namespace hardware::adreno_gmu
