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

// What an NV50-family chip is (docs/Hardware/Nvidia/NV50Tesla.md sections 1, 4, 5 and 7): the per-chip tables of section 18 item 1
// (classes, engine sets, register variants), the identification sequence of 1.2 with the unit fuses of 7.1 step 4, the BAR and MSI rules
// of section 4 and the PCIe link control of section 4. Everything a later step needs to know about the chip is decided here, once, so that
// no other file of the unit compares chipset numbers.
//
// Chip ranges as the document uses them: "G80-G98" are the chipsets below 0xa0 and "GT200 and later" those from 0xa0 (which puts MCP77/78
// 0xaa and MCP79/7A 0xac with GT200, as the zcull values of 7.4 say); "the GT215 family" is 0xa3, 0xa5, 0xa8 and, where the document
// says so, MCP89 0xaf.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Tables.hpp"

namespace hardware::nv_nv50 {

// The engines of the family (13.1) plus the blocks the driver also brings up. Bit positions in an Nv50EngineSet.
enum class Nv50Engine : uint8_t {
  Pgraph, Pfifo,
  Pmpeg,                  // PMPEG: G80-GT200 except G98, and GT215
  Pvp, Pbsp, Pcrypt,      // VP2 generation (xtensa VP and BSP, PCRYPT): G84, G86, G92, G94, G96, GT200
  Msvld, Mspdec, Msppp,   // VP3/VP4 falcon engines: G98, MCP77/79, GT215-GT218, MCP89
  Sec,                    // falcon security engine: G98, MCP77/79
  Ce0,                    // copy engine (falcon): GT215-GT218, MCP89
  Pmu,                    // PDAEMON (falcon): GT215-GT218, MCP89
  Display,                // PDISPLAY (EVO)
  Count,
};
using Nv50EngineSet = uint32_t;
constexpr Nv50EngineSet nv50_engine_bit(Nv50Engine e) { return Nv50EngineSet{1} << static_cast<uint8_t>(e); }
constexpr bool nv50_has(Nv50EngineSet set, Nv50Engine e) { return (set & nv50_engine_bit(e)) != 0; }
const char* nv50_engine_name(Nv50Engine engine);

enum class Nv50VideoGeneration : uint8_t { MpegOnly, Vp2, Vp3, Vp4 };   // table 13.1
enum class Nv50ClockFamily : uint8_t { Nv50, Mcp77, Gt215 };          // 15.1 (G80-GT200), 15.1 MCP77/79, 15.3 (GT215 family, MCP89)
enum class Nv50Thermal : uint8_t { G80, G84, Gt215 };                 // 15.4: the G80 sensor, the G84 sensor with PBUS-routed alarms, GT215+
enum class Nv50Zcull : uint8_t { Ca8_0800, Ca8_0802, Cc0ThenCa8_2 };  // 7.4 step 8
enum class Nv50MsiRearm : uint8_t { PciConfig, Bar0Mirror };          // section 4: where 0xff goes to config byte 0x68

struct Nv50Chip {
  uint16_t chipset = 0;
  const Nv50ChipRow* row = nullptr;   // the 1.1 row: names, 3D class, GR / FIFO / FB variants
  Nv50VideoGeneration video = Nv50VideoGeneration::MpegOnly;
  bool integrated = false;            // MCP77/78, MCP79/7A, MCP89: VRAM is stolen system RAM
  bool g84_or_later = false;          // every chip but G80
  bool gt200_layout = false;          // chipset >= 0xa0: TP stride 0x800 and 16 TP slots
  bool gt215_family = false;          // 0xa3, 0xa5, 0xa8, 0xaf

  // Classes (1.1).
  uint16_t channel_class = 0;         // 506f (G80) or 826f
  uint16_t compute_class = 0x50c0;    // on every chip
  uint16_t compute_class_gt214 = 0;   // 85c0 on 0xa3, 0xa5, 0xa8, 0xaf; 0 elsewhere
  uint16_t class_2d = 0x502d, class_m2mf = 0x5039, class_null = 0x0030;
  uint16_t mpeg_class = 0, vp_class = 0, bsp_class = 0, crypt_class = 0;          // 3174/8274, 7476, 74b0, 74c1
  uint16_t msvld_class = 0, mspdec_class = 0, msppp_class = 0, sec_class = 0, ce_class = 0;   // 88b1-88b4 / 85b1-85b3, 86b1 / 85b5

  // The engines the chip has before its fuses are read (1.1, 13.1), and the ones a driver leaves off by default (7.1 step 4).
  Nv50EngineSet engines = 0;
  Nv50EngineSet disabled_by_default = 0;   // G92: BSP; MCP89: CE0

