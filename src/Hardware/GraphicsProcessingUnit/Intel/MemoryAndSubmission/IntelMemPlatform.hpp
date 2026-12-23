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

// Which Intel graphics platform a device is, and what that decides for memory and submission (docs/Hardware/Intel/MemoryAndSubmission.md
// sections 1, 4.1, 4.3, 9.2, 9.4, 10.1): the GGTT entry format, the per-process tables, the submission mode, the forcewake scheme, the
// fence count, whether there is an aperture, the DMA address width, how the GTT half of BAR 0 may be mapped, the engine register bases.
//
// The PCI device ID lists are in the per-generation documents; the family unit that matched the device passes the platform in. From Meteor
// Lake on the versions are read from GMD_ID (gmd_id_decode) and given to IntelMemDevice as well.
#pragma once
#include <stdint.h>

namespace hardware::intel_mem {

enum class Platform : uint8_t {
  // gen 2
  I830, I845G, I85x, I865G,
  // gen 3
  I915G, I915GM, I945G, I945GM, G33, Pineview,
  // gen 4 (965), 4.5 (G4x: G45, GM45, G41, ...), 5
  I965G, I965GM, G4x, Ironlake,
  // gen 6, 7, 7.5
  SandyBridge, IvyBridge, Valleyview, Haswell,
  // gen 8
  Broadwell, Cherryview,
  // gen 9
  Skylake, Broxton, KabyLake, Geminilake, CoffeeLake, CometLake,
  // gen 11
  IceLake, ElkhartLake, JasperLake,
  // gen 12 (Xe_LP)
  TigerLake, RocketLake, Dg1, AlderLake, RaptorLake,
  // 12.50 and later
  XeHpSdv, Dg2, AtsM, PonteVecchio, MeteorLake, ArrowLake,
  // Xe2, Xe3 and later (graphics 20, 30, 35)
  LunarLake, Battlemage, PantherLake, Xe3pAndLater,
  Count,
};

// The GGTT entry formats of 9.2.
enum class GgttFormat : uint8_t {
  I810,          // bit 0 valid, bit 1 local memory, bits 31:12 address
  I830,          // i830 to 945: bits 2:1 = 3 for cached system memory
  G33,           // G33, Pineview, 965, G4x, Ironlake: as I830, bits 7:4 = address bits 35:32
  SandyBridge,   // bits 2:1 cache (1 uncached, 2 LLC), bits 11:4 = address bits 39:32
  IvyBridge,     // as Sandy Bridge, 3 = LLC + L3
  Valleyview,    // bit 1 writable, bit 2 snooped
  Haswell,       // bits 10:4 = address bits 38:32, 4-bit cache control in bits 11, 3:1
  Gen8,          // 64-bit, bit 0 present, address bits 45:12
  Discrete,      // DG1, DG2: as Gen8, bit 1 = device local memory
  MeteorLake,    // 64-bit, bit 1 local, bits 11:2 VF number, bits 53:52 PAT index, address bits 51:12
};

// The per-process tables of 9.3.
enum class PpgttKind : uint8_t {
  None,       // gen 2 to 5
  Aliasing,   // gen 6, 7: two levels, 32-bit entries, 2 GiB, directory in the GGTT
  Full3,      // three levels, 32-bit address space (Cherryview)
  Full4,      // four levels, 48 bits (Broadwell to Meteor Lake)
  Full5,      // five levels (Xe2 and later, Ponte Vecchio)
};

// How work reaches the engines (section 1, 10).
enum class Submission : uint8_t {
  RingBuffer,     // gen 2 to 7
  Execlists,      // gen 8 to 12.10 (GuC optional from gen 9)
  GucPreferred,   // 12.50 and later: the GuC in practice; execlists exist
};

// The forcewake scheme of 6.2 to 6.4.
enum class ForcewakeScheme : uint8_t {
  None,           // gen 2 to 4
  IronlakeDummy,  // gen 5: a dummy write before every access (6.3), no wells
  SandyBridge,    // one well, 0xa18c / 0x130090
  IvyBridge,      // FORCEWAKE_MT 0xa188 / 0x130040, after the ECOBUS probe (may fall back to Sandy Bridge)
  Haswell,        // Haswell and Broadwell: 0xa188 / 0x130044
  Valleyview,     // render and media wells at 0x1300b0..0x1300bc (Valleyview and Cherryview)
  Gen9,           // GT, render, media
  Gen11,          // GT, render, one well per video decode / enhance engine, GSC (gen 11 to 12.55)
  MeteorLake,     // as Gen11 with the GT acknowledge at 0xdfc, once per GT (12.70 and later)
};

// The engine classes of the hardware (10.3.2).
enum class EngineClass : uint8_t { Render = 0, Video = 1, VideoEnhance = 2, Copy = 3, Other = 4, Compute = 5 };

// The forcewake range table and shadow table of the Forcewake companion a platform uses (IntelMemForcewakeTables.hpp).
enum class ForcewakeTable : uint8_t { None, Gen6To8, Valleyview, Cherryview, Gen9, Gen11, Gen12, Dg2, MtlPrimary, MtlMedia };
enum class ShadowTable : uint8_t { None, Gen8Gen9, Gen11, Gen12, Dg2, MtlPrimary, MtlMedia };

struct PlatformInfo {
  const char* name;
  uint16_t graphics_version;   // x 100: 200, 300, 400, 450, 500, 600, 700, 750, 800, 900, 1100, 1200, 1210, 1250, 1255, 1260, 1270, 2000, 3000, 3500
  bool mobile_or_soc;          // a mobile chipset or SoC part (where 9.1 and 9.4 distinguish)
  bool discrete;               // a card with local memory
};

// The fixed facts of a platform. Never null for a valid platform.
const PlatformInfo& platform_info(Platform platform);

// One device: the platform plus what is read from the hardware (versions from GMD_ID on 12.70 and later; revision from PCI).
struct IntelMemDevice {
  Platform platform = Platform::Count;
  uint16_t graphics_version = 0;   // x 100; platform_info's unless GMD_ID gave another
  uint16_t media_version = 0;      // x 100; 0 before Meteor Lake (no separate media GT)
  uint8_t revision = 0;
  bool vtd_active = false;         // an IOMMU translates the device's DMA (Ironlake GTT mapping, 9.1 stolen use before gen 8)
  bool has_edram = false;          // Haswell Iris Pro (9.2 cache values, 9.5)
  bool mobile = false;             // a mobile part (G4x: GM45 rather than G45; 9.4 swizzle rules); platform_info's default

