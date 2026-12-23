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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraMipi.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

namespace hardware::nv_tegra {

namespace {

namespace E = uapi_err;
using namespace mipi_reg;
using driver::ResourceStatus;

// 7.6: the per-SoC table and the pads of each SoC.
constexpr NvTegraMipiChip kChips[] = {
    {NvTegraSoc::Tegra114, false, true, true, 2, 0, 0, 0, 0, 4, 5, 0, 4,
     {{kMipiCsiA, 0x05, 0}, {kMipiCsiB, 0x06, 0}, {kMipiCsiC, 0x07, 0}, {kMipiCsiD, 0x08, 0}, {kMipiCsiE, 0x09, 0},
      {kMipiDsiA, 0x0E, 0}, {kMipiDsiB, 0x0F, 0}, {kMipiDsiC, 0x10, 0}, {kMipiDsiD, 0x11, 0}},
     9},
    {NvTegraSoc::Tegra124, true, true, true, 2, 0, 0, 0, 0, 0, 0, 1, 2,
     {{kMipiCsiA, 0x05, MIPI_CAL_CONFIG_CSIAB_CLK}, {kMipiCsiB, 0x06, MIPI_CAL_CONFIG_CSIAB_CLK}, {kMipiCsiC, 0x07, MIPI_CAL_CONFIG_CSICD_CLK},
      {kMipiCsiD, 0x08, MIPI_CAL_CONFIG_CSICD_CLK}, {kMipiCsiE, 0x09, MIPI_CAL_CONFIG_CSIE_CLK}, {kMipiDsiA, 0x0E, MIPI_CAL_CONFIG_DSIA_CLK},
      {kMipiDsiB, 0x0F, MIPI_CAL_CONFIG_DSIB_CLK}},
     7},
    {NvTegraSoc::Tegra132, true, false, false, 0, 3, 0, 0, 0, 0, 0, 3, 2,
     {{kMipiCsiA, 0x05, MIPI_CAL_CONFIG_CSIAB_CLK}, {kMipiCsiB, 0x06, MIPI_CAL_CONFIG_CSIAB_CLK}, {kMipiCsiC, 0x07, MIPI_CAL_CONFIG_CSICD_CLK},
      {kMipiCsiD, 0x08, MIPI_CAL_CONFIG_CSICD_CLK}, {kMipiCsiE, 0x09, MIPI_CAL_CONFIG_CSIE_CLK}, {kMipiDsiA, 0x0E, MIPI_CAL_CONFIG_DSIA_CLK},
      {kMipiDsiB, 0x0F, MIPI_CAL_CONFIG_DSIB_CLK}},
     7},
    {NvTegraSoc::Tegra210, true, true, false, 0, 3, 1, 1, 0, 2, 0, 0, 2,
     {{kMipiCsiA, 0x05, 0}, {kMipiCsiB, 0x06, 0}, {kMipiCsiC, 0x07, 0}, {kMipiCsiD, 0x08, 0}, {kMipiCsiE, 0x09, 0}, {kMipiCsiF, 0x0A, 0},
      {kMipiDsiA, 0x0E, MIPI_CAL_CONFIG_DSIA_CLK}, {kMipiDsiB, 0x0F, MIPI_CAL_CONFIG_DSIB_CLK}, {kMipiDsiC, 0x10, MIPI_CAL_CONFIG_DSIC_CLK},
      {kMipiDsiD, 0x11, MIPI_CAL_CONFIG_DSID_CLK}},
     10},
};

}  // namespace

uint32_t NvTegraMipiChip::all_pads() const {
  uint32_t mask = 0;
  for (uint32_t i = 0; i < pad_count && i < kMipiMaxPads; ++i) mask |= pads[i].mask;
  return mask;
}

const NvTegraMipiChip* mipi_chip(NvTegraSoc soc) {
  for (const NvTegraMipiChip& chip : kChips) {
    if (chip.soc == soc) return &chip;
  }
  return nullptr;
}

bool NvTegraMipi::initialize(const Config& config) {
  if (initialized_ || !config.device || !config.soc || !config.registers || !config.time) [[unlikely]] return false;
  const NvTegraMipiChip* chip = mipi_chip(config.soc->soc);
  if (!chip || config.registers->length() < uint64_t{MIPI_CAL_CONFIG_DSID_CLK + 1} * 4) [[unlikely]] return false;
  config_ = config;
  chip_ = chip;
  initialized_ = true;
  (void)status_.assign("idle");
  return true;
}

uint32_t NvTegraMipi::read(uint32_t word) { return config_.registers->read32(uint64_t{word} * 4); }

void NvTegraMipi::write(uint32_t word, uint32_t value) { config_.registers->write32(uint64_t{word} * 4, value); }

// The block's only clock (4.2: "module", unnamed in the binding) around each register sequence.
int NvTegraMipi::clock_on() {
  if (!config_.resources) return 0;
  const ResourceStatus s = config_.resources->clock_enable(*config_.device, "");
  if (s == ResourceStatus::Ok || s == ResourceStatus::Unsupported) return 0;
  status_.clear();
  (void)status_.append("mipi: clock: ");
  (void)status_.append(driver::resource_status_name(s));
  return s == ResourceStatus::Timeout ? E::kEtimedout : E::kEio;
}

void NvTegraMipi::clock_off() {
  if (config_.resources) (void)config_.resources->clock_disable(*config_.device, "");
}

int NvTegraMipi::get() {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_) [[unlikely]] return E::kEnodev;
  if (users_ > 0) {
    ++users_;
    return 0;
  }
  const int error = clock_on();
  if (error != 0) [[unlikely]] return error;
  // Power-up: PDVCLAMP cleared (E_VCLAMP_REF set where the SoC needs it), then PDVREG cleared.
  uint32_t value = read(MIPI_CAL_BIAS_PAD_CFG0) & ~BIAS_PAD_PDVCLAMP;
  if (chip_->needs_vclamp_ref) value |= BIAS_PAD_E_VCLAMP_REF;
  write(MIPI_CAL_BIAS_PAD_CFG0, value);
  write(MIPI_CAL_BIAS_PAD_CFG2, read(MIPI_CAL_BIAS_PAD_CFG2) & ~BIAS_PAD_PDVREG);
  clock_off();
  users_ = 1;
  (void)status_.assign("powered");
  return 0;
}

