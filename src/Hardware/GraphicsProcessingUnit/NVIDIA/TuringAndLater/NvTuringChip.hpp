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

// Identification of the NVIDIA Turing, Ampere, Ada, Hopper and Blackwell chips (docs/Hardware/Nvidia/TuringAndLater.md sections 1, 3,
// 4.1 to 4.3, 5.5, 5.6, 7.3, 11.1, 12 and 13.1): the BOOT_0 / BOOT_42 decoders, the chip table with the per-chip engines, classes,
// display classes and architectural limits, the SM version rule and the per-SM occupancy limits, NVK's class selection rule and the
// register locations that differ between the families (PRAMIN window, PCI configuration mirror, VRAM size, display fuse, firmware boot
// status).
//
// What this table does not repeat because the wave 1 units already carry it: the channel model, RAMFC/runlist sizes and doorbell token
// form (NvMemFifoChip, MemoryAndFifo), and the GSP-RM boot path, firmware names and protocol version (NvGspChip, GspRm).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_turing {

// The family (nouveau card type) of 1.1: `chipset & 0x1f0`, with Turing split as GspRm splits it (TU11x has its own GSP falcon set-up).
enum class NvTuringFamily : uint8_t { Tu10x, Tu11x, Ga100, Ga10x, Gh100, Ad10x, Gb10x, Gb20x };

// BOOT_0 (BAR0 0x000000) as nouveau reads it (1.2).
struct NvTuringBoot0 {
  uint16_t chipset = 0;   // (BOOT_0 & 0x1ff00000) >> 20
  uint8_t chiprev = 0;    // BOOT_0 & 0xff
  bool pre_nv10 = false;  // bits 28:24 zero
  bool pre_fermi = false; // nova-core's rule: ARCHITECTURE_1 (bit 8) clear and ARCHITECTURE_0 (28:24) below 0xc
};

// BOOT_42 (BAR0 0x000a00) as nova-core reads it (1.2).
struct NvTuringBoot42 {
  uint8_t architecture = 0;    // bits 29:24: 0x16 Turing ... 0x1b GB20x
  uint8_t implementation = 0;  // bits 23:20
  uint8_t major_revision = 0;  // bits 19:16
  uint8_t minor_revision = 0;  // bits 15:12
  uint16_t chipset = 0;        // (ARCHITECTURE << 4) | IMPLEMENTATION
};

[[nodiscard]] NvTuringBoot0 nv_turing_decode_boot0(uint32_t boot0);
[[nodiscard]] NvTuringBoot42 nv_turing_decode_boot42(uint32_t boot42);

// The SM version NVK and NAK assign from the chipset (1.1), as major * 10 + minor (75, 80, 86, 87, 89, 90, 100, 120); 0 below 0x160.
[[nodiscard]] uint8_t nv_turing_sm_version(uint16_t chipset);

// The per-SM occupancy limits of section 3 for an SM version (75 ... 120); null for an SM version the table does not have.
struct NvTuringOccupancy {
  uint8_t sm;
  uint8_t max_warps_per_sm;
  uint8_t max_workgroups_per_sm;
  uint8_t shared_config_count;
  uint8_t shared_kib[10];   // the shared memory configurations the QMD may select (11.6), ascending; the last is the per-workgroup maximum
  uint32_t max_shared_bytes_per_workgroup() const { return uint32_t{shared_kib[shared_config_count - 1]} * 1024u; }
};
[[nodiscard]] const NvTuringOccupancy* nv_turing_occupancy(uint8_t sm);

