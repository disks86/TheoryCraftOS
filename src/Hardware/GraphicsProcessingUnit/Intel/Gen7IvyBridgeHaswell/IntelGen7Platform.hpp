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

// Which Gen7 / Gen7.5 GPU a PCI function is, and the fixed facts of that chip (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md sections 1, 3,
// 9, 10, 11 and 14): family, size tier, package, the engines and caches it has, its execution resources, URB and L3 limits, the
// residual-clear parameters, and the device description the MemoryAndSubmission unit (hardware::intel_mem) works from.
//
// The ID table is generated from section 1 (IntelGen7DocTables.hpp). The one board-specific match of section 1 (device 0x016a on the
// Quanta transcode board, subsystem 0x152d:0x8990, which has no display outputs) is tested before the table.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7DocTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen7 {

using doc::Chip;
using doc::Family;
using doc::Package;

inline constexpr uint16_t kIntelVendor = 0x8086;
inline constexpr uint8_t kClassDisplay = 0x03;
inline constexpr uint8_t kSubclassVga = 0x00, kSubclassOther = 0x80;
// Section 1: the GPU is bus 0, device 2, function 0.
inline constexpr uint8_t kGpuBus = 0, kGpuDevice = 2, kGpuFunction = 0;
// The Quanta transcode server board (section 1): an Ivy Bridge GT2 without display outputs.
inline constexpr uint16_t kQuantaDevice = 0x016a, kQuantaSubsystemVendor = 0x152d, kQuantaSubsystemDevice = 0x8990;

// What the PCI function says about itself.
struct PciIdentity {
  uint16_t vendor = 0;
  uint16_t device = 0;
  uint16_t subsystem_vendor = 0;
  uint16_t subsystem_device = 0;
  uint8_t revision = 0;
  uint8_t class_code = 0;
  uint8_t subclass = 0;
  uint8_t bus = 0, slot = 0, function = 0;
};

enum class IdentifyResult : uint8_t {
  Ok,
  NotIntel,       // vendor is not 0x8086
  NotDisplay,     // class is not 0x0300 / 0x0380
  WrongLocation,  // not bus 0 device 2 function 0
  UnknownDevice,  // the device ID is not one of section 1
};
const char* identify_result_name(IdentifyResult result);

// One identified GPU.
struct Gen7Variant {
  uint16_t device_id = 0;
  uint8_t revision = 0;
  Family family = Family::IvyBridge;
  uint8_t tier = 0;               // 1 = GT1, 2 = GT2, 3 = GT3 (Bay Trail: 1)
  Package package = Package::IvbDesktop;
  Chip chip = Chip::Count;
  bool no_display = false;        // the Quanta board (section 1)
  bool edram = false;             // Haswell: HSW_EDRAM_CAP bit 0 (section 7 step 7); set by the caller after reading it

  bool ivb() const { return family == Family::IvyBridge; }
  bool byt() const { return family == Family::BayTrail; }
  bool hsw() const { return family == Family::Haswell; }
  // Ivy Bridge and Bay Trail share the Gen7.0 layouts; Haswell is Gen7.5.
  bool gen75() const { return hsw(); }
};

// Matches a PCI function (section 1). `*out` is written only on Ok.
[[nodiscard]] IdentifyResult identify(const PciIdentity& pci, Gen7Variant* out);
// Matches a device ID alone (no class, location or subsystem checks): for tables and tests.
[[nodiscard]] bool variant_of_device(uint16_t device_id, Gen7Variant* out);

// Engines (section 1 feature summary). Bit positions follow intel_mem::EngineClass.
struct EngineMask {
  bool render = true, video = true, blitter = true, video_enhance = false;
};

// The facts of section 1's feature summary and the per-chip numbers the other sections use.
struct Gen7Facts {
  uint16_t graphics_version;      // x 100: 700 (Ivy Bridge, Bay Trail), 750 (Haswell)
  EngineMask engines;
  bool llc;                       // a last-level cache shared with the CPU
  bool ggtt_coherent;             // GGTT entries usable without the flush register write (section 6)
  bool rc6p;                      // deep RC6 (Ivy Bridge only)
  uint8_t l3_parity_slices;       // 0 (Bay Trail), 1, 2 (Haswell GT3)
  uint8_t fence_count;            // 32, Bay Trail 16 (section 9)
  uint8_t dma_address_bits;       // 40; Haswell 39 (section 9: the PPGTT bit-11 collision is avoided by staying below 512 GiB)
  uint8_t ppgtt_address_bits;     // 31 (aliasing PPGTT, 2 GiB)
  uint32_t timestamp_hz;          // 12.5 MHz (section 3)
  uint16_t push_constant_kib;     // 16, Haswell GT3 32 (section 11)
  uint8_t l3_high_priority_credits;     // L3SQCREG1 defaults (section 11): 3 Gen7, 4 Haswell
  uint8_t l3_general_priority_credits;  // 7 Ivy Bridge, 0xd Bay Trail, 0xc Haswell
  uint16_t gpgpu_scratch_max_kib;       // per-thread scratch: 12 KiB (Ivy Bridge, Bay Trail), 2048 KiB (Haswell)
};
Gen7Facts facts(const Gen7Variant& variant);

// The tables of sections 3, 10 and 11 for the variant's chip. Never null for a valid variant.
const doc::Resources& resources(const Gen7Variant& variant);
const doc::UrbLimits& urb_limits(const Gen7Variant& variant);
const doc::ClearParameters& clear_parameters(const Gen7Variant& variant);
// The L3 configurations a chip may use (section 11): Ivy Bridge and Haswell share a table, Bay Trail has its own.
ArrayView<const doc::L3Config> l3_configs(const Gen7Variant& variant);

// The compute thread count for MEDIA_VFE_STATE (section 11: max_compute_threads x subslices, over all slices).
uint32_t compute_threads(const Gen7Variant& variant);

// The device description and the engines for the MemoryAndSubmission unit.
intel_mem::IntelMemDevice mem_device(const Gen7Variant& variant);
intel_mem::EngineSet engine_set(const Gen7Variant& variant);

// Engine register bases (section 3).
inline constexpr uint32_t kRenderBase = 0x2000, kVideoBase = 0x12000, kBlitterBase = 0x22000, kVideoEnhanceBase = 0x1a000;
// Hardware status page address registers (section 5; not base-relative on Gen7) and the per-engine fault registers (in the same order).
inline constexpr uint32_t kRenderHwsPga = 0x4080, kVideoHwsPga = 0x4180, kBlitterHwsPga = 0x4280, kVideoEnhanceHwsPga = 0x4380;
inline constexpr uint32_t kRenderFault = 0x4094, kVideoFault = 0x4194, kBlitterFault = 0x4294, kVideoEnhanceFault = 0x4394;

}  // namespace hardware::intel_gen7