void NvTegraMipi::put() {
  kernel::ScopedMutex guard(mutex_);
  if (users_ == 0) [[unlikely]] return;
  if (--users_ > 0) return;
  // Power-down: PDVREG set, then E_VCLAMP_REF cleared and PDVCLAMP set. (A clock that refuses here leaves the pads powered: nothing else can be done.)
  if (clock_on() != 0) [[unlikely]] return;
  write(MIPI_CAL_BIAS_PAD_CFG2, read(MIPI_CAL_BIAS_PAD_CFG2) | BIAS_PAD_PDVREG);
  write(MIPI_CAL_BIAS_PAD_CFG0, (read(MIPI_CAL_BIAS_PAD_CFG0) & ~BIAS_PAD_E_VCLAMP_REF) | BIAS_PAD_PDVCLAMP);
  clock_off();
  (void)status_.assign("idle");
}

int NvTegraMipi::calibrate(uint32_t pads) {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_) [[unlikely]] return E::kEnodev;
  if (pads == 0 || (pads & ~chip_->all_pads()) != 0) [[unlikely]] return E::kEinval;
  if (users_ == 0) [[unlikely]] return E::kEperm;
  int error = clock_on();
  if (error != 0) [[unlikely]] return error;
  const NvTegraMipiChip& c = *chip_;
  // 1, 2: bias references.
  write(MIPI_CAL_BIAS_PAD_CFG1, BIAS_PAD_DRV_DN_REF(c.drive_down_ref) | BIAS_PAD_DRV_UP_REF(c.drive_up_ref));
  write(MIPI_CAL_BIAS_PAD_CFG2,
        (read(MIPI_CAL_BIAS_PAD_CFG2) & ~(BIAS_PAD_VCLAMP_FIELD | BIAS_PAD_VAUXP_FIELD)) | BIAS_PAD_VCLAMP(c.vclamp) | BIAS_PAD_VAUXP(c.vauxp));
  // 3: every pad of the SoC, the requested ones selected. A clock-lane word shared by two pads (CSIA/CSIB, CSIC/CSID) is selected when either is
  // requested and written once, so the second pad does not clear what the first set.
  uint32_t clock_words_done = 0;   // bit n: word n written
  for (uint32_t i = 0; i < c.pad_count && i < kMipiMaxPads; ++i) {
    const NvTegraMipiPad& pad = c.pads[i];
    const bool selected = (pads & pad.mask) != 0;
    write(pad.data, selected ? CONFIG_SELECT | CONFIG_HSPDOS(c.hspdos) | CONFIG_HSPUOS(c.hspuos) | CONFIG_TERMOS(c.termos) : 0);
    if (!c.clock_lanes || pad.clock == 0 || (clock_words_done & (1u << pad.clock))) continue;
    uint32_t sharing = 0;
    for (uint32_t j = 0; j < c.pad_count && j < kMipiMaxPads; ++j) {
      if (c.pads[j].clock == pad.clock) sharing |= c.pads[j].mask;
    }
    const bool clock_selected = (pads & sharing) != 0;
    write(pad.clock, clock_selected ? CONFIG_SELECT | CONFIG_HSCLKPDOSD(c.hsclkpdos) | CONFIG_HSCLKPUOSD(c.hsclkpuos) : 0);
    clock_words_done |= 1u << pad.clock;
  }
  // 4: noise filter, prescaler, clock-enable override.
  uint32_t ctrl = read(MIPI_CAL_CTRL) & ~(CTRL_NOISE_FILTER_FIELD | CTRL_PRESCALE_FIELD | CTRL_CLKEN_OVR);
  ctrl |= CTRL_NOISE_FILTER(0xA) | CTRL_PRESCALE(0x2) | (c.clock_enable_override ? CTRL_CLKEN_OVR : 0);
  write(MIPI_CAL_CTRL, ctrl);
  // 5: STATUS cleared by writing back what it reads.
  write(MIPI_CAL_STATUS, read(MIPI_CAL_STATUS));
  // 6: start.
  write(MIPI_CAL_CTRL, read(MIPI_CAL_CTRL) | CTRL_START);
  // 7: 75-80 us, then STATUS every 50 us for 250 ms.
  config_.time->delay_us(75);
  const bool done = driver::IRegisterSpace::poll(*config_.time, 250'000, 50, [&] {
    const uint32_t s = read(MIPI_CAL_STATUS);
    return (s & STATUS_ACTIVE) == 0 && (s & STATUS_DONE) != 0;
  });
  clock_off();
  if (!done) [[unlikely]] {
    (void)status_.assign("mipi: calibration timed out");
    return E::kEtimedout;
  }
  (void)status_.assign("powered");
  return error;
}

}  // namespace hardware::nv_tegra