// The classes of 11.1, 12 and 13.1 for one chip; 0 where the chip has no such class (or no source names it).
struct NvTuringClasses {
  uint16_t channel = 0;           // host channel GPFIFO class (0xc46f ... 0xca6f)
  uint16_t threed = 0;            // 3D class (0xc597 ... 0xce97); GA100 has AMPERE_A for compute use only
  uint16_t compute = 0;           // 0xc5c0 ... 0xcec0
  uint16_t copy = 0;              // 0xc5b5 ... 0xcab5
  uint16_t inline_to_memory = 0;  // 0xa140 (KEPLER_INLINE_TO_MEMORY_B) or 0xcd40 (BLACKWELL_INLINE_TO_MEMORY_A)
  uint16_t usermode = 0;          // 0xc461, 0xc561, 0xc661, 0xc761
  uint16_t twod = 0;              // FERMI_TWOD_A 0x902d on every chip
  uint16_t nvdec = 0;             // 0xc4b0 ... 0xcfb0
  uint16_t nvenc = 0;             // 0xc4b7, 0xc7b7, 0xc9b7, 0xcfb7
  uint16_t nvjpg = 0;             // 0xc9d1, 0xb8d1, 0xcdd1, 0xcfd1
  uint16_t ofa = 0;               // 0xc6fa ... 0xcffa (13.5: class numbers only, no methods are published)
};

struct NvTuringDisplayClasses {
  uint16_t display = 0;           // TU102_DISP 0xc570, GA102_DISP 0xc670, AD102_DISP 0xc770, GB202_DISP 0xca70
  uint16_t core = 0;
  uint16_t window = 0;
  uint16_t window_immediate = 0;
  uint16_t cursor = 0;
  uint16_t caps = 0;              // GV100_DISP_CAPS 0xc373, GB202_DISP_CAPS 0xca73
  bool present() const { return display != 0; }
};

// The engine instance limits of 13.1: the engine slots of NVIDIA's MMU fault engine ID tables for the chip's architecture header, and
// the number of engine objects RM's per-chip table creates (0 where no source states the number for this chip).
struct NvTuringEngineLimits {
  uint8_t nvdec = 0, nvenc = 0, nvjpg = 0, ofa = 0, copy = 0;   // header slots
  uint8_t rm_copy_objects = 0;                                 // RM GPU_CHILD_PRESENT copy engine objects
  uint8_t rm_graphics_objects = 0;                             // RM graphics engine objects (MIG partitions on GA100, GH100, GB100)
};

struct NvTuringChip {
  uint16_t chipset;
  const char* name;                 // "TU102", ...
  NvTuringFamily family;
  uint8_t sm;                       // SM version, major * 10 + minor
  bool graphics;                    // a graphics engine exists (GA100 is compute only)
  bool display;                     // the chip has a display unit (it may still be fused off: nv_turing_display_fused_off)
  bool non_gsp_path;                // nouveau can drive it without GSP-RM (TU10x, TU11x, GA102 to GA107; 1.4)
  bool fsp_boot;                    // GSP-RM boots through the FSP (Hopper, Blackwell; 7.1, 7.4)
  // Engine masks nouveau instantiates (1.3); 0: the chip's population is read from the device information table or GSP-RM.
  uint16_t copy_mask;
  uint8_t nvdec_mask;
  uint8_t nvenc_mask;
  NvTuringClasses classes;
  NvTuringDisplayClasses display_classes;
  NvTuringEngineLimits limits;
  // Graphics engine maxima of 7.3 for the chips nouveau drives without GSP-RM; 0 elsewhere.
  uint8_t max_gpcs, max_tpcs_per_gpc, max_ppcs_per_gpc;

  bool gsp_only() const { return !non_gsp_path; }
  bool turing() const { return family == NvTuringFamily::Tu10x || family == NvTuringFamily::Tu11x; }
  bool ampere_or_later() const { return !turing(); }                 // the GA100 register layout (runlist blocks, PMC 0x600, vector tree)
  bool hopper_or_later() const { return family == NvTuringFamily::Gh100 || blackwell(); }
  bool blackwell() const { return family == NvTuringFamily::Gb10x || family == NvTuringFamily::Gb20x; }
  bool ga102_or_later() const { return family != NvTuringFamily::Tu10x && family != NvTuringFamily::Tu11x && family != NvTuringFamily::Ga100; }
};