  // PGRAPH per-TP registers (5.4, 7.4 step 3, 14.3).
  uint32_t tp_stride = 0;             // 0x1000 or 0x800
  uint8_t tp_shift = 0;               // 12 or 11
  uint8_t tp_slots = 0;               // 8 or 16
  uint32_t tex_trap = 0, mp_trap = 0, prop_trap = 0;   // TP 0's TEXTURE, MP and PROP trap status
  uint32_t mp_block = 0;              // MP 0 of TP 0: 0x408200 or 0x408100 (+ (tp << tp_shift) + (mp << 7))
  bool gr_tlb_idle_wait = false;      // 9.3: PGRAPH must be idle while its TLB is flushed (G84+ except MCP79/7A)
  Nv50Zcull zcull = Nv50Zcull::Ca8_0800;

  // PFB and interrupts.
  uint32_t pfb_trap_enable = 0;       // 7.2 step 1, the value for 0x100c90
  uint32_t fb_fault_mask = 0;         // 5.1: INTR_0 bits whose units are VM clients (the FB trap check runs when any is set)

  // MSI (section 4).
  bool msi_supported = true;          // false on MCP77/78
  Nv50MsiRearm msi_rearm = Nv50MsiRearm::Bar0Mirror;

  // HWSQ (5.2, 15.2).
  uint32_t hwsq_code = 0;             // 0x001400 (G80-G92) or 0x080000 (G94+)
  uint32_t hwsq_max_words = 0;        // 64 or 128
  uint32_t hwsq_trigger = 0;          // value written to 0x130c: 3 or 1
  bool hwsq_entry_high = false;       // write 0x1318 = 0 before an upload (G94+)

  // Other variants.
  uint8_t gpio_lines = 16;            // 16 (G80-G92) or 32 (G94+)
  Nv50ClockFamily clocks = Nv50ClockFamily::Nv50;
  bool reclock_by_default = false;    // 15.1: core/shader changes are allowed by default only on G94-GT200 of the NV50 clock family
  uint32_t clk_divs = 0x4700;         // CLK_DIVS: 0x4800 on G92/G94/G96
  Nv50Thermal thermal = Nv50Thermal::G80;
  bool fan_tachometer = false;        // 0xe720 tachometer: GT215 and later
  bool pcie_control = false;          // the PCIe link controls of section 4: G84 and later
  bool pcie_v2_possible = false;      // G92 and later (and MCP79/7A): version 2.0 when config 0x460 bit 9 is set; G84/G86: 1.x only
  bool falcon_caps_register = false;  // 8.2 step 1: falcon version and secret level from base + 0x12c (GT215 and later)
  bool mpeg_ctxsw_ack = false;        // G80: 0xb860 bit 0 during a context kick (10.8, 16); G84+ use 0x2520

