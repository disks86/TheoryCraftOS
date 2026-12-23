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

// Identification of a Fermi GPU (docs/Hardware/Nvidia/NVC0Fermi.md section 1, and NVC0Fermi.Tables.md section 2): the chip from
// BOOT0 (never from the PCI ID), the byte order from BOOT1, the reference crystal from the straps, the units each chip has (1.4), the
// full unit counts of each die (1.5) and the PCI names. Only the nine chips of table 1.1 are described; any other chipset number, even
// one inside 0xc0-0xdf, is refused rather than guessed.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiTables.hpp"

namespace hardware::nv_fermi {

enum class NvFermiChipId : uint8_t { Gf100, Gf104, Gf106, Gf108, Gf110, Gf114, Gf116, Gf117, Gf119 };
// The PGRAPH implementation of table 1.1 (selects init lists, classes and the small per-chip differences of 7.6 and 11).
enum class NvFermiGr : uint8_t { Gf100, Gf104, Gf108, Gf110, Gf117, Gf119 };
// Implementations of the other units in table 1.4.
enum class NvFermiFbImpl : uint8_t { Gf100, Gf108 };
enum class NvFermiPciImpl : uint8_t { Gf100, Gf106 };
enum class NvFermiGpioImpl : uint8_t { G94, Gf119 };
enum class NvFermiI2cImpl : uint8_t { G94, Gf117, Gf119 };
enum class NvFermiPrivringImpl : uint8_t { Gf100, Gf117 };
enum class NvFermiThermImpl : uint8_t { Gt215, Gf119 };
enum class NvFermiVoltImpl : uint8_t { Gf100, Gf117 };
enum class NvFermiDisplayStyle : uint8_t { Gt215, Gf119 };   // section 12
enum class NvFermiPmuImpl : uint8_t { None, Gf100, Gf119 };
enum class NvFermiVideo : uint8_t { Vp4, Vp5 };

// Table 1.5: the full (unfused) configuration of the die. The running board may have fewer units: the driver reads the real counts
// (sections 7.6 and 9.6). `*_estimated` marks the envytools values given there with "est."; a count of 0 with `none` true is "none".
struct NvFermiDieCounts {
  uint8_t gpcs = 0;
  uint8_t tpcs_per_gpc = 0;
  uint8_t rop_partitions = 0;
  uint8_t memory_controllers = 0;
  uint8_t zculls_per_gpc = 0;
  uint8_t copy_engine_sets = 0;       // envytools' PCOPY register sets (not what the driver instantiates: see copy_engines)
  uint8_t heads = 0;
  uint8_t ppcs_per_gpc = 0;           // 0: no value given ("-")
  uint8_t subpartitions = 0;
  uint8_t pbdmas = 0;
  bool memory_controllers_estimated = false;
  bool zculls_estimated = false;
  bool copy_engine_sets_estimated = false;
  bool heads_estimated = false;
  uint16_t pci_first = 0, pci_last = 0;            // the core PCI ID block
  uint16_t pci_first_2 = 0, pci_last_2 = 0;        // GF108 has a second block (0 elsewhere)
  uint16_t hda_function = 0;                       // the HDA function's PCI ID; 0: none (GF117)
};

// Graphics classes of a GR implementation (1.4).
struct NvFermiClasses {
  uint16_t twod = 0x902d;
  uint16_t m2mf = 0x9039;
  uint16_t three_d[3] = {};    // FERMI_A, B, C as present (0 for an absent one)
  uint16_t compute[2] = {};    // FERMI_COMPUTE_A, B
  uint8_t three_d_count = 0;
  uint8_t compute_count = 0;
};

inline constexpr uint16_t kNvfClassChannel = 0x906f;
inline constexpr uint16_t kNvfClassCopy0 = 0x90b5;        // FERMI_DMA (CE0)
inline constexpr uint16_t kNvfClassCopy1 = 0x90b8;        // FERMI_DECOMPRESS (CE1)
inline constexpr uint16_t kNvfClassMsvld = 0x90b1;
inline constexpr uint16_t kNvfClassMspdec = 0x90b2;
inline constexpr uint16_t kNvfClassMsppp = 0x90b3;

inline constexpr uint8_t kNvfCopyEngine0 = 1u << 0;
inline constexpr uint8_t kNvfCopyEngine1 = 1u << 1;

struct NvFermiChip {
  uint16_t chipset = 0;                  // BOOT0 bits 28:20
  uint8_t revision = 0;                  // BOOT0 bits 7:0
  NvFermiChipId id = NvFermiChipId::Gf100;
  const char* code_name = "";            // "GF100"
  bool nvd0 = false;                     // the NVD0 family (GF117, GF119); NVC0 otherwise
  NvFermiGr gr = NvFermiGr::Gf100;
  NvFermiFbImpl fb = NvFermiFbImpl::Gf100;
  NvFermiPciImpl pci = NvFermiPciImpl::Gf100;
  NvFermiGpioImpl gpio = NvFermiGpioImpl::G94;
  NvFermiI2cImpl i2c = NvFermiI2cImpl::G94;
  NvFermiPrivringImpl privring = NvFermiPrivringImpl::Gf100;
  NvFermiThermImpl therm = NvFermiThermImpl::Gt215;
  NvFermiVoltImpl volt = NvFermiVoltImpl::Gf100;
  NvFermiDisplayStyle display = NvFermiDisplayStyle::Gt215;
  NvFermiPmuImpl pmu = NvFermiPmuImpl::Gf100;
  NvFermiVideo video = NvFermiVideo::Vp4;
  uint8_t copy_engines = kNvfCopyEngine0;  // what nouveau instantiates (1.4), before the engine fuses of 7.2
  NvFermiClasses classes;
  NvFermiDieCounts die;
  uint32_t msi_rearm = 0;                 // PCI mirror offset written with 0xff after every interrupt (4.2): 0x704 or 0x068
  const tables::ChipLists* lists = nullptr;   // the companion lists of this chip (InitLists, GoldenContext, ContextMethods)

