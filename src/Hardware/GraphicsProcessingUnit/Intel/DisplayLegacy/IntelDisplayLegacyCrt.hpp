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

// The analog VGA output (docs/Hardware/Intel/DisplayLegacy.md section 12.11): the ADPA register of the platform (GMCH, PCH, Valleyview;
// Haswell/Broadwell drive the Lynx Point DAC through FDI, section 12.10), its mode limits, the value for each DPMS state with the sync
// polarities and pipe select, the PCH/Valleyview hotplug configuration kept in every write, and the three detection methods: the
// PCH/Valleyview force trigger, the GMCH force detect (Gen3 with hotplug, Gen4), and load detection through the VGA sense bit on parts
// without hotplug (Gen2 and Gen3 without it). The EDID check over the VGA DDC pin (12.15) is IntelDisplayLegacyGmbus's.
//
// Used under the mode-set lock, one thread at a time.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_display_legacy {

// ADPA bits 23:16 hold the PCH/Valleyview hotplug configuration; this is the value of section 12.11 (ENABLE | PERIOD_128 |
// WARMUP_10MS | SAMPLE_4S | VOLTAGE_50 | VOLREF_325MV).
inline constexpr uint32_t kAdpaHotplugMask = 0x00FF0000u;
inline constexpr uint32_t kAdpaHotplugConfig = reg::kAdpaCrtHotplugEnable | reg::kAdpaCrtHotplugPeriod128 | reg::kAdpaCrtHotplugWarmup10MS |
                                               reg::kAdpaCrtHotplugSample4S | reg::kAdpaCrtHotplugVoltage50 | reg::kAdpaCrtHotplugVolref325MV;
inline constexpr uint64_t kCrtDetectTimeoutUs = 1000000;   // force trigger / force detect
inline constexpr uint32_t kCrtLoadBorderColor = 0x500050;  // purple
inline constexpr uint8_t kVgaInputStatus0 = 0xC2;          // port 0x3C2, bit 4 "sense"
inline constexpr uint64_t kCrtScanlineTimeoutUs = 100000;  // a scan-line wait during load detection

// The ADPA register of a chip with a VGA output; empty without one (capabilities, section 1.3).
[[nodiscard]] Optional<reg::Reg> crt_register(const Chip& chip);
// Whether the hotplug configuration lives in ADPA (PCH platforms, Valleyview).
[[nodiscard]] bool crt_adpa_hotplug(const Chip& chip);

enum class CrtModeCheck : uint8_t {
  Ok,
  NoVga,          // the chip has no VGA output
  ClockTooLow,    // below 25 MHz
  ClockTooHigh,   // above the platform's maximum
  TooWide,        // Lynx Point: hdisplay above 4096
  WrongBpc,       // Lynx Point: only 8 bpc
  TooManyLanes,   // Lynx Point: more than 2 FDI lanes at 270 MHz
};
// Section 12.11 limits: 25 MHz to 400 MHz on Gen3 and Gen4 (G4x included), 270 MHz on Valleyview, 180 MHz on Lynx Point, 350 MHz
// elsewhere; Lynx Point also 8 bpc, two FDI lanes and hdisplay <= 4096.
[[nodiscard]] uint32_t crt_max_clock_khz(const Chip& chip);
[[nodiscard]] CrtModeCheck crt_mode_valid(const Chip& chip, uint32_t clock_khz, uint16_t hdisplay, uint32_t bpc);

enum class CrtDpms : uint8_t { On, Standby, Suspend, Off };
struct CrtSettings {
  uint8_t pipe = 0;
  bool hsync_high = false;
  bool vsync_high = false;
};
// The ADPA value: the hotplug configuration (PCH, Valleyview), the sync polarities, the pipe select (GMCH and IBX bit 30, CPT 30:29,
// none on Lynx Point, whose DAC is always on transcoder A), and the DPMS bits: On the DAC, Standby the DAC and HSYNC off, Suspend the
// DAC and VSYNC off, Off both syncs off and no DAC. Empty for a pipe the register cannot select (Lynx Point: pipe A only).
[[nodiscard]] Optional<uint32_t> crt_value(const Chip& chip, const CrtSettings& settings, CrtDpms dpms);
// Writes it; GMCH platforms write BCLRPAT(pipe) = 0 first. WrongPlatform without VGA; InvalidArgument for a pipe crt_value refuses.
[[nodiscard]] DisplayStatus crt_set_dpms(const DisplayIo& io, const CrtSettings& settings, CrtDpms dpms);

class IntelDisplayLegacyCrtDetect {
 public:
  explicit IntelDisplayLegacyCrtDetect(const DisplayIo& io) : io_(io) {}

  // After reset or resume: on PCH platforms and Valleyview the hotplug configuration is written into ADPA (posting read), and the next
  // PCH hotplug detection runs the force trigger again. Nothing to do on GMCH parts.
  [[nodiscard]] DisplayStatus reset();

  // Hotplug detection, `*connected` the result:
  // - PCH platforms: the force trigger runs once after reset() (ADPA saved, FORCE_TRIGGER set with the DAC off, up to 1 s for it to
  //   clear, the saved value restored, posting read); later calls read the last result. Then the monitor field of ADPA.
  // - Valleyview: the same, every time, with the DAC left as it is.
  // - GMCH with hotplug (Gen3 parts that have it, Gen4): CRT_HOTPLUG_FORCE_DETECT in PORT_HOTPLUG_EN, up to 1 s for it to clear (G45
  //   twice: its first result after power-up is unreliable), then PORT_HOTPLUG_STAT 9:8, and CRT_HOTPLUG_INT_STATUS cleared.
  // Timeout when the trigger bit does not clear; `*connected` is still what the register says. WrongPlatform when the chip has no VGA
  // or no hotplug (use detect_load).
  [[nodiscard]] DisplayStatus detect_hotplug(bool* connected);

  // Load detection on Gen2 and on Gen3 parts without hotplug, on a running `pipe` (WrongState if TRANSCONF is not enabled; a pipe must
  // be lit first, with a temporary mode if no output uses one). BCLRPAT(pipe) = purple; Gen3: TRANSCONF force border, the next vblank,
  // one read of the VGA sense bit, TRANSCONF restored; Gen2 (no force border): a vertical border is made from the vsync start if the
  // mode has none, the middle of the larger border is waited for, and the sense bit is sampled for that whole scan line (a monitor when
  // more than 3/4 of the samples are set), the blank timing restored. BCLRPAT restored. `ports` reads 0x3C2 (Refused when VGA decoding
  // cannot be routed to the device). Timeout when the scan line does not move. WrongPlatform where hotplug exists or there is no VGA.
  [[nodiscard]] DisplayStatus detect_load(IVgaPorts& ports, uint8_t pipe, bool* connected);

  [[nodiscard]] bool force_trigger_pending() const { return force_required_; }

 private:
  [[nodiscard]] DisplayStatus detect_adpa(bool* connected);
  [[nodiscard]] DisplayStatus detect_gmch(bool* connected);
  [[nodiscard]] DisplayStatus load_gen3(IVgaPorts& ports, uint8_t pipe, bool* connected);
  [[nodiscard]] DisplayStatus load_gen2(IVgaPorts& ports, uint8_t pipe, bool* connected);

  DisplayIo io_;
  bool force_required_ = true;
};

}  // namespace hardware::intel_display_legacy