  // The PMC.ENABLE (0x200) bits of an engine (5.1 table); 0 for an engine that has no reset bit there.
  uint32_t enable_bits(Nv50Engine engine) const;
  uint16_t class_of(Nv50Engine engine) const;   // the object class of a FIFO engine, 0 for none
};

// The description of chipset `chipset`; false (and `out` untouched) for a number the family table does not list.
[[nodiscard]] bool nv50_describe_chip(uint16_t chipset, Nv50Chip* out);
// Whether BOOT_0's chipset number belongs to the family: (chipset & 0x1f0) is 0x050, 0x080, 0x090 or 0x0a0 (1.1).
constexpr bool nv50_family_chipset(uint16_t chipset) {
  const uint16_t f = chipset & 0x1f0;
  return f == 0x050 || f == 0x080 || f == 0x090 || f == 0x0a0;
}

// ---- Identification (1.2) ----

inline constexpr uint32_t kBoot0 = 0x000000, kBoot1 = 0x000004, kStrap = 0x101000, kGraphUnits = 0x001540, kUnitFuse2 = 0x00154c;
inline constexpr uint32_t kBoot1BigEndian = 0x01000001;

enum class Nv50IdentifyStatus : uint8_t {
  Ok,
  NoDevice,      // BOOT_0 reads all-ones: the device does not answer
  NotNv50,       // a chipset outside the family
  UnknownChip,   // inside the family ranges, but not a chip of table 1.1
};
const char* nv50_identify_status_name(Nv50IdentifyStatus status);

struct Nv50Identity {
  uint32_t boot0 = 0;
  uint16_t chipset = 0;
  uint8_t revision = 0;
  bool big_endian_registers = false;   // the registers read big-endian after step 2 (only when the CPU is big-endian and the switch works)
  bool endian_switch_works = true;     // BOOT_1 read 0 or 0x01000001 (and the switch, if used, took effect)
  uint32_t crystal_khz = 0;            // 13500, 14318, 25000 or 27000
  uint32_t graph_units = 0;            // 0x1540
  uint32_t unit_fuse2 = 0;             // 0x154c
  uint16_t tp_mask = 0;                // 0x1540 bits 15:0
  uint8_t rop_mask = 0;                // 0x1540 bits 23:16 (one bit per ROP / memory partition)
  uint8_t mp_mask = 0;                 // 0x1540 bits 27:24 (MPs enabled in each TP)
  uint8_t tps = 0, partitions = 0, mps_per_tp = 0;   // popcounts
  Nv50EngineSet engines = 0;           // the chip's engines less the fused-off and default-disabled ones (7.1 step 4)
};

// The crystal frequency from the strap register 0x101000 (1.2 step 4).
uint32_t nv50_crystal_khz(uint32_t strap);
// The engines a driver initialises, from the chip's set, 0x1540 and 0x154c (1.2 steps 5-6, 7.1 step 4).
Nv50EngineSet nv50_present_engines(const Nv50Chip& chip, uint32_t graph_units, uint32_t unit_fuse2);

// Runs 1.2 steps 2-6 on BAR0: the endian check (with the switch when the CPU's order differs), BOOT_0, the strap and the unit fuses.
// `chip` receives the description on Ok. Nothing but the endian switch is written.
[[nodiscard]] Nv50IdentifyStatus nv50_identify(driver::IRegisterSpace& bar0, bool cpu_big_endian, Nv50Identity* out, Nv50Chip* chip);

// The device id's row of NV50Tesla.PciIds.md, or null; and whether the id lies in one of the family's envytools ranges.
const Nv50PciDevice* nv50_pci_device(uint16_t device_id);
const Nv50PciRange* nv50_pci_range(uint16_t device_id);

// ---- Bus resources (section 4) ----

// MSI policy: off on MCP77/78, on big-endian hosts and behind the BR02 bridge ((device & 0x0ff0) is 0x00f0 or 0x02e0).
bool nv50_msi_allowed(const Nv50Chip& chip, uint16_t pci_device_id, bool host_big_endian);
// MSI re-arm after servicing (section 4): Bar0Mirror writes 0xff to byte 0x088068; PciConfig must be done by the caller through the real
// configuration space (this returns false and writes nothing then).
[[nodiscard]] bool nv50_msi_rearm_through_mirror(const Nv50Chip& chip, driver::IRegisterSpace& bar0);

inline constexpr uint32_t kPciMirror = 0x088000;
enum class Nv50PcieSpeed : uint8_t { Unknown, Gen1, Gen2, Gen3 };    // 2.5, 5, 8 GT/s
struct Nv50PcieState {
  Nv50PcieSpeed current = Nv50PcieSpeed::Unknown;   // config 0x88 bits 17:16
  bool gen2_capable = false;                        // config 0x460 (bits 13:12, 9:8) == 0x2200
  uint8_t version = 1;                              // 0x154c bit 0: 1 = 1.x, 2 = 2.0
  uint8_t highest_version = 1;                      // G84/G86 1; G92+ and MCP79 2 when config 0x460 bit 9 is set
};
// Reads the link state; false on a chip without the PCIe controls (G80).
[[nodiscard]] bool nv50_pcie_read(const Nv50Chip& chip, driver::IRegisterSpace& bar0, Nv50PcieState* out);
// PCIe init (section 4): 0x154c bit 7 from the current speed, then extended tags (config 0x7c bit 5 -> config 0x80 bit 8, else clear
// config 0x41c bits 6:5). False on G80.
[[nodiscard]] bool nv50_pcie_init(const Nv50Chip& chip, driver::IRegisterSpace& bar0);
// Sets the link speed (Gen1 or Gen2): config 0x460 bits 5:4, then bit 0 to retrain, and 0x154c bit 7. False on G80, for another speed,
// or for Gen2 on a link that is not 5 GT/s capable.
[[nodiscard]] bool nv50_pcie_set_speed(const Nv50Chip& chip, driver::IRegisterSpace& bar0, Nv50PcieSpeed speed);
// Selects PCIe version 1 or 2 (0x154c bit 0). False on G80 or for a version above the chip's highest.
[[nodiscard]] bool nv50_pcie_set_version(const Nv50Chip& chip, driver::IRegisterSpace& bar0, uint8_t version);

}  // namespace hardware::nv_nv50
