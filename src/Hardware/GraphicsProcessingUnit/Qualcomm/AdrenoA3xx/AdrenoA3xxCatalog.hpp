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

// The Adreno A3xx parts and what differs between them (docs/Hardware/Qualcomm/AdrenoA3xx.md 1, 4, 7, 8.1, 15.3, 16): the chip table, the chip ID
// from the devicetree, the revision classes the workarounds use, the per-chip register values of the bring-up, the firmware names, the clocks, and the
// operating points of the GPU node.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"
#include "Utility/StringView.hpp"

namespace hardware::adreno_a3xx {

enum class Chip : uint8_t { A305, A305B, A306, A306A, A320, A330 };

// One row of the chip table (1.1).
struct ChipInfo {
  Chip chip;
  const char* name;
  uint32_t chip_ids[3];
  uint8_t chip_id_count;
  uint32_t gpu_id;          // revn (MSM_PARAM_GPU_ID); 0 for A305B
  uint32_t gmem_bytes;
  uint8_t shader_cores;     // SPs: private memory sizing (11.4)
  bool gmem_in_ocmem;       // A330, A305B: GMEM is a slice of the SoC's OCMEM (9.5)
  const char* pm4_firmware;
  const char* pfp_firmware;
};
inline constexpr uint32_t kChipCount = 6;
ArrayView<const ChipInfo> chip_table();
// The row whose IDs list `chip_id` exactly, or nullptr.
const ChipInfo* find_chip(uint32_t chip_id);
const ChipInfo& chip_info(Chip chip);

// --- 1.2 chip ID from the devicetree ---
// "qcom,adreno-XYZ.W" / "amd,imageon-XYZ.W" (X, Y, Z one decimal digit each, W decimal up to 255) or "qcom,adreno-XXXXXXXX" (8 hex digits). Empty
// for anything else (the generic compatibles included).
[[nodiscard]] Optional<uint32_t> chip_id_from_compatible(StringView compatible);
// The generic compatibles that follow the specific one: qcom,adreno, qcom,adreno-3xx, amd,imageon, qcom,kgsl-3d0.
bool is_generic_compatible(StringView compatible);
// The chip ID of a GPU node: the first compatible that carries one, else the legacy `qcom,chipid` property (one big-endian cell, given here as the
// raw property bytes; empty view when the node has none). Empty when neither does.
[[nodiscard]] Optional<uint32_t> chip_id_of(const driver::PlatformDevice& device, ConstByteView chipid_property);

// --- 1.3 revision classes ---
// "Patch level 0": (chip_id & 0xff0000ff) == 0x03000000 (A306 0x03000600, A320.0, A330.0): the dummy draws of section 16.
constexpr bool patch_level_0(uint32_t chip_id) { return (chip_id & 0xff0000ffu) == 0x03000000u; }

// The chip being driven: its row and its exact ID, with the classes worked out once.
struct ChipConfig {
  const ChipInfo* info = nullptr;
  uint32_t chip_id = 0;
  bool valid() const { return info != nullptr; }
  Chip chip() const { return info->chip; }
  bool a320() const { return info->gpu_id == 320; }
  bool a306_family() const { return info->chip == Chip::A306 || info->chip == Chip::A306A; }
  bool a330() const { return info->chip == Chip::A330; }
  bool a330v2() const { return info->chip == Chip::A330 && (chip_id & 0xffu) != 0; }
  bool p0() const { return patch_level_0(chip_id); }
};
// The config of `chip_id`, or an invalid one when no row lists it.
ChipConfig chip_config(uint32_t chip_id);

// --- 7 step 3: VBIF ---
struct RegisterValue {
  uint32_t reg;     // dword offset
  uint32_t value;
};
// The VBIF writes of the chip in the document's order (A305, A320 and A330 v1 in table row order; the others in the orders listed under the table).
// Empty only for an invalid config (the kernel stops there).
ArrayView<const RegisterValue> vbif_sequence(const ChipConfig& chip);

// --- 7 step 4: per-chip RBBM values ---
// RBBM_CLOCK_CTL: 0xaaaaaaaa on A305B, A306, A306A, A330v2; 0xbfffffff on A320; 0xbffcffff on A330 v1; not written on A305.
[[nodiscard]] Optional<uint32_t> rbbm_clock_ctl(const ChipConfig& chip);
// RBBM_GPR0_CTL: A330 only, 0x05515455 on v2, 0 on v1.
[[nodiscard]] Optional<uint32_t> rbbm_gpr0_ctl(const ChipConfig& chip);
// CP_QUEUE_THRESHOLDS (step 11): 0x000e0602, or 0x003e2008 on A330 and A305B.
uint32_t queue_thresholds(const ChipConfig& chip);
// The VBIF XIN halt mask (15.3): 0x3f, 0x7 on A306 / A306A (three XIN ports).
uint32_t vbif_halt_mask(const ChipConfig& chip);

// --- 4 clocks ---
// The clocks of the binding in the order they are enabled (7 step 1): core, iface, mem, mem_iface, alt_mem_iface, gfx3d, then the bus clock.
enum class Clock : uint8_t { Core, Iface, Mem, MemIface, AltMemIface, Gfx3d, Bus, Count };
const char* clock_name(Clock clock);
// Whether the chip's binding requires the clock (A305/A305B/A330: core, iface, mem_iface; A306/A306A: core, iface, mem_iface, alt_mem_iface, gfx3d;
// A320: core, iface, mem, mem_iface). `mem` on A306 and the bus clock are optional everywhere.
bool clock_required(const ChipConfig& chip, Clock clock);

// --- 4 operating points ---
inline constexpr uint32_t kMaxOperatingPoints = 16;
inline constexpr uint64_t kA320DefaultHz = 450'000'000;
inline constexpr uint64_t kParkedCoreHz = 27'000'000;   // 15.1: the core clock while the GPU is off
struct OperatingPoint {
  uint64_t hertz = 0;
  uint32_t microvolts = 0;
};
struct OperatingPoints {
  OperatingPoint points[kMaxOperatingPoints];
  uint32_t count = 0;
  bool from_clock = false;   // no readable table: the core clock's current rate is the one point (status file, R2)
  uint64_t fastest() const;
  uint64_t slowest() const;
};
enum class OppStatus : uint8_t { Ok, NoTable, BadTable };
// The legacy `operating-points` property: pairs of big-endian cells <kHz microvolts>. BadTable when it is empty, not whole pairs, longer than 16
// points, or names 0 Hz.
[[nodiscard]] OppStatus parse_operating_points_v1(ConstByteView property, OperatingPoints* out);

// Bandwidth vote for a core rate (7 step 1, 15.2): rate * 8 bytes per second, in kilobits per second (saturating at 32 bits).
uint32_t bandwidth_kbps(uint64_t core_hz);

}  // namespace hardware::adreno_a3xx
