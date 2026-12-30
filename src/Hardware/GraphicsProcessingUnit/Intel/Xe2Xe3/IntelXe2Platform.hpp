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

// Which Xe2, Xe3 or Xe3P device this is (docs/Hardware/Intel/Xe2Xe3.md sections 1, 3.1, 4): the platform a PCI device ID belongs to and
// the properties that follow from it (1.2, 1.5, 1.6), the IP versions read from GMD_ID and what each provides (1.3, 1.4), the display
// IP version, and the engines with their classes, register bases, GTs and forcewake wells (3.1).
//
// The platform comes from the PCI ID; the IP versions are always the values read from the device (1.1: "always decide by the value
// read from the device"). Everything here is a pure function of those numbers.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_xe2 {

// --- 1.1, 1.2: platforms and PCI IDs

enum class Xe2Platform : uint8_t { LunarLake, Battlemage, PantherLake, WildcatLake, NovaLakeS, NovaLakeP, CrescentIsland, Count };
enum class Xe2Subplatform : uint8_t { None, BattlemageG21 };

const char* platform_name(Xe2Platform platform);   // "Lunar Lake", ...
const char* platform_code(Xe2Platform platform);   // "LNL", ...

inline constexpr uint16_t kIntelVendor = 0x8086;
// Bits of the standard PCI command register: the device's own (IntelXe2Instance) and the I2C controller's PCI-style one (15.9).
inline constexpr uint32_t kPciCommandMemory = 1u << 1, kPciCommandBusMaster = 1u << 2, kPciCommandIntxDisable = 1u << 10;
inline constexpr uint32_t kPciCommandMaster = kPciCommandBusMaster;
inline constexpr uint8_t kPciClassDisplay = 0x03, kPciSubclassVga = 0x00;

struct Xe2PciId {
  uint16_t device;
  Xe2Platform platform;
  Xe2Subplatform subplatform;
};
// Every device ID of 1.2, in the order of its table.
ArrayView<const Xe2PciId> pci_ids();

enum class PciMatch : uint8_t {
  Match,            // the unit drives this function
  NotIntel,         // another vendor
  UnknownDevice,    // an Intel ID that is not in 1.2 (Mesa's extra 0xE215 is one)
  WrongClass,       // an integrated part or Battlemage function that is not a VGA display controller
  NeedsForce,       // Crescent Island and Nova Lake P: bound only when the user forces it (1.2)
};
const char* pci_match_name(PciMatch match);

// 1.2: integrated devices and Battlemage match as class "VGA display controller" (0x03/0x00); Crescent Island on its device ID alone,
// whatever its class. `force` binds the parts Linux binds only when forced. `out` gets the table row on Match (and on NeedsForce).
[[nodiscard]] PciMatch match_pci(uint16_t vendor, uint16_t device, uint8_t class_code, uint8_t subclass, bool force, Xe2PciId* out);

// --- 1.5: per-platform properties

struct Xe2PlatformProperties {
  bool discrete;                       // local memory (VRAM)
  uint8_t dma_address_bits;            // 46 or 52
  uint8_t va_bits;                     // GPU virtual address width: 48 or 57
  uint8_t page_table_levels;           // 5 everywhere (the root is a level-4 table)
  bool has_display;
  bool has_flat_ccs;
  uint8_t gts_per_tile;                // 2
  bool fault_vm_needs_scratch;         // scratch page needed for fault-mode VMs
  bool sriov;
  bool pxp;                            // protected content
  bool pcode_power_and_thermal;        // pcode power limits, thermal info (hardware monitor)
  bool late_binding;                   // fan-control / voltage-regulator late-bound firmware
  bool nvm;                            // on-card flash through the GSC
  bool csc_heci;                       // the CSC HECI interface (Battlemage; Crescent Island has the NVM only)
  bool i2c;                            // I2C controller in the device
  bool soc_remapper_telemetry;
  bool soc_remapper_sysctrl;
  bool sysctrl_ras_mert;               // system controller mailbox, RAS error counters, MERT
  bool page_reclaim_hw_assist;
  bool cached_page_tables;
  bool driver_pme_wake;                // PME wake from D3 handled by the driver
  bool preproduction_detection;        // FUSE2 bit 2 is checked (7.1 step 22)
  bool match_by_id_only;               // 1.2: Crescent Island, whatever its PCI class
  bool needs_force;                    // 1.2: bound only when forced
  bool multi_lrc_video;                // parallel submission on video decode and enhancement (every platform)
};
const Xe2PlatformProperties& platform_properties(Xe2Platform platform);

