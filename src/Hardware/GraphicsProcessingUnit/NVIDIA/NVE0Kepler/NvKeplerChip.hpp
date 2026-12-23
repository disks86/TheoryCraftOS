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

// The Kepler chips of docs/Hardware/Nvidia/NVE0Kepler.md: identification from PMC_BOOT_0 (1.1, 1.2), the per-chip facts the rest of
// the unit is parameterised by (table 1.1 and the block-version table, 8.1, 10.1, 11.1, 11.2, 12, 15.4, 16), the crystal strap (1.2),
// the product name from the PCI ID (NVE0Kepler.PciIds.md) and the PGRAPH table packs of each chip (the generated NvKeplerGrTables.hpp).
//
// The chip is identified from PMC_BOOT_0, never from the PCI device ID. GK20A (0x0ea) is a Kepler too but is the Tegra unit's: it is
// "not covered" here (table 1.1) and is refused like a chip outside the table.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerGrTables.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerPciIds.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_kepler {

// The dies of table 1.1.
enum class NvKeplerDie : uint8_t { Gk104, Gk106, Gk107, Gk110, Gk110b, Gk208b, Gk208 };

// The PGRAPH generation of a chip (the "GR" row of the block-version table): it selects the init lists, the golden-context lists and
// the per-chip tweaks of 7.5, 11.5 and 16.
enum class NvKeplerGr : uint8_t { Gk104, Gk110, Gk110b, Gk208 };

// The PFIFO flavour (block-version table): GK104 channels only; GK110 TSGs; GK208 TSGs, 1024 channels and the PBDMA TIMEOUT write.
enum class NvKeplerFifo : uint8_t { Gk104, Gk110, Gk208 };

// The PMU build (8.1): GK104 and GK110 use the "fuc4" programs, GK208 the "fuc5" build.
enum class NvKeplerPmu : uint8_t { Gk104, Gk110, Gk208 };

// How 0x419eb4 is treated at PGRAPH init (7.5 step 16).
enum class NvKeplerSmTweak : uint8_t { SetBit12, PulseBits12To15, None };

inline constexpr uint32_t kNvKeplerVendor = 0x10de;

struct NvKeplerClasses {
  uint32_t threed = 0;           // KEPLER_A 0xa097 / KEPLER_B 0xa197
  uint32_t compute = 0;          // KEPLER_COMPUTE_A 0xa0c0 / KEPLER_COMPUTE_B 0xa1c0
  uint32_t inline_to_memory = 0; // KEPLER_INLINE_TO_MEMORY_A 0xa040 / _B 0xa140
  uint32_t twod = 0x902d;        // FERMI_TWOD_A
  uint32_t copy = 0xa0b5;        // KEPLER_DMA_COPY_A
  uint32_t gpfifo = 0;           // 0xa06f / 0xa16f
  uint32_t channel_group = 0;    // KEPLER_CHANNEL_GROUP_A 0xa06c where the chip has TSGs, else 0
  uint32_t msvld = 0x95b1;       // GK104_MSVLD
  uint32_t mspdec = 0x95b2;      // GK104_MSPDEC
  uint32_t msppp = 0x90b3;       // GF100_MSPPP
  uint32_t msenc = 0x90b7;       // envytools' VENC_GK104 (not driven: 13.2)
  // Display (section 12).
  uint32_t display = 0;          // 0x9170 GK104_DISP / 0x9270 GK110_DISP
  uint32_t display_core = 0;     // 0x917d / 0x927d
  uint32_t display_base = 0;     // 0x917c / 0x927c
  uint32_t display_overlay = 0x917e;
  uint32_t display_overlay_immediate = 0x917b;
  uint32_t display_cursor = 0x917a;
};

// The PGRAPH table packs of one chip (NvKeplerGrTables.hpp). An empty view means the chip has none of that kind (PGRAPH BLCG exists
// for GK104 and GK110 only, 15.5).
struct NvKeplerGrPacks {
  ArrayView<const NvKeplerMmioPack> init;     // 7.5 step 3
  ArrayView<const NvKeplerMmioPack> blcg;     // 7.5 step 5 (only with clock gating)
  ArrayView<const NvKeplerMmioPack> fb_blcg;  // 7.4 step 3.3 (only with clock gating)
  ArrayView<const NvKeplerMmioPack> hub, gpc_0, zcull, gpc_1, tpc, ppc;   // 11.5 step 7.1, in that order
  ArrayView<const NvKeplerMmioPack> icmd;     // 11.5 step 7.6
  ArrayView<const NvKeplerMethodPack> mthd;   // 11.5 step 7.6
};

