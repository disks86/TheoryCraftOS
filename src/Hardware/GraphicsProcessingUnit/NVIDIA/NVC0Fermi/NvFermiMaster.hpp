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

// The master-control bring-up of a Fermi GPU (docs/Hardware/Nvidia/NVC0Fermi.md sections 4.2, 5.1, 5.2, 7.2-7.4 and 15.1): PMC engine
// enables and unit resets, the firmware gate 0x000260, PBUS and PRIVRING set-up, PTIMER programmed to count nanoseconds, the fuse
// block, and the PCIe side reached through the configuration mirror at BAR0 0x088000 (extended tags, link speed, MSI re-arm).
//
// Everything takes the BAR0 space and, where the document waits, the time source. Nothing here is synchronized: the device owns the
// order of these calls (bring-up and resume run single-threaded), except nvf_msi_rearm, which the interrupt routine calls.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiStatus.hpp"

namespace hardware::nv_fermi {

// ---- PMC (7.1 step 3, 15.1) ----

// The units with an enable bit in 0x000200 (15.1).
enum class NvFermiUnit : uint8_t { Msppp, Ce0, Ce1, Pfifo, Pgraph, Pmu, Msvld, Mspdec };
// The 0x000200 bit of a unit.
uint32_t nvf_unit_enable_bit(NvFermiUnit unit);
// The PMC interrupt bit of a unit (14.1); the PMU's is bit 24.
uint32_t nvf_unit_interrupt_bit(NvFermiUnit unit);

// All engines out of reset: 0x000200 = 0xffffffff, read back to post the write. NoDevice when the read-back is all-ones while BOOT0 is too.
[[nodiscard]] NvFermiStatus nvf_pmc_enable_all(driver::IRegisterSpace& bar0);
// Reset the units of `enable_mask` (0x000200 bits): clear them, read back, set them, read back (15.1).
void nvf_pmc_reset(driver::IRegisterSpace& bar0, uint32_t enable_mask);
// Hold (false) or release (true) the units of `enable_mask` without the pulse.
void nvf_pmc_enable(driver::IRegisterSpace& bar0, uint32_t enable_mask, bool enabled);
// 0x000260: written 0 before and 1 after every Falcon firmware upload and golden-context generation (15.1; what it gates is unknown).
void nvf_firmware_gate(driver::IRegisterSpace& bar0, bool open);

// ---- PBUS and PRIVRING (7.1 step 4, 7.3) ----

// 0x001100 = 0xffffffff (clear), 0x001140 = 0x0000000e (the three MMIO-fault causes).
void nvf_pbus_init(driver::IRegisterSpace& bar0);
// The PRIVRING set-up of 7.3: the GF100-GF116 form or the GF117/GF119 form.
void nvf_privring_init(const NvFermiChip& chip, driver::IRegisterSpace& bar0);

// ---- PTIMER (7.4, 5.2, 14.10) ----

struct NvFermiTimerSetup {
  uint32_t multiplier_minus_one = 0;   // 0x009220
  uint32_t numerator = 0;              // 0x009200
  uint32_t denominator = 0;            // 0x009210
};
// The arithmetic of 7.4 for a crystal of `crystal_khz`. False for 0 (the loop of step 1 would not end).
[[nodiscard]] bool nvf_ptimer_compute(uint32_t crystal_khz, NvFermiTimerSetup* out);
// Programs 0x009220, 0x009200 and 0x009210 in that order (7.4 step 4).
[[nodiscard]] NvFermiStatus nvf_ptimer_init(driver::IRegisterSpace& bar0, uint32_t crystal_khz);
// The 64-bit time in ns: TIME_1, TIME_0, TIME_1 again until the two high reads agree (5.2). Timeout after 16 disagreeing tries (the
// counter would have to carry 16 times in a row); NoDevice for all-ones in both halves.
[[nodiscard]] NvFermiStatus nvf_ptimer_read(driver::IRegisterSpace& bar0, uint64_t* time_ns);
// Arms the alarm (7.4, 14.10): 0x009420 = low 32 bits of `time_ns`, then 0x009140 = 1.
void nvf_ptimer_arm_alarm(driver::IRegisterSpace& bar0, uint64_t time_ns);
// Disarms it: 0x009140 = 0.
void nvf_ptimer_disarm_alarm(driver::IRegisterSpace& bar0);

// ---- Fuses (5.2, 7.2, 15.4, 15.6) ----

// One fuse word at byte offset `offset` of the fuse block (0x021100 + offset), with the gate sequence of 5.2: save 0x022400 and
// 0x021000, set 0x022400 bit 11 and 0x021000 bit 0, read, restore 0x021000 then 0x022400. BadArgument for an unaligned offset or one past
// the fuse words (the block is 0x021100-0x021fff).
[[nodiscard]] NvFermiStatus nvf_fuse_read(driver::IRegisterSpace& bar0, uint32_t offset, uint32_t* value);

// 0x022500 (7.2), read directly (not through the fuse block).
struct NvFermiEngineFuses {
  uint32_t raw = 0;
  bool display = false;           // 0x001
  bool mspdec_msppp = false;      // 0x002
  bool msvld = false;             // 0x004
  bool msenc = false;             // 0x008 (no MSENC on Fermi: reported, never used)
  bool ce0 = false;               // 0x100
  bool ce1 = false;               // 0x200
};
NvFermiEngineFuses nvf_engine_fuses(driver::IRegisterSpace& bar0);
// The copy engines that remain: the chip's (1.4) minus the fused ones.
uint8_t nvf_usable_copy_engines(const NvFermiChip& chip, const NvFermiEngineFuses& fuses);

// The speedo value of 15.4: fuse 0x1cc, on GF117 0x3a8.
[[nodiscard]] NvFermiStatus nvf_speedo(const NvFermiChip& chip, driver::IRegisterSpace& bar0, uint32_t* speedo);
// Whether the internal temperature sensor is calibrated (15.6: fuse 0x1a8 == 1).
[[nodiscard]] NvFermiStatus nvf_thermal_calibrated(driver::IRegisterSpace& bar0, bool* calibrated);

// ---- PCIe through the configuration mirror (4.2) ----

enum class NvFermiLinkSpeed : uint8_t { Unknown = 0, Gen1 = 1, Gen2 = 2, Gen3 = 3 };   // 2.5, 5, 8 GT/s

// The set-up at init: extended tags on a PCIe board (mirror 0x07c bit 5 set: set 0x080 bit 8; otherwise clear 0x60 in 0x41c), and
// 0x02241c bit 7 when the link already runs at 5 GT/s.
void nvf_pcie_init(driver::IRegisterSpace& bar0, bool pcie);
// Mirror 0x088 bits 17:16.
NvFermiLinkSpeed nvf_pcie_current_speed(driver::IRegisterSpace& bar0);
// Mirror 0x460 & 0x3300 == 0x2200: 5 GT/s, else 2.5 GT/s.
NvFermiLinkSpeed nvf_pcie_max_speed(driver::IRegisterSpace& bar0);
// The PCIe version the card announces (0x02241c bit 0 + 1).
uint8_t nvf_pcie_version(driver::IRegisterSpace& bar0);
// Changes the link speed: 0x02241c bit 7 follows the new speed (set for 5 GT/s, cleared for 2.5 GT/s), then mask(0x460, 0x30, 0x20 or
// 0x10) and 0x460 bit 0. Unsupported for 8 GT/s or for 5 GT/s on a card whose maximum is 2.5 GT/s; BadArgument for Unknown.
[[nodiscard]] NvFermiStatus nvf_pcie_set_speed(driver::IRegisterSpace& bar0, NvFermiLinkSpeed speed);
// The MSI re-arm after every interrupt (4.2): byte 0xff to mirror 0x704 or 0x068 by chip. Safe from the interrupt routine.
void nvf_msi_rearm(const NvFermiChip& chip, driver::IRegisterSpace& bar0);

}  // namespace hardware::nv_fermi