// --- 1.3, 1.4: IP versions from GMD_ID

// A version is architecture * 100 + release (20.04 is 2004).
struct Xe2GraphicsIp {
  uint16_t version;
  const char* name;                    // "Xe2_LPG", ...
  bool indirect_ring_state;            // 35.10, 35.11
  bool uncorrectable_error_reporting;  // 35.10, 35.11
  bool multi_queue;                    // copy and compute classes (35.10, 35.11)
  bool has_render;                     // not 35.11
  bool access_counters;                // not 35.11
  uint8_t xecore_fuse_words;           // 3, or 4 on 35.11 (7.4)
};
struct Xe2MediaIp {
  uint16_t version;
  const char* name;                    // "Xe2_HPM", ...
  bool uncorrectable_error_reporting;  // 35.03
};
// The tables of 1.3; null for a version the device does not support.
const Xe2GraphicsIp* graphics_ip(uint16_t version);
const Xe2MediaIp* media_ip(uint16_t version);
ArrayView<const Xe2GraphicsIp> graphics_ips();
ArrayView<const Xe2MediaIp> media_ips();

// 1.3: the revision field is the stepping, four per letter: 0 = A0, 1 = A1, 4 = B0, ...
struct Xe2Stepping {
  uint8_t revision = 0;
  char letter() const { return static_cast<char>('A' + revision / 4u); }
  uint8_t digit() const { return static_cast<uint8_t>(revision % 4u); }
};
inline constexpr uint8_t stepping_value(char letter, uint8_t digit) { return static_cast<uint8_t>((letter - 'A') * 4 + digit); }
inline constexpr uint8_t kStepA0 = stepping_value('A', 0), kStepB0 = stepping_value('B', 0), kStepC0 = stepping_value('C', 0);

// 1.3: Nova Lake P derives its *platform* stepping from the PCI revision (A0 + revision); on the others the platform stepping is not used.
uint8_t platform_stepping(Xe2Platform platform, uint8_t pci_revision);

// 1.6: the stepping Mesa's shader compiler takes from the PCI revision. `release` is true for "any other revision" (a release stepping).
struct ShaderStepping {
  uint8_t stepping;   // kStepA0, ... when !release
  bool release;
};
ShaderStepping shader_stepping(Xe2Platform platform, uint8_t pci_revision);

// The display block's own ID register (1.3, 12): same architecture and release fields as GMD_ID.
inline constexpr uint32_t kDisplayGmdId = 0x510A0;
// 12: the display versions of these platforms: 14.01 (Battlemage), 20.00 (Lunar Lake), 30.00 (Panther Lake), 30.02 (Wildcat Lake),
// 35.00 (Nova Lake). 0 for none.
uint16_t expected_display_version(Xe2Platform platform);
bool display_version_known(uint16_t version);

// --- 3.1: engines

using EngineClass = intel_mem::EngineClass;   // the hardware class numbers: render 0, video 1, enhance 2, copy 3, other 4, compute 5

enum class EngineId : uint8_t {
  Rcs0,
  Bcs0, Bcs1, Bcs2, Bcs3, Bcs4, Bcs5, Bcs6, Bcs7, Bcs8,
  Ccs0, Ccs1, Ccs2, Ccs3,
  Vcs0, Vcs1, Vcs2, Vcs3, Vcs4, Vcs5, Vcs6, Vcs7,
  Vecs0, Vecs1, Vecs2, Vecs3,
  Gsccs0,
  Count,
};
inline constexpr uint32_t kEngineCount = static_cast<uint32_t>(EngineId::Count);
using EngineMask = uint32_t;   // bit n: EngineId n
constexpr EngineMask engine_bit(EngineId id) { return EngineMask{1} << static_cast<uint32_t>(id); }

enum class Gt : uint8_t { Primary = 0, Media = 1 };

struct Xe2Engine {
  EngineId id;
  const char* name;                // "rcs0", ...
  EngineClass engine_class;
  uint8_t instance;                // the hardware instance (gsccs0: 6)
  uint32_t base;                   // MMIO base as 3.1 lists it, without the media displacement
  Gt gt;
  intel_mem::Domain domain;        // its forcewake well
};
const Xe2Engine& engine(EngineId id);
ArrayView<const Xe2Engine> engines();
// The base as accessed: media engines with the 0x380000 displacement added (3.1).
uint32_t engine_mmio_base(EngineId id);

// The class numbers of the three numbering schemes of 3.1.
uint8_t guc_class(EngineClass engine_class);
// The user interface's class; false for "other", which is not exposed.
[[nodiscard]] bool uapi_class(EngineClass engine_class, uint8_t* out);

