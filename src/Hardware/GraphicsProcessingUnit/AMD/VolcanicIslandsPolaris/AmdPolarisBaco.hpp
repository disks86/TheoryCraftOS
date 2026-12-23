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
// Whole-device reset of a GFX8 chip (docs/Hardware/AMD/VolcanicIslandsPolaris.md 15.6 and the Baco companion): the choice between BACO,
// the PCI configuration reset and nothing (APUs), the BACO tables of tonga_baco.c (Topaz, Tonga), fiji_baco.c (Fiji) and polaris_baco.c
// (Polaris, VegaM) run by one interpreter with the entry, the 20 ms regulator wait, the exit and the scratch clean, and the PCI
// configuration reset with the hung-engine scratch flag. Re-posting the BIOS and bringing the blocks up again is the caller's.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisBacoTables.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_polaris {

// Registers the Baco companion resolves (dword indices).
inline constexpr uint32_t kBacoCntl = 0x14E5;
inline constexpr uint32_t kBacoCntlMode = 1u << 6;           // BACO_MODE: 1 = in BACO
inline constexpr uint32_t kBiosScratch0 = 0x5C9;             // BIOS_SCRATCH_0; _3 is + 3
inline constexpr uint32_t kBifPxCapable = 1u << 1;           // CC_BIF_BX_FUSESTRAP0.STRAP_BIF_PX_CAPABLE
inline constexpr uint32_t kPowerPlayCapBaco = 0x20000;       // ATOM_TONGA_PP_PLATFORM_CAP_BACO / ATOM_PP_PLATFORM_CAP_BACO
inline constexpr uint32_t kAsicGuiEngineHung = 0x20000000;   // ATOM_S3_ASIC_GUI_ENGINE_HUNG in BIOS_SCRATCH_3
inline constexpr uint32_t kBacoWaitPolls = 5000, kBacoWaitIntervalUs = 1000;
inline constexpr uint32_t kBacoRegulatorDelayUs = 20000;     // at least 20 ms between entry and exit
inline constexpr uint16_t kPciCommand = 0x04, kPciConfigReset = 0x7C;
inline constexpr uint32_t kPciCommandBusMaster = 1u << 2;
inline constexpr uint32_t kPciConfigResetValue = 0x39D5E86B;
inline constexpr uint32_t kPciConfigResetDelayUs = 100;

enum class ResetMethod : uint8_t { None, Baco, PciConfig };
enum class ResetMethodOverride : uint8_t { Auto, Baco, Legacy };   // the reset_method parameter; any other value is Auto
// APUs: None. Otherwise a forced method, else BACO on Topaz, Tonga, Fiji and Polaris when supported, else the configuration reset
// (always on VegaM).
ResetMethod reset_method(Chip chip, bool baco_supported, ResetMethodOverride forced = ResetMethodOverride::Auto);
// The PowerPlay platform caps (AtomBios unit) have the BACO bit and the fuse strap reports PX capability.
bool baco_supported(AmdPolarisAccess& access, uint32_t powerplay_platform_caps);
bool in_baco(AmdPolarisAccess& access);

// The tables of one chip, in order. The results of the GPIO, frame-buffer, bus-clock, PLL and CLKREQ tables are ignored.
struct BacoSequence {
  ArrayView<const BacoOp> prepare[5];
  uint32_t prepare_count = 0;
  ArrayView<const BacoOp> enter, exit, clean;
};
// False for a chip without BACO tables (Carrizo, Stoney).
[[nodiscard]] bool baco_sequence(Chip chip, BacoSequence* out);
// One table: writes and modifications in order; a wait polls every 1 ms, at most 5000 times. False when a wait ran out (the table
// stops there).
[[nodiscard]] bool run_baco_table(AmdPolarisAccess& access, ArrayView<const BacoOp> table);

enum class BacoStatus : uint8_t { Done, NoTables, EntryFailed, ExitFailed, CleanFailed };
const char* baco_status_name(BacoStatus status);
// 15.6 steps 1 to 5: entry (nothing when BACO_MODE already reads 1), 20 ms, exit (nothing when it already reads 0), scratch clean.
[[nodiscard]] BacoStatus baco_reset(AmdPolarisAccess& access);
// The two halves, each with the "already in that state" check.
[[nodiscard]] BacoStatus baco_enter(AmdPolarisAccess& access);
[[nodiscard]] BacoStatus baco_exit(AmdPolarisAccess& access);

// The device's PCI configuration space (the caller adapts its bus).
class IPolarisPciConfig {
 public:
  virtual uint32_t read32(uint16_t offset) = 0;
  virtual void write32(uint16_t offset, uint32_t value) = 0;

 protected:
  IPolarisPciConfig() = default;
  ~IPolarisPciConfig() = default;   // not deleted through the interface (the kernel has no operator delete)
};
// 15.6 configuration reset, steps 1 to 4. False when CONFIG_MEMSIZE still reads all ones after usec_timeout (bus mastering stays off;
// the scratch flag is cleared all the same).
[[nodiscard]] bool pci_config_reset(AmdPolarisAccess& access, IPolarisPciConfig& config);

}  // namespace hardware::amd_polaris