[[nodiscard]] ArrayView<const NvTuringChip> nv_turing_chips();
[[nodiscard]] const NvTuringChip* nv_turing_find_chip(uint16_t chipset);
[[nodiscard]] const char* nv_turing_family_name(NvTuringFamily family);

// Per-family facts of sections 4.1 to 4.3, 5.5 and 5.6.
struct NvTuringPlatform {
  uint8_t dma_bits;                 // 47 Turing to Ada, 52 Hopper and later (4.1)
  uint32_t pci_config_mirror;       // BAR0 window of the PCI configuration space: 0x088000 or 0x092000 (4 KiB)
  uint32_t pramin_window_register;  // NV_PBUS_BAR0_WINDOW 0x001700 (Turing to Ada) or NV_XAL_EP_BAR0_WINDOW 0x10fd40
  uint8_t pramin_base_bits;         // width of the BASE field: 24, 22 (Hopper) or 23 (Blackwell)
  bool pramin_has_target;           // bits 25:24 TARGET (0x001700 only)
  uint32_t display_fuse_register;   // NV_FUSE_STATUS_OPT_DISPLAY: 0x021c04 (Turing) or 0x820c04 (GA100 and later)
  bool vram_from_usable_size;       // GA102 and later: NV_USABLE_FB_SIZE_IN_MB 0x1183a4; before: LOCAL_MEMORY_RANGE 0x100ce0
  uint32_t fsp_boot_status;         // NV_THERM_I2CS_SCRATCH: 0x0200bc (GH100, GB10x), 0xad00bc (GB20x); 0 for booter chips
  uint32_t pbdma_stride;            // 0x2000 Turing, 0x800 Ampere and later (4.2, 5.4)
  uint32_t pmc_enable;              // 0x000200 Turing; GA100 and later also 0x000600 (5.1)
  uint8_t zbc_index_bits;           // ZBC table index width at 0x17e338: 4 Turing, 5 GA102 and later (5.5)
};
[[nodiscard]] NvTuringPlatform nv_turing_platform(const NvTuringChip& chip);

// NVK's class selection (10.5): of the classes a channel supports, the numerically highest one whose low byte is the role's.
enum class NvTuringClassRole : uint8_t { Copy, TwoD, ThreeD, MemoryToMemory, Compute, VideoDecode };
[[nodiscard]] uint16_t nv_turing_pick_class(ArrayView<const uint32_t> available, NvTuringClassRole role);

// Turing only (1.2, envytools): the device ID block of a chip. Used to cross-check, never to identify: identification is by BOOT_42.
[[nodiscard]] uint16_t nv_turing_chipset_from_device_id(uint16_t device_id);

// Reading the identification registers (1.2), BOOT_1 first.
enum class NvTuringIdentifyStatus : uint8_t {
  Ok,
  Dead,          // BOOT_0, BOOT_1 or BOOT_42 read all-ones: the GPU does not answer
  PreNv10,       // BOOT_0 bits 28:24 zero
  PreFermi,      // nova-core's pre-Fermi rule
  Mismatch,      // BOOT_0 and BOOT_42 name different chipsets
  NotThisFamily, // a valid chip older than Turing (chipset below 0x160) or of an architecture after GB20x
  UnknownChip,   // a Turing-or-later architecture code with an implementation the table does not list
};
struct NvTuringIdentity {
  uint32_t boot0 = 0, boot1 = 0, boot42 = 0;
  NvTuringBoot0 decoded0;
  NvTuringBoot42 decoded42;
  const NvTuringChip* chip = nullptr;
};
[[nodiscard]] NvTuringIdentifyStatus nv_turing_identify(driver::IRegisterSpace& bar0, NvTuringIdentity* out);
[[nodiscard]] const char* nv_turing_identify_status_name(NvTuringIdentifyStatus status);

// The display unit is fused off (NV_FUSE_STATUS_OPT_DISPLAY bit 0, 5.6). A chip without a display unit answers true without a read.
[[nodiscard]] bool nv_turing_display_fused_off(const NvTuringChip& chip, driver::IRegisterSpace& bar0);

}  // namespace hardware::nv_turing
