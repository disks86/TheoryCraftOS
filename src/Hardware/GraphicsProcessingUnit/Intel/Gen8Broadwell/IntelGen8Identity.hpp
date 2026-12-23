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

// Which Gen8 device a PCI function is, and what that decides (docs/Hardware/Intel/Gen8Broadwell.md sections 1 and 5.1):
//
//  - the device table of 1.1 and 1.2 (every Broadwell and Cherryview device ID with its GT level, form factor, the largest
//    slice x subslice x EU geometry, the second video engine, the marketing name Mesa knows);
//  - the feature row of 1.3 and the state limits Mesa programs (L3 banks, thread and URB-entry limits);
//  - the engines of 5.1 (base, reset domain, interrupt bank and shift, Cherryview forcewake domain, TLB control register);
//  - the IntelMemDevice the memory-and-submission unit takes for it.
//
// The geometry here is the largest the device ID allows; what a part really has is read from its fuses (IntelGen8Topology).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"

namespace hardware::intel_gen8 {

inline constexpr uint16_t kIntelVendor = 0x8086;

enum class Gen8Platform : uint8_t { Broadwell, Cherryview };

// Broadwell GT level from device ID bits 5:4 (1.1): 0 GT1, 1 GT2, 2 GT3, 3 the "reserved" IDs (GT level 3 in the kernel, the engine list of
// GT1/GT2). Cherryview has a single level.
enum class Gen8Gt : uint8_t { Gt1, Gt2, Gt3, Reserved, Cherryview };

// The low nibble of a Broadwell device ID (1.1).
enum class Gen8FormFactor : uint8_t {
  HaloOrUlt,     // 0x2
  Ult,           // 0x6
  Server,        // 0xa
  UltIris,       // 0xb
  Workstation,   // 0xd
  Ulx,           // 0xe
  SoC,           // Cherryview
};

// The engines of 5.1, in the order of that table.
enum class Gen8Engine : uint8_t { Rcs, Vcs0, Vcs1, Bcs, Vecs, Count };
inline constexpr uint32_t kGen8EngineCount = static_cast<uint32_t>(Gen8Engine::Count);
using Gen8EngineMask = uint8_t;   // bit n: Gen8Engine n
constexpr Gen8EngineMask engine_bit(Gen8Engine engine) { return static_cast<Gen8EngineMask>(1u << static_cast<uint32_t>(engine)); }

enum class Gen8ForcewakeDomain : uint8_t { Render, Media, None };

struct Gen8EngineInfo {
  const char* name;
  intel_mem::EngineClass engine_class;
  uint8_t instance;
  uint32_t base;                  // MMIO base
  uint32_t reset_bit;             // GDRST bit (5.1, 5.5)
  uint8_t interrupt_bank;         // GT bank (14.2)
  uint8_t interrupt_shift;        // 0 or 16 inside the bank
  uint32_t master_bit;            // the GEN8_MASTER_IRQ summary bit of the engine's half-bank (14.1)
  Gen8ForcewakeDomain cherryview_domain;   // the well its registers need on Cherryview (5.1 "CHV FW")
  uint32_t tlb_control;           // RTCR, M1TCR, M2TCR, BTCR, VTCR (5.2, 9.5)
};

// The fixed facts of an engine. Never null for a valid engine.
const Gen8EngineInfo& gen8_engine_info(Gen8Engine engine);
const char* gen8_engine_name(Gen8Engine engine);

struct Gen8DeviceInfo {
  uint16_t device_id;
  Gen8Platform platform;
  Gen8Gt gt;
  Gen8FormFactor form_factor;
  uint8_t gt_level;               // as the kernel numbers it: 1, 2, 3 (the reserved IDs too); Cherryview 1
  uint8_t max_slices;             // the geometry of 1.1 / 1.2 (largest)
  uint8_t max_subslices_per_slice;
  uint8_t max_eus_per_subslice;
  bool has_vcs1;                  // the second video engine (Broadwell GT3 only)
  const char* name;               // the marketing name where Mesa knows one
};

// The device of a PCI device ID, or null if it is not a Gen8 device.
const Gen8DeviceInfo* gen8_find_device(uint16_t device_id);
// Every known device (28: 24 Broadwell, 4 Cherryview), for the registration's PCI patterns and for tests.
uint32_t gen8_device_count();
const Gen8DeviceInfo& gen8_device_at(uint32_t index);
const char* gen8_form_factor_name(Gen8FormFactor form);

// The engines a device has (5.1: VCS1 only on GT3).
Gen8EngineMask gen8_engines(const Gen8DeviceInfo& device);
bool gen8_has_engine(const Gen8DeviceInfo& device, Gen8Engine engine);

// The feature row of 1.3.
struct Gen8Features {
  uint32_t ppgtt_levels;          // 4 (48-bit) Broadwell, 3 (32-bit) Cherryview
  uint32_t ppgtt_address_bits;
  bool has_llc;                   // last-level cache shared with the CPU
  bool ggtt_coherent;             // GGTT writes coherent without the aperture exclusion of 9.2
  uint32_t dma_address_bits;      // 39
  uint32_t forcewake_domains;     // 1 (render) or 2 (render, media)
  bool forcewake_thread_status;   // the GT_THREAD_STATUS wait (Broadwell)
  bool frequency_through_punit;   // Cherryview: RPS through the Punit (15.2), Broadwell: RPNSWREQ in 50 MHz units
  bool display_vlv_iir;           // the Valleyview display IIR beside the master register (14.4)
  uint32_t eu_threads;            // 7 per EU
  uint32_t timestamp_hz;          // 12.5 MHz (80 ns)
  uint32_t mesa_platform_id;      // 11 Broadwell, 13 Cherryview
  bool read_only_pages;           // read-only PPGTT pages
  bool engine_reset;              // per-engine reset
};
Gen8Features gen8_features(const Gen8DeviceInfo& device);

// The limits of 1.3 that Mesa programs into state. Stages are indexed VS, HS, DS, GS.
enum class Gen8Stage : uint8_t { Vs, Hs, Ds, Gs };
struct Gen8Limits {
  uint32_t l3_banks;
  uint32_t max_vs_threads, max_hs_threads, max_ds_threads, max_gs_threads;
  uint32_t max_ps_threads;               // whole device
  uint32_t max_threads_per_psd;          // per pixel shader dispatcher
  uint32_t max_cs_threads_per_subslice;  // the mainline value (42 on Cherryview, see 1.3)
  uint32_t min_urb_entries[4];
  uint32_t max_urb_entries[4];
  uint32_t push_constant_bytes;          // 32 KiB
};
Gen8Limits gen8_limits(const Gen8DeviceInfo& device);

// The memory-and-submission unit's view of the device. `edram`: from HSW_EDRAM_CAP (5.9), never from the ID.
intel_mem::IntelMemDevice gen8_mem_device(const Gen8DeviceInfo& device, uint8_t revision, bool edram);

// The engines as the memory-and-submission unit's bit sets (instance bits per class).
struct Gen8EngineClasses {
  uint16_t render, video, video_enhance, copy;
};
Gen8EngineClasses gen8_engine_classes(Gen8EngineMask engines);

}  // namespace hardware::intel_gen8
