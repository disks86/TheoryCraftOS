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

// The first steps of a Kepler bring-up (docs/Hardware/Nvidia/NVE0Kepler.md 7.1 and 7.3): the register-interface endianness, the
// identification, the crystal, the PRIV ring timing, the PCIe speed capability and target, the PCI extended-tag set-up, the MC (PMC
// engine enables and the two interrupt leaves), unit resets (15.6), the fuse window and the speedo (15.2), and the PRIV ring interrupt
// (14.2). Every function works on an IRegisterSpace over BAR0; the owner serializes calls.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerStatus.hpp"

namespace hardware::nv_kepler {

// 7.1 steps 1-3: BOOT_1 (switch to little-endian when it is not 0, and check that it then reads 0), BOOT_0 (identify), the crystal.
// DeviceLost for an all-ones BOOT_0/BOOT_1/strap or a BOOT_1 that does not read 0 after the switch; UnknownChip for a chipset outside
// table 1.1.
struct NvKeplerIdentity {
  NvKeplerChip chip;
  uint32_t boot0 = 0;
  uint32_t crystal_khz = 0;
  bool swapped_endian = false;   // BOOT_1 was not 0 and was written
};
[[nodiscard]] NvKeplerStatus nvk_identify(driver::IRegisterSpace& bar0, NvKeplerIdentity* out);

// 7.3 step 1: the seven read-modify-writes of bits 17:0 in their documented order.
void nvk_privring_init(driver::IRegisterSpace& bar0);

// PCIe link speeds as the document's registers encode them.
enum class NvKeplerPcieSpeed : uint8_t { Unknown, Gen1, Gen2, Gen3 };   // 2.5, 5.0, 8.0 GT/s
NvKeplerPcieSpeed nvk_pcie_cap_speed(uint32_t speed_capability);       // 0x08c1c0 bits 17:16 (1, 2, 3)
NvKeplerPcieSpeed nvk_pcie_max_speed(uint32_t speed_capability);       // 0x08c1c0 bits 21:20 (0 = 8.0, 1 = 5.0, 2 = 2.5)
NvKeplerPcieSpeed nvk_pcie_target_speed(uint32_t link_control_2);      // PCI config 0xa8 bits 1:0 (1, 2, 3)

// 7.3 step 2 (gk104 PCIe init). With 0x02241c bit 0 clear (PCIe 1.x) nothing is touched. Otherwise the advertised cap speed is raised to
// the maximum supported speed (0x08c1c0 bits 17:16, with 0x02241c bit 7 cleared for 2.5 GT/s and set for faster) and the link-control
// target speed (config 0xa8 bits 1:0) likewise. A speed is only raised, never lowered. The decision when 0x08c1c0 bit 2 (speed controls
// present) is clear: leave both alone (status file, open gaps). BadState for an encoding outside the document's tables (nothing written).
struct NvKeplerPcieInit {
  bool version2 = false;
  bool speed_controls = false;
  NvKeplerPcieSpeed cap_before = NvKeplerPcieSpeed::Unknown, cap_after = NvKeplerPcieSpeed::Unknown;
  NvKeplerPcieSpeed max = NvKeplerPcieSpeed::Unknown;
  NvKeplerPcieSpeed target_before = NvKeplerPcieSpeed::Unknown, target_after = NvKeplerPcieSpeed::Unknown;
};
[[nodiscard]] NvKeplerStatus nvk_pcie_init(driver::IRegisterSpace& bar0, NvKeplerPcieInit* out);

// 15.1a: changes the link speed through 0x08c040. The wanted speed is limited to the advertised cap (0x08c1c0 bits 17:16) and the
// link-control target (config 0xa8 bits 1:0), as the Linux gk104 driver does; nothing is written when the link (config 0x88 bits
// 19:16) already runs at that speed. The change itself follows NVIDIA's sequence for the same register: wait (500 ms) for LTSSM idle
// and the directive back at normal, write the target speed and a target width equal to the current width until it reads back,
// LTSSM_DIRECTIVE = change speed, wait (500 ms) for idle and normal again, read the link status; up to 10 attempts, after which the
// current speed is written back as the target and Timeout returned. The GP106-only steps (ASPM off through XVE 0x150, XP_DL_MGR
// safe timing) are not done: the document marks them unconfirmed on Kepler (section 19). Unsupported when 0x08c1c0 bit 2 (speed
// controls) is clear, BadArgument for Unknown, BadState for an encoding outside the document's tables, DeviceLost for all ones.
inline constexpr uint32_t kNvKeplerPcieLinkStatus = 0x088088;        // PCI config 0x88: bits 19:16 speed, bits 25:20 width
inline constexpr uint32_t kNvKeplerPcieLtssmWaitUs = 500'000;
inline constexpr uint32_t kNvKeplerPcieSpeedAttempts = 10;
struct NvKeplerPcieSpeedChange {
  NvKeplerPcieSpeed limited = NvKeplerPcieSpeed::Unknown;   // the speed asked of the link after the cap and target limits
  NvKeplerPcieSpeed before = NvKeplerPcieSpeed::Unknown, after = NvKeplerPcieSpeed::Unknown;
  uint32_t attempts = 0;
};
[[nodiscard]] NvKeplerStatus nvk_pcie_set_speed(driver::IRegisterSpace& bar0, driver::ITimeSource& time, NvKeplerPcieSpeed wanted,
                                                NvKeplerPcieSpeedChange* out);

// 7.3 step 3 (g84 PCI init through the configuration mirror): extended tags enabled when the device capability says so, else config
// 0x41c bits 6:5 cleared. Returns whether extended tags were enabled.
bool nvk_pci_init(driver::IRegisterSpace& bar0);

// 7.3 step 4: PMC_ENABLE = 0xffffffff (read back), both per-source enables cleared, then the handled sources of each leaf allowed and
// both leaves armed. PMC_ENABLE may read all-ones back after that write, so the device-lost check is a BOOT_0 read afterwards
// (DeviceLost when it is all-ones; nothing is armed then).
[[nodiscard]] NvKeplerStatus nvk_mc_init(driver::IRegisterSpace& bar0, uint32_t stall_sources, uint32_t nonstall_sources);
// 14.1: the handler's entry (both leaves disarmed, 0x000140 read back) and exit (both re-armed).
void nvk_mc_disarm(driver::IRegisterSpace& bar0);
void nvk_mc_rearm(driver::IRegisterSpace& bar0);
// 15.6: reset the units of `bits` in PMC_ENABLE: clear, read back, set, read back. BadArgument for no bits.
[[nodiscard]] NvKeplerStatus nvk_mc_reset(driver::IRegisterSpace& bar0, uint32_t bits);
// 15.6: enable or disable units (set or clear their bits, read back).
void nvk_mc_enable(driver::IRegisterSpace& bar0, uint32_t bits, bool enable);
// 14.1: the MSI re-arm at the end of an interrupt: 0xff written to PCI config byte 0x68 through the mirror, as a single byte write
// (the document says "byte 0x68"; a 32-bit read-modify-write would also rewrite bytes 0x69-0x6b, whose behaviour it does not give).
void nvk_msi_rearm(driver::IRegisterSpace& bar0);

// 15.2: one fuse word, read with 0x022400 bit 11 and 0x021000 bit 0 set, both restored afterwards. BadArgument for an offset that is not
// a dword inside the fuse window (offsets below 0x1000).
[[nodiscard]] Optional<uint32_t> nvk_fuse_read(driver::IRegisterSpace& bar0, uint32_t offset);
// 15.2: the speedo: 0x122634 = 0, fuse 0x3a8, 0x122634 = 0x41.
[[nodiscard]] Optional<uint32_t> nvk_speedo(driver::IRegisterSpace& bar0);

// 14.2: the PRIV ring interrupt. The status words, the error records of every station with a set bit (bounded by the station counts of
// 0x120070/74/78 and by kNvKeplerMaxPrivFaults), then the acknowledge (0x12004c = 2) and the wait for bits 5:0 to clear (2 s).
inline constexpr uint32_t kNvKeplerMaxPrivFaults = 32;
enum class NvKeplerPrivStation : uint8_t { Hub, Rop, Gpc };
struct NvKeplerPrivFault {
  NvKeplerPrivStation station = NvKeplerPrivStation::Hub;
  uint8_t index = 0;
  uint32_t address = 0, data = 0, status = 0;
};
struct NvKeplerPrivRingIntr {
  uint32_t status0 = 0, status1 = 0;
  NvKeplerPrivFault faults[kNvKeplerMaxPrivFaults];
  uint32_t count = 0;
  bool truncated = false;   // more stations reported errors than fit
};
[[nodiscard]] NvKeplerStatus nvk_privring_intr(driver::IRegisterSpace& bar0, driver::ITimeSource& time, NvKeplerPrivRingIntr* out);

// 14.2 PBUS ("as on Fermi": NVC0Fermi.md 14.9). Init: 0x001100 = 0xffffffff (clear), 0x001140 = 0x0000000e (the three MMIO fault
// bits). Interrupt: pending = 0x001100 & 0x001140; for bits 1-3 the fault record 0x009084 (bits 23:2 address, bit 1 write) and
// 0x009088 (data) is read, 0x009084 cleared and the bits written to 0x001100; any other pending bit is disabled in 0x001140.
// DeviceLost for an all-ones status.
inline constexpr uint32_t kPbusFaultNoResponse = 0x2, kPbusFaultPrivRing = 0x4, kPbusFaultTimeout = 0x8;
void nvk_pbus_init(driver::IRegisterSpace& bar0);
struct NvKeplerPbusIntr {
  uint32_t pending = 0;
  uint32_t faults = 0;       // the bits of 1-3 that were set
  uint32_t address = 0;      // 0x009084 bits 23:2
  bool write = false;        // 0x009084 bit 1
  uint32_t data = 0;         // 0x009088
  uint32_t disabled = 0;     // other bits, now disabled in 0x001140
};
[[nodiscard]] NvKeplerStatus nvk_pbus_intr(driver::IRegisterSpace& bar0, NvKeplerPbusIntr* out);

}  // namespace hardware::nv_kepler