struct NvKeplerChip {
  uint16_t chipset = 0;                  // PMC_BOOT_0 bits 28:20
  uint8_t revision = 0;                  // PMC_BOOT_0 bits 7:0 (no Kepler workaround depends on it, 1.3)
  NvKeplerDie die = NvKeplerDie::Gk104;
  const char* name = "";                 // "GK104"
  const char* family = "";               // "NVE4"
  const char* firmware_prefix = "";      // "nve4", "nvf1", "nv108": the XX of nouveau/nvXX_* (8.1)
  NvKeplerGr gr = NvKeplerGr::Gk104;
  NvKeplerFifo fifo = NvKeplerFifo::Gk104;
  NvKeplerPmu pmu = NvKeplerPmu::Gk104;
  NvKeplerClasses classes;
  uint32_t channels = 0;                 // 4096, or 1024 on GK208/GK208B (10.1)
  uint32_t channel_mask = 0;             // 0xfff / 0x3ff (16)
  bool tsg = false;                      // GK110 and later: TSG runlist entries (10.4)
  bool mc_gk20a = false;                 // GK208/GK208B: the GK20A MC variant (14.1)
  bool mc_unk260 = false;                // MC_UNK260 toggled around falcon uploads: GK104-GK110B, not GK208 (15.6)
  bool i2c_auto_dpcd = false;            // GK110 and later: 0x00e4f8 bit 16 (5.8)
  bool gk110_fb = false;                 // GK110 and later: the gk110 FB block (FB BLCG list with gk110/blcg/unk_0, 15.5)
  bool pbdma_timeout_write = false;      // GK208: PBDMA +0x12c = 0x000f4240 at init (7.8)
  uint8_t ppc_per_gpc = 1;               // 1 on GK104/GK208, 2 on GK110/GK110B (7.5)
  uint32_t bundle_cb_bytes = 0x3000;     // 11.2
  uint32_t bundle_token_limit = 0;       // 0x600 GK104, 0x7c0 GK110, 0x600 GK110B, 0x200 GK208 (11.2)
  uint32_t bundle_min_gpm_fifo_depth = 0;  // 0x180, GK208 0xc2 (11.2)
  uint32_t fecs_exception_config = 0;    // 0x409c24 with NVIDIA's firmware: 0x000f0001 GK104, 0x000e0000 GK110+ (7.5 step 11)
  uint32_t fecs_exception_config_fuc = 0;  // the same with nouveau's own firmware: 0x000f0001 GK104, 0x000e0001 GK110+
  bool fecs_exception_gk104 = false;     // GK104 also writes 0x409ffc = 0 and 0x409c14 = 0x3e3e (7.5 step 11)
  NvKeplerSmTweak sm_tweak = NvKeplerSmTweak::SetBit12;   // 0x419eb4 (7.5 step 16)
  bool golden_419eb0_bit12 = false;      // GK110/GK110B: set 0x419eb0 bit 12 in the golden context (11.5 step 7.7)
  uint32_t sm_419f78_clear = 0;          // bits cleared in 0x419f78 (11.6 step 7): GK104 0x9, later 0x8
  uint8_t sm_version = 30;               // SASS version: SM 3.0 GK104/GK106/GK107, SM 3.5 the rest (11.1)
  uint32_t spa_version = 0x300;          // SET_SPA_VERSION (11.7 step 1): 0x300 GK104, 0x400 GK110+
  bool cwd_ref_counters = false;         // GK110+: SET_CWD_REF_COUNTER for counters 63..0 (11.7 step 1)
  ArrayView<const uint8_t> priv_workaround;   // GK104-family PRIV workaround values after PGOB (15.4 step 7); empty elsewhere
  NvKeplerGrPacks packs;
};

// Attribute constants of 11.2, identical on every Kepler part.
inline constexpr uint32_t kNvKeplerAttribNrMax = 0x324;
inline constexpr uint32_t kNvKeplerAttribNr = 0x218;
inline constexpr uint32_t kNvKeplerAlphaNrMax = 0x7ff;
inline constexpr uint32_t kNvKeplerAlphaNr = 0x648;

// The chipset number of a PMC_BOOT_0 value (bits 28:20).
constexpr uint16_t nv_kepler_chipset(uint32_t boot0) { return static_cast<uint16_t>((boot0 & 0x1ff00000u) >> 20); }
// The card-type group of the Linux driver (chipset & 0x1f0): 0x0e0, 0x0f0 and 0x100 are the NV_E0 group.
constexpr bool nv_kepler_card_type(uint16_t chipset) {
  const uint16_t group = chipset & 0x1f0;
  return group == 0x0e0 || group == 0x0f0 || group == 0x100;
}

// The facts of a chipset of table 1.1 (GK20A and every other number refused). False leaves `out` unchanged.
[[nodiscard]] bool nv_kepler_describe(uint16_t chipset, NvKeplerChip* out);
// Identification from PMC_BOOT_0 (7.1 step 2): the chipset and revision decoded, then nv_kepler_describe. False for an all-ones read (a
// device that has fallen off the bus) and for a chipset outside the table.
[[nodiscard]] bool nv_kepler_identify(uint32_t boot0, NvKeplerChip* out);

// The crystal of the strap register 0x101000 (1.2), in kHz: 13500, 14318, 27000 or 25000. Empty for an all-ones read.
[[nodiscard]] Optional<uint32_t> nv_kepler_crystal_khz(uint32_t strap);

// The product name of a PCI device (NVE0Kepler.PciIds.md): the subsystem name where one is listed for this subsystem, else the
// device's own name. Null for an ID that is not in the table (the chip is still identified from PMC_BOOT_0).
const char* nv_kepler_product_name(uint16_t device, uint16_t subsystem_vendor, uint16_t subsystem_device);
// The die range an ID lies in, and whether the identified chip agrees with it (GK110 stands for GK110B, GK208 for GK208B). A mismatch
// is only worth a log line: PMC_BOOT_0 decides.
[[nodiscard]] Optional<NvKeplerIdRange> nv_kepler_id_range(uint16_t device);
bool nv_kepler_range_matches(NvKeplerIdRange range, NvKeplerDie die);

// The firmware file names of 8.1, built into `out` (NUL-terminated). `name` is the part after nvXX_ ("fuc409c", "fuc084d"). With
// `chip_prefix` false the chip part is left out ("nouveau/fuc409c"), the second name the PGRAPH loader tries. False when `out` is too
// small.
[[nodiscard]] bool nv_kepler_firmware_name(const NvKeplerChip& chip, const char* name, bool chip_prefix, ArrayView<char> out);

}  // namespace hardware::nv_kepler