// The engines the IP descriptors name (1.4, 7.4). Graphics 20.xx/30.xx/35.10: rcs0, bcs0, bcs8, ccs0 to ccs3; 35.11: bcs1 to bcs8 and
// ccs0 to ccs3 (no render engine, no bcs0; see the status file). Media (every version of 1.3): vcs0 to vcs7, vecs0 to vecs3, gsccs0.
EngineMask graphics_ip_engines(uint16_t graphics_version);
EngineMask media_ip_engines(uint16_t media_version);

// --- The identified device

struct Xe2Identity {
  Xe2Platform platform = Xe2Platform::Count;
  Xe2Subplatform subplatform = Xe2Subplatform::None;
  uint16_t device_id = 0;
  uint8_t pci_revision = 0;
  const Xe2GraphicsIp* graphics = nullptr;
  Xe2Stepping graphics_step;
  const Xe2MediaIp* media = nullptr;
  Xe2Stepping media_step;
  uint16_t display_version = 0;    // 0: no display block (Crescent Island) or not read

  bool valid() const { return platform < Xe2Platform::Count && graphics != nullptr && media != nullptr; }
  const Xe2PlatformProperties& properties() const { return platform_properties(platform); }
  uint16_t graphics_version() const { return graphics ? graphics->version : 0; }
  uint16_t media_version() const { return media ? media->version : 0; }
};

enum class IdentifyStatus : uint8_t {
  Ok,
  Dead,                    // GMD_ID read all-ones: the device is not answering
  BadGmdId,                // zero or not decodable
  UnsupportedGraphics,     // a graphics version not in 1.3
  UnsupportedMedia,        // a media version not in 1.3
};
const char* identify_status_name(IdentifyStatus status);

// 1.3, 7.1 step 7: decodes the two GMD_ID values (graphics 0xD8C, media 0x380D8C) for a matched PCI device. On failure `out` is untouched.
[[nodiscard]] IdentifyStatus identify(const Xe2PciId& pci, uint8_t pci_revision, uint32_t graphics_gmd_id, uint32_t media_gmd_id,
                                      Xe2Identity* out);
// The display block's version from its GMD_ID register value (0 for no display, a zero or all-ones register).
uint16_t decode_display_version(uint32_t display_gmd_id);

// Version ranges as the workaround tables write them ("20.01 to 20.04" is inclusive). Steppings: "A0 up to, not including, B0".
inline constexpr bool version_in(uint16_t version, uint16_t first, uint16_t last) { return version >= first && version <= last; }
inline constexpr bool stepping_in(uint8_t revision, uint8_t from, uint8_t until) { return revision >= from && revision < until; }

// --- 1.6: Mesa's view of the device (what a user-space driver on this OS assumes)

enum class RayTracing : uint8_t { Yes, No, NotListed };
struct Xe2MesaView {
  uint16_t verx10;                       // 200, 300, 350
  RayTracing ray_tracing;                // by device ID: none on Wildcat Lake and Nova Lake S/HX; NotListed for IDs Mesa lacks
  uint32_t prefetch_render_bytes;        // 4096: padding to keep clear at the end of a batch
  uint32_t prefetch_compute_bytes;       // 1024
  uint32_t prefetch_other_bytes;         // 512
  uint32_t slm_largest_kib;              // largest shared local memory per thread group: 160 (Xe2), 128 (Xe3); 0: hwconfig (Xe3P)
  uint32_t slm_preferred_kib;            // the preferred-size limit: 160 (Xe2), 192 (Xe3); 0: hwconfig
  uint32_t slm_workaround_kib;           // Xe2 with workaround 16018610683: 128; 0 where the workaround does not apply
  bool compute_threads_capped_32;        // Xe3 and later: work group limited to min(max compute threads, 32)
  bool native_32x32_multiply;            // Xe3P: also the 64-bit semaphore token
  uint8_t grf_per_thread;                // 64 (variable with VRT on Xe3 and later)
  uint8_t threads_per_eu;                // 8
};
Xe2MesaView mesa_view(const Xe2Identity& identity);

// --- For the wave 1 units

// The intel_mem device of this identity: Lunar Lake, Battlemage, Panther Lake (Wildcat Lake and Nova Lake S, graphics 30), or
// Xe3pAndLater (graphics 35), with the versions read from GMD_ID and the PCI revision.
intel_mem::IntelMemDevice mem_device(const Xe2Identity& identity);

}  // namespace hardware::intel_xe2
