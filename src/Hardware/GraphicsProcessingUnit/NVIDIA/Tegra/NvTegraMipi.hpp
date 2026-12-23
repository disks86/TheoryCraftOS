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

// The MIPI pad calibration block of Tegra114-210 (`nvidia,tegra{114,124,132,210}-mipi`; docs/Hardware/Nvidia/Tegra.md 4.2, 5.7, 6.6, 7.6): the DSI and CSI
// pads share it, so its clients (the DSI controllers, the camera interface) take a reference, and calibrations are serialised.
//
//   NvTegraMipi mipi;
//   if (!mipi.initialize(config)) ...
//   mipi.get();                                     // the first client powers the bias pads up (7.6)
//   int error = mipi.calibrate(kMipiDsiA | kMipiDsiB);   // 7.6 steps 1-7
//   mipi.put();                                     // the last client powers them down
//
// Thread safety: one mutex serialises every call (6.6).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraSoc.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::nv_tegra {

// MIPI_CAL registers (5.7), word offsets.
namespace mipi_reg {
inline constexpr uint32_t MIPI_CAL_CTRL = 0x00;
inline constexpr uint32_t CTRL_NOISE_FILTER_FIELD = 0xFu << 26, CTRL_PRESCALE_FIELD = 0x3u << 24, CTRL_CLKEN_OVR = 1u << 4, CTRL_START = 1u << 0;
constexpr uint32_t CTRL_NOISE_FILTER(uint32_t v) { return (v & 0xF) << 26; }
constexpr uint32_t CTRL_PRESCALE(uint32_t v) { return (v & 0x3) << 24; }
inline constexpr uint32_t MIPI_CAL_STATUS = 0x02;
inline constexpr uint32_t STATUS_DONE = 1u << 16, STATUS_ACTIVE = 1u << 0;
constexpr uint32_t MIPI_CAL_CONFIG_CSI(uint32_t i) { return 0x05 + i; }   // CSIA..CSIF
constexpr uint32_t MIPI_CAL_CONFIG_DSI(uint32_t i) { return 0x0E + i; }   // DSIA..DSID
inline constexpr uint32_t CONFIG_SELECT = 1u << 21;
constexpr uint32_t CONFIG_HSPDOS(uint32_t v) { return (v & 0x1F) << 16; }
constexpr uint32_t CONFIG_HSPUOS(uint32_t v) { return (v & 0x1F) << 8; }
constexpr uint32_t CONFIG_TERMOS(uint32_t v) { return (v & 0x1F) << 0; }
constexpr uint32_t CONFIG_HSCLKPDOSD(uint32_t v) { return (v & 0x1F) << 8; }
constexpr uint32_t CONFIG_HSCLKPUOSD(uint32_t v) { return (v & 0x1F) << 0; }
inline constexpr uint32_t MIPI_CAL_BIAS_PAD_CFG0 = 0x16;
inline constexpr uint32_t BIAS_PAD_PDVCLAMP = 1u << 1, BIAS_PAD_E_VCLAMP_REF = 1u << 0;
inline constexpr uint32_t MIPI_CAL_BIAS_PAD_CFG1 = 0x17;
constexpr uint32_t BIAS_PAD_DRV_DN_REF(uint32_t v) { return (v & 0x7) << 16; }
constexpr uint32_t BIAS_PAD_DRV_UP_REF(uint32_t v) { return (v & 0x7) << 8; }
inline constexpr uint32_t MIPI_CAL_BIAS_PAD_CFG2 = 0x18;
inline constexpr uint32_t BIAS_PAD_VCLAMP_FIELD = 0x7u << 16, BIAS_PAD_VAUXP_FIELD = 0x7u << 4, BIAS_PAD_PDVREG = 1u << 1;
constexpr uint32_t BIAS_PAD_VCLAMP(uint32_t v) { return (v & 0x7) << 16; }
constexpr uint32_t BIAS_PAD_VAUXP(uint32_t v) { return (v & 0x7) << 4; }
// Clock-lane CONFIG registers (Tegra124+; the pairing of names to words follows tegra114-mipi.c, see the status file).
inline constexpr uint32_t MIPI_CAL_CONFIG_DSIA_CLK = 0x19, MIPI_CAL_CONFIG_DSIB_CLK = 0x1A, MIPI_CAL_CONFIG_CSIAB_CLK = 0x1B, MIPI_CAL_CONFIG_CSICD_CLK = 0x1C,
                          MIPI_CAL_CONFIG_CSIE_CLK = 0x1D, MIPI_CAL_CONFIG_DSIC_CLK = 0x1C, MIPI_CAL_CONFIG_DSID_CLK = 0x1D;
}  // namespace mipi_reg

// Pads, as a mask for calibrate().
inline constexpr uint32_t kMipiCsiA = 1u << 0, kMipiCsiB = 1u << 1, kMipiCsiC = 1u << 2, kMipiCsiD = 1u << 3, kMipiCsiE = 1u << 4, kMipiCsiF = 1u << 5,
                          kMipiDsiA = 1u << 6, kMipiDsiB = 1u << 7, kMipiDsiC = 1u << 8, kMipiDsiD = 1u << 9;
inline constexpr uint32_t kMipiMaxPads = 10;

// One pad of a SoC: its data CONFIG word and its clock-lane CONFIG word (0: none).
struct NvTegraMipiPad {
  uint32_t mask;
  uint8_t data;
  uint8_t clock;
};
// The per-SoC values of 7.6.
struct NvTegraMipiChip {
  NvTegraSoc soc;
  bool clock_lanes;
  bool clock_enable_override;
  bool needs_vclamp_ref;
  uint8_t drive_down_ref, drive_up_ref, vclamp, vauxp, hspdos, hspuos, termos, hsclkpdos, hsclkpuos;
  NvTegraMipiPad pads[kMipiMaxPads];
  uint32_t pad_count;
  uint32_t all_pads() const;
};
// Null for a SoC without the block (Tegra20/30, Tegra186+).
const NvTegraMipiChip* mipi_chip(NvTegraSoc soc);

class NvTegraMipi {
 public:
  struct Config {
    const driver::PlatformDevice* device = nullptr;
    const NvTegraSocInfo* soc = nullptr;
    driver::IRegisterSpace* registers = nullptr;
    driver::IResourceControl* resources = nullptr;   // null: the clock is the firmware's
    driver::ITimeSource* time = nullptr;
  };

  [[nodiscard]] bool initialize(const Config& config);

  // A client reference: the first powers the bias pads up, the last powers them down (7.6). -EIO when the clock refused.
  [[nodiscard]] int get();
  void put();
  uint32_t users() const { return users_; }

  // 7.6 calibration of `pads` (a mask of the SoC's pads). -EINVAL: no pad, or a pad the SoC does not have; -EPERM: no client reference held;
  // -ETIMEDOUT: STATUS did not show DONE with ACTIVE clear within 250 ms.
  [[nodiscard]] int calibrate(uint32_t pads);

  const NvTegraMipiChip& chip() const { return *chip_; }
  const char* status() const { return status_.c_str(); }

 private:
  [[nodiscard]] int clock_on();
  void clock_off();
  uint32_t read(uint32_t word);
  void write(uint32_t word, uint32_t value);

  Config config_;
  const NvTegraMipiChip* chip_ = nullptr;
  bool initialized_ = false;
  kernel::Mutex mutex_;
  uint32_t users_ = 0;
  FixedString<64> status_;
};

}  // namespace hardware::nv_tegra