  bool has_copy_engine(uint8_t n) const { return n < 2 && (copy_engines & (1u << n)) != 0; }
  bool has_pmu() const { return pmu != NvFermiPmuImpl::None; }
};

// BOOT0 decoded (1.2). `valid` is BOOT0 & 0x1f000000 != 0.
struct NvFermiBoot0 {
  uint16_t chipset = 0;
  uint8_t revision = 0;
  bool valid = false;
};
constexpr NvFermiBoot0 nvf_decode_boot0(uint32_t boot0) {
  NvFermiBoot0 out;
  out.chipset = static_cast<uint16_t>((boot0 & 0x1ff00000u) >> 20);
  out.revision = static_cast<uint8_t>(boot0 & 0xffu);
  out.valid = (boot0 & 0x1f000000u) != 0;
  return out;
}
// The Fermi family ranges of 1.2: 0x0c0-0x0cf and 0x0d0-0x0df.
constexpr bool nvf_chipset_in_family(uint16_t chipset) { return chipset >= 0xc0 && chipset <= 0xdf; }

// The description of one of the nine chips of 1.1; false (and `out` untouched) for any other number.
[[nodiscard]] bool nvf_describe_chip(uint16_t chipset, uint8_t revision, NvFermiChip* out);

// Reads BOOT0 and describes the chip. NoDevice for an all-ones read, NotFermi for an invalid BOOT0 or a chip outside table 1.1.
[[nodiscard]] NvFermiStatus nvf_identify(driver::IRegisterSpace& bar0, NvFermiChip* out);

// BOOT1 (1.2): a big-endian host writes 0x01000001 and reads it back; a little-endian host needs BOOT1 = 0 and writes nothing when it
// already is (otherwise it writes 0). DeviceError when the read-back does not show the requested order.
[[nodiscard]] NvFermiStatus nvf_set_byte_order(driver::IRegisterSpace& bar0, bool big_endian_host);

// The reference crystal (1.3) from the straps register 0x101000, in kHz.
constexpr uint32_t nvf_crystal_khz(uint32_t straps) {
  switch (straps & 0x00400040u) {
    case 0x00000000u: return 13500;
    case 0x00000040u: return 14318;
    case 0x00400000u: return 27000;
    default: return 25000;   // 0x00400040
  }
}

// ---- PCI identity (1, 1.5, Tables 2) ----

inline constexpr uint16_t kNvfPciVendor = 0x10de;
// nouveau binds the display base class 0x03 and, for a switchable laptop's discrete GPU, the sub-classes 0x00 (VGA) and 0x02 (3D).
constexpr bool nvf_pci_class_matches(uint8_t base_class, uint8_t sub_class) { return base_class == 0x03 && (sub_class == 0x00 || sub_class == 0x02); }
// The row of Tables 2 for a device ID, or null.
const tables::PciId* nvf_pci_id(uint16_t device);
// The chip whose core PCI ID block of table 1.5 holds `device` (BOOT0 chipset number), 0 outside every block. Only a hint for naming:
// the chip is identified from BOOT0.
uint8_t nvf_pci_block_chip(uint16_t device);
// A board name: the Tables 2 name, or the code name of the PCI block, or "NVIDIA Fermi".
const char* nvf_pci_name(uint16_t device);

}  // namespace hardware::nv_fermi