  [[nodiscard]] bool valid() const { return platform < Platform::Count && graphics_version != 0; }
  uint32_t gen() const { return graphics_version / 100u; }   // the integer generation ("gen 9")
};

// The device for a platform with the platform's own graphics version (and media version 13.00 on Meteor Lake and Arrow Lake).
IntelMemDevice make_device(Platform platform, uint8_t revision = 0);

GgttFormat ggtt_format(const IntelMemDevice& device);
uint32_t ggtt_entry_bytes(const IntelMemDevice& device);           // 4 on gen 2 to 7, 8 from gen 8
PpgttKind ppgtt_kind(const IntelMemDevice& device);
Submission submission_mode(const IntelMemDevice& device);
ForcewakeScheme forcewake_scheme(const IntelMemDevice& device);
ForcewakeTable forcewake_table(const IntelMemDevice& device, bool media_gt);
ShadowTable shadow_table(const IntelMemDevice& device, bool media_gt);
uint32_t fence_count(const IntelMemDevice& device);                // 0 where there is no aperture (9.4)
bool has_aperture(const IntelMemDevice& device);                   // a CPU window onto the GGTT through BAR 2 (3, 4.1)
uint32_t dma_address_bits(const IntelMemDevice& device);           // 4.1 (see the status file for the gen 8+ values)
bool gtt_write_combining_allowed(const IntelMemDevice& device);    // 4.1: false where the GTT half of BAR 0 must be mapped uncached
bool has_physical_status_page(const IntelMemDevice& device);       // 10.1 step 2: HWS_PGA takes a bus address
bool has_media_gt(const IntelMemDevice& device);                   // Meteor Lake and later: a second GT at 0x380000

// The second GT of Meteor Lake and later starts here in BAR 0 (4.3).
inline constexpr uint32_t kMediaGtOffset = 0x380000;

// The register base of an engine (4.3); false if the engine does not exist on that generation. On a media GT the caller adds
// kMediaGtOffset where 4.3 says so (IntelMemUncore does it for the GT-level registers).
[[nodiscard]] bool engine_base(const IntelMemDevice& device, EngineClass engine_class, uint32_t instance, uint32_t* base);

// GMD_ID (0xd8c graphics, 0x380d8c media): architecture bits 31:22, release 21:14, revision 5:0.
struct GmdId {
  uint16_t architecture = 0;
  uint16_t release = 0;
  uint8_t revision = 0;
  uint16_t version() const { return static_cast<uint16_t>(architecture * 100u + release); }   // x 100
};
inline constexpr uint32_t kGmdIdGraphics = 0xd8c;
inline constexpr uint32_t kGmdIdMedia = 0x380d8c;
// False for a value that cannot be a GMD_ID (0, or all-ones from a device that does not answer).
[[nodiscard]] bool gmd_id_decode(uint32_t value, GmdId* out);

// GEN11_GT_VEBOX_VDBOX_DISABLE (0x9140): bits 7:0 video decode 0 to 7, bits 19:16 video enhance 0 to 3. Before 12.55 a set bit means
// disabled; from 12.55 a set bit means present.
inline constexpr uint32_t kGen11VeboxVdboxFuse = 0x9140;
struct MediaEngineMask {
  uint8_t video;          // bit n: video decode n present
  uint8_t video_enhance;  // bit n: video enhance n present
};
MediaEngineMask media_engines_from_fuse(const IntelMemDevice& device, uint32_t fuse);

}  // namespace hardware::intel_mem
