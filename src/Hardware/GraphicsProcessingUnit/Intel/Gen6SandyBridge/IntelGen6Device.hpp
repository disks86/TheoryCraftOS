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

// Which Sandy Bridge part a PCI function is, and what that decides (docs/Hardware/Intel/Gen6SandyBridge.md sections 1, 4, 7.1, 16):
//
//  - the seven device IDs with their form (desktop, mobile, server) and tier (GT1, GT2); there is no chip-ID register beyond the PCI
//    device and revision IDs;
//  - the per-tier limits (EUs, threads, URB) and the limits of the 3D pipeline;
//  - the probe sizes of 7.1 step 3: the GTT entry table and address space from GMCH control, the stolen memory from GMS and BSM, the
//    aperture from BAR 2's size (checked for plausibility, never assumed);
//  - the blitter quirk of section 16 (pre-production revisions below 8).
//
// The memory and submission parts come from the MemoryAndSubmission unit: device() gives the intel_mem::IntelMemDevice they take.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_gen6 {

inline constexpr uint16_t kIntelVendor = 0x8086;

enum class Tier : uint8_t { Gt1, Gt2 };
enum class FormFactor : uint8_t { Desktop, Mobile, Server };

// Section 1, "Per-tier limits". Threads per EU are the PRM's (4 and 5), which the document says to size per-thread resources from.
struct TierLimits {
  uint8_t execution_units;
  uint8_t threads_per_eu;
  uint16_t max_vs_threads;
  uint16_t max_gs_threads;
  uint16_t max_gs_threads_rendering_disabled;
  uint16_t max_wm_threads;
  uint32_t urb_bytes;
  uint16_t urb_vs_entries_min, urb_vs_entries_max;
  uint16_t urb_gs_entries_min, urb_gs_entries_max;

  uint32_t hardware_threads() const { return uint32_t{execution_units} * threads_per_eu; }
};

// Section 1, "Limits of the 3D pipeline".
struct PipelineLimits {
  static constexpr uint32_t kMax2dSize = 8192;          // 2D, cube and render target width and height
  static constexpr uint32_t kMax3dSize = 2048;          // per axis
  static constexpr uint32_t kMaxArrayLayers = 512;
  static constexpr uint32_t kMipLevels = 14;            // LOD 0 to 13
  static constexpr uint32_t kRenderTargets = 8;
  static constexpr uint32_t kVertexBuffers = 33;
  static constexpr uint32_t kVertexElements = 34;
  static constexpr uint32_t kViewports = 16;
  static constexpr uint32_t kMinPointSizeEighths = 1;     // 0.125 pixels, in units of 1/8
  static constexpr uint32_t kMaxPointSizeEighths = 2047;  // 255.875 pixels
  static constexpr uint32_t kMinAnisotropy = 2, kMaxAnisotropy = 16;
  // Multisampling: 1x and 4x only.
  static constexpr bool sample_count_supported(uint32_t samples) { return samples == 1 || samples == 4; }
};

// Common to both tiers (section 1).
inline constexpr uint64_t kTimestampHz = 12'500'000;      // render engine timestamp, 80 ns per tick
inline constexpr uint32_t kTimestampNs = 80;
inline constexpr uint32_t kTimestampBits = 36;            // usable width of RING_TIMESTAMP and post-sync timestamps
inline constexpr uint32_t kDmaAddressBits = 40;
inline constexpr uint32_t kEngineCount = 3;               // render, video (BSD), blitter; no VECS, no second VCS

struct DeviceEntry {
  uint16_t device_id;
  FormFactor form;
  Tier tier;
  const char* name;   // marketing name
};
// The table of section 1, in its order.
inline constexpr DeviceEntry kDevices[] = {
    {0x0102, FormFactor::Desktop, Tier::Gt1, "HD Graphics 2000"},
    {0x010A, FormFactor::Server, Tier::Gt1, "HD Graphics 2000"},
    {0x0112, FormFactor::Desktop, Tier::Gt2, "HD Graphics 3000"},
    {0x0122, FormFactor::Desktop, Tier::Gt2, "HD Graphics 3000"},
    {0x0106, FormFactor::Mobile, Tier::Gt1, "HD Graphics 2000"},
    {0x0116, FormFactor::Mobile, Tier::Gt2, "HD Graphics 3000"},
    {0x0126, FormFactor::Mobile, Tier::Gt2, "HD Graphics 3000"},
};
inline constexpr uint32_t kDeviceCount = sizeof(kDevices) / sizeof(kDevices[0]);

const TierLimits& tier_limits(Tier tier);

// One identified device.
struct Identity {
  uint16_t device_id = 0;
  uint8_t revision = 0;
  FormFactor form = FormFactor::Desktop;
  Tier tier = Tier::Gt1;
  const char* name = nullptr;

  const TierLimits& limits() const { return tier_limits(tier); }
  // Section 16: revisions below 8 are pre-production parts with a broken blitter (xf86-video-intel); the unit then does not use BCS.
  bool blitter_usable() const { return revision >= 8; }
  // The device the MemoryAndSubmission parts take (Platform::SandyBridge, this revision, mobile for the mobile IDs).
  intel_mem::IntelMemDevice device() const;
};

// Section 1: vendor 0x8086, one of the seven device IDs, class 0x03 (display) with subclass 0x00 (VGA) or 0x80 (other), at 00:02.0.
// `class_code` and `subclass` are the PCI class bytes. Empty for anything else.
Optional<Identity> identify(uint16_t vendor, uint16_t device_id, uint8_t class_code, uint8_t subclass, uint8_t revision);
// The location rule of section 1 (bus 0, device 2, function 0).
constexpr bool expected_location(uint8_t bus, uint8_t device, uint8_t function) { return bus == 0 && device == 2 && function == 0; }

// ---------------------------------------------------------------- probe sizes (4, 7.1 step 3)

inline constexpr uint32_t kConfigGmchControl = 0x50;   // 16 bits: GGMS bits 9:8, GMS bits 7:3
inline constexpr uint32_t kConfigBsm = 0x5C;           // 32 bits: bits 31:20 base of stolen memory
inline constexpr uint32_t kBsmBaseMask = 0xFFF00000u;
inline constexpr uint64_t kBar0Bytes = 4ull << 20;     // registers in the first 2 MiB, GTT entries in the second
inline constexpr uint64_t kRegisterBytes = 2ull << 20;
inline constexpr uint64_t kGttEntriesOffset = 2ull << 20;
inline constexpr uint32_t kMchbarMirror = 0x140000;    // BAR 0 offset of MCHBAR offset 0

struct ProbeSizes {
  uint64_t gtt_bytes = 0;          // size of the entry table (GGMS MiB)
  uint64_t ggtt_entries = 0;       // gtt_bytes / 4
  uint64_t address_space = 0;      // entries * 4 KiB (2 GiB with 2 MiB of entries)
  uint64_t stolen_bytes = 0;       // GMS * 32 MiB, 0 when there is none
  uint64_t stolen_base = 0;        // BSM bits 31:20
  uint64_t aperture_bytes = 0;     // BAR 2's size: the CPU-visible part of the address space
};

// Decodes the configuration words and checks section 18 item 1: a GTT entry table exists (GGMS 1 or 2), the aperture is a power of two,
// at least one page and no larger than the address space, stolen memory (if any) has a base. Invalid with *out untouched otherwise.
[[nodiscard]] intel_mem::MemStatus decode_probe_sizes(const Identity& identity, uint16_t gmch_control, uint32_t bsm, uint64_t aperture_bytes,
                                                      ProbeSizes* out);

}  // namespace hardware::intel_gen6
