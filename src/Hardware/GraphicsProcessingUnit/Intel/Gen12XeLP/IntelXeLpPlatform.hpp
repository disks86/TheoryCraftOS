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

// Which Xe-LP part a PCI function is (docs/Hardware/Intel/Gen12XeLP.md sections 1, 8, 13.6): the sub-platform and GT size from the device
// ID, the stepping from the PCI revision, and the fixed facts of section 1.3 that the rest of the unit (and the wave 1 units it is built on)
// decide by. There is no chip-ID register on these parts (1.2): the device ID is the only identification.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"

namespace hardware::intel_xelp {

using tables::Gt;
using tables::Stepping;
using tables::Subplatform;

inline constexpr uint16_t kIntelVendor = 0x8086;

// The MOCS table of 9.5 a part programs.
enum class MocsTableKind : uint8_t { TigerLake, Gen12, Dg1 };

// How the i915 driver runs the microcontrollers by default (section 8). The xe driver always submits through the GuC.
enum class GucPolicy : uint8_t {
  None,           // Tiger Lake, Rocket Lake: execlists, no GuC, no HuC
  HucAuthOnly,    // Alder Lake S: the GuC is loaded only to authenticate the HuC; execlists
  GucSubmission,  // DG1, Alder Lake P / N, every Raptor Lake: GuC submission and the HuC
};

struct XeLpIdentity {
  uint16_t device_id = 0;
  uint8_t revision = 0;
  Subplatform subplatform = Subplatform::Count;
  Gt gt = Gt::Gt1;
  bool tgl_uy = false;                 // a Tiger Lake GT2 ("UY") ID
  Stepping stepping = Stepping::A0;
  bool stepping_beyond_table = false;  // the revision is above every listed one: the highest listed stepping was taken (status file)
  uint16_t ip_version = 0;             // x 100: 1200, or 1210 on DG1

  bool valid() const { return subplatform < Subplatform::Count; }
};

// The fixed facts of section 1.3 (and 1.1, 8, 11.2, 13.3, 13.4, 13.6) for one part.
struct XeLpFeatures {
  intel_mem::Platform mem_platform = intel_mem::Platform::Count;   // what the wave 1 unit is given
  uint8_t possible_video = 0;           // bit n: video decode box n can exist (VCS0, VCS2; Rocket Lake VCS0 only)
  uint8_t possible_video_enhance = 0;   // bit n: video enhancement box n can exist (VECS0)
  uint8_t ppgtt_bits = 48;              // 47 on DG1 (Wa_16011227922)
  uint8_t dma_bits = 39;
  bool llc = true;                      // a last-level cache shared with the CPU (DG1: no, snooped)
  bool local_memory = false;            // DG1: LMEM behind BAR 2
  bool discrete = false;
  MocsTableKind mocs = MocsTableKind::Gen12;
  bool l3_full_way_only = false;        // DG1: no validated L3 configuration list (11.2)
  uint32_t urb_kib = 512;               // 768 on DG1
  bool pxp = true;                      // protected content (13.3), integrated parts only
  bool gsc_heci = false;                // the DG1 security controller interface (13.4)
  bool sriov = false;                   // the xe driver's SR-IOV capable list (13.6)
  GucPolicy guc_policy = GucPolicy::None;
  // Geometry limits from Mesa's device table (1.3).
  uint8_t max_dss = 6;                  // 6 (GT2), 2 (GT1), 1 (GT0.5)
  uint8_t eus_per_dss = 16;
  uint8_t l3_banks = 8;                 // 8 (GT2) or 4 (GT1, GT0.5)
  bool alder_lake_s_family = false;     // ADL-S and RPL-S
  bool alder_lake_p_family = false;     // ADL-P, ADL-N, RPL-U, RPL-P
};

// Thread and URB entry limits of 1.3 and 11.2 (the same on every part).
struct XeLpLimits {
  static constexpr uint32_t kVsThreads = 546, kHsThreads = 336, kDsThreads = 546, kGsThreads = 336;
  static constexpr uint32_t kPsThreadsPerDispatchUnit = 64, kCsThreadsPerDss = 112;
  static constexpr uint32_t kUrbMinVs = 64, kUrbMinDs = 34, kUrbMinGs = 16;
  static constexpr uint32_t kUrbMaxVs = 3576, kUrbMaxHs = 1548, kUrbMaxDs = 3576, kUrbMaxGs = 1548;
  static constexpr uint32_t kUrbMaxGsWa18012660806 = 1536;
};

// The identity of a device. False (and `*out` untouched) for a vendor other than Intel or a device ID that is not in the table of 1.1.
[[nodiscard]] bool identify(uint16_t vendor, uint16_t device_id, uint8_t revision, XeLpIdentity* out);
// The stepping a revision decodes to on a sub-platform (1.2). `beyond`, if given, is set when the revision is above every listed one.
Stepping stepping_of(Subplatform subplatform, bool tgl_uy, uint8_t revision, bool* beyond = nullptr);
// The facts of section 1.3 for an identified device. A default value set for an invalid one.
XeLpFeatures features_of(const XeLpIdentity& identity);
// The wave 1 device description (platform, graphics version, revision).
intel_mem::IntelMemDevice mem_device(const XeLpIdentity& identity);

// The GuC/HuC unit's description of the GT (GuCHuC.md 1.2). Raptor Lake S takes Alder Lake S and Raptor Lake U/P take Alder Lake P (section 8:
// i915 treats them as those sub-platforms). Alder Lake N takes Alder Lake S: section 8 gives it the Alder Lake S files (16.5).
intel_uc::UcPlatform uc_platform(const XeLpIdentity& identity);

const char* subplatform_name(Subplatform subplatform);
const char* stepping_name(Stepping stepping);
const char* gt_name(Gt gt);

}  // namespace hardware::intel_xelp
