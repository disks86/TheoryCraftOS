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


#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyCdclk.hpp"

namespace hardware::intel_display_legacy {

namespace {

void note(DisplayStatus& first, DisplayStatus status) {
  if (first == DisplayStatus::Ok && status != DisplayStatus::Ok) [[unlikely]] first = status;
}

// Section 7.6: the platforms for which the document gives a raw clock.
[[nodiscard]] bool has_raw_clock(Platform p) { return is_pch_split(p) || is_vlv_or_chv(p) || is_g4x(p) || p == Platform::Pineview; }

[[nodiscard]] uint8_t pps_instances(Platform p) { return is_vlv_or_chv(p) ? 2 : 1; }

}  // namespace

bool gt_reset_clobbers_display(Platform platform) {
  return display_generation(platform) <= 4 && !is_g4x(platform);
}

uint8_t backlight_save_list(Platform p, PanelRegisters::Backlight (&out)[PanelRegisters::kMaxBacklight]) {
  // The order of the enable sequence of section 12.17: the frequency (period) register before the control register with the enables.
  uint8_t n = 0;
  const auto add = [&out, &n](const reg::Reg& r, uint8_t index, uint32_t enable_bits) {
    out[n] = PanelRegisters::Backlight{&r, index, enable_bits, 0};
    ++n;
  };
  if (is_vlv_or_chv(p)) {
    for (uint8_t pipe = 0; pipe < 2; ++pipe) {
      add(reg::kVlvBlcPwmCtl, pipe, 0);
      add(reg::kVlvBlcPwmCtl2, pipe, reg::kBlmPwmEnable);
    }
  } else if (is_ddi(p)) {
    add(reg::kBlcPwmPchCtl2, 0, 0);
    add(reg::kBlcPwmPchCtl1, 0, reg::kBlmPchPwmEnable);
  } else if (is_pch_split(p)) {
    add(reg::kBlcPwmPchCtl2, 0, 0);
    add(reg::kBlcPwmPchCtl1, 0, reg::kBlmPchPwmEnable);
    add(reg::kBlcPwmCpuCtl2, 0, reg::kBlmPwmEnable);
    add(reg::kBlcPwmCpuCtl, 0, 0);
  } else if (is_gen4(p)) {
    add(reg::kBlcPwmCtl, 0, 0);
    add(reg::kBlcPwmCtl2, 0, reg::kBlmPwmEnable);
  } else {
    add(reg::kBlcPwmCtl, 0, 0);   // Gen2, Gen3, Pineview: no enable bit
  }
  return n;
}

IntelDisplayLegacyEngine::IntelDisplayLegacyEngine(const DisplayIo& io, const EngineConfig& config) : io_(io), config_(config) {}

// --- Section 7.1 steps 3 to 8

DisplayStatus IntelDisplayLegacyEngine::power_up(bool at_load, uint32_t rawclk_khz) {
  const Platform p = io_.platform();
  if (is_ddi(p)) {
    // A BIOS request becomes the driver's (it may come back after S3 too), then the driver's own request.
    DisplayStatus status = hsw_power_well_takeover(io_, config_.power_hooks);
    if (status == DisplayStatus::Ok) status = hsw_power_well_enable(io_, config_.power_hooks);
    if (status != DisplayStatus::Ok && at_load) [[unlikely]] (void)hsw_power_well_disable(io_, config_.power_hooks);
    return status;
  }
  if (!is_vlv_or_chv(p)) return DisplayStatus::Ok;
  const bool chv = p == Platform::Cherryview;
  DisplayStatus status = vlv_display_well_enable(io_, config_.power_hooks, config_.vga_ports, (rawclk_khz + 500) / 1000);
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  if (!chv) {
    status = vlv_dpio_common_enable(io_);
  } else {
    status = chv_phy_common_enable(io_, 0, *config_.chv_phy);
    if (status == DisplayStatus::Ok) {
      status = chv_phy_common_enable(io_, 1, *config_.chv_phy);
      if (status != DisplayStatus::Ok && at_load) [[unlikely]] (void)chv_phy_common_disable(io_, 0, *config_.chv_phy);
    }
  }
  if (status != DisplayStatus::Ok && at_load) [[unlikely]] (void)vlv_display_well_disable(io_, config_.power_hooks);
  return status;
}

void IntelDisplayLegacyEngine::power_down() {
  // Withdraws what power_up() requested (a failed load must leave the device as it found it, as far as the driver's requests go).
  const Platform p = io_.platform();
  if (is_ddi(p)) {
    (void)hsw_power_well_disable(io_, config_.power_hooks);
  } else if (p == Platform::Valleyview) {
    (void)vlv_dpio_common_disable(io_);
    (void)vlv_display_well_disable(io_, config_.power_hooks);
  } else if (p == Platform::Cherryview && config_.chv_phy != nullptr) {
    (void)chv_phy_common_disable(io_, 1, *config_.chv_phy);
    (void)chv_phy_common_disable(io_, 0, *config_.chv_phy);
    (void)vlv_display_well_disable(io_, config_.power_hooks);
  }
}

DisplayStatus IntelDisplayLegacyEngine::change_cdclk(ArrayView<const PipeDemand> pipes) {
  if (!initialized_) [[unlikely]] return DisplayStatus::WrongState;
  const Platform p = io_.platform();
  if (p != Platform::Broadwell && !is_vlv_or_chv(p)) [[unlikely]] return DisplayStatus::WrongPlatform;
  const uint32_t limit = max_cdclk(io_.chip(), fuses_, clocks_.cdclk_khz);
  const Optional<CdclkChoice> choice = choose_cdclk(p, pipes, clocks_.vco_khz, limit);
  if (!choice.has_value()) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (choice->cdclk == clocks_.cdclk_khz) return DisplayStatus::Ok;
  const DisplayStatus status = set_cdclk(io_, choice.value(), clocks_.vco_khz);
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  clocks_.cdclk_khz = choice->cdclk;
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyEngine::read_clocks() {
  const Chip& chip = io_.chip();
  const Platform p = chip.platform;
  const Optional<CdclkState> cdclk = read_cdclk(chip, io_.mmio(), config_.pci, io_.sideband(), fuses_);
  if (!cdclk.has_value()) [[unlikely]] {
    if (is_vlv_or_chv(p)) return io_.sideband() ? DisplayStatus::SidebandFailed : DisplayStatus::NoSideband;
    if (is_gmch(p) && config_.pci == nullptr) return DisplayStatus::NotAvailable;
    return DisplayStatus::DeviceGone;
  }
  clocks_.cdclk_khz = cdclk->cdclk;
  clocks_.vco_khz = cdclk->vco;
  if (!is_vlv_or_chv(p)) {   // Valleyview/Cherryview read it before the power-up (power_up() needs it)
    clocks_.rawclk_khz = 0;
    if (has_raw_clock(p)) {
      const Optional<uint32_t> raw = read_raw_clock(chip, io_.mmio(), io_.sideband());
      if (!raw.has_value()) [[unlikely]] return DisplayStatus::DeviceGone;
      clocks_.rawclk_khz = raw.value();
    }
  }
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyEngine::program_reference_clocks() {
  switch (io_.chip().pch) {
    case Pch::IbexPeak:
    case Pch::CougarPoint: return program_dref_control(io_, config_.dref);
    case Pch::LynxPointH:
    case Pch::LynxPointLp: return lpt_update_pch_refclk(io_, config_.vga_present);
    case Pch::None: break;
  }
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyEngine::bring_up(bool at_load) {
  const Platform p = io_.platform();
  const bool vlv = is_vlv_or_chv(p);
  if (p == Platform::Cherryview && config_.chv_phy == nullptr) [[unlikely]] return DisplayStatus::InvalidArgument;
  // Valleyview/Cherryview: the raw clock comes from the CCK (outside the display well) and the well's initialisation needs it.
  if (vlv) {
    const Optional<uint32_t> raw = read_raw_clock(io_.chip(), io_.mmio(), io_.sideband());
    if (!raw.has_value()) [[unlikely]] return io_.sideband() ? DisplayStatus::SidebandFailed : DisplayStatus::NoSideband;
    clocks_.rawclk_khz = raw.value();
  }
  // Step 3.
  DisplayStatus status = power_up(at_load, clocks_.rawclk_khz);
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  // Step 4 (Valleyview/Cherryview: part of the display well initialisation of step 3).
  if (!vlv) status = apply_clock_gating(io_, config_.clock_gating);
  // Step 5 (the fuses first: the Haswell CDCLK limit is one).
  if (status == DisplayStatus::Ok) {
    fuses_ = read_fuses(io_.mmio(), io_.chip());
    status = read_clocks();
  }
  // Step 6.
  if (status == DisplayStatus::Ok) status = program_reference_clocks();
  // Step 7: after a loss, the sequencers get the delays and divider they had (unlocked first).
  if (status == DisplayStatus::Ok && !at_load) restore_panel_registers();
  // Step 8 (the Valleyview/Cherryview display well initialisation did it).
  if (status == DisplayStatus::Ok && !vlv) status = disable_vga_plane(io_, config_.vga_ports);
  if (status != DisplayStatus::Ok && at_load) [[unlikely]] power_down();
  return status;
}

DisplayStatus IntelDisplayLegacyEngine::initialize() {
  if (initialized_) [[unlikely]] return DisplayStatus::WrongState;
  const DisplayStatus status = bring_up(true);
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  initialized_ = true;
  return DisplayStatus::Ok;
}

// --- Section 15.7: the panel registers

void IntelDisplayLegacyEngine::save_panel_registers() {
  const Platform p = io_.platform();
  panel_.pps_count = pps_instances(p);
  for (uint8_t i = 0; i < panel_.pps_count; ++i) {
    PanelRegisters::Pps& pps = panel_.pps[i];
    pps.on_delays = io_.read(reg::kPpOnDelays, i);
    pps.off_delays = io_.read(reg::kPpOffDelays, i);
    pps.divisor = io_.read(reg::kPpDivisor, i);
  }
  panel_.backlight_count = backlight_save_list(p, panel_.backlight);
  for (uint8_t i = 0; i < panel_.backlight_count; ++i) {
    PanelRegisters::Backlight& b = panel_.backlight[i];
    b.value = io_.read(*b.r, b.index);
  }
  panel_.valid = true;
}

void IntelDisplayLegacyEngine::restore_panel_registers() {
  if (!panel_.valid) return;
  const bool ddi = is_ddi(io_.platform());
  for (uint8_t i = 0; i < panel_.pps_count; ++i) {
    // Section 7.1 step 7: unlock (PANEL_UNLOCK_REGS with the control bits as they are: power stays with the outputs' enable steps),
    // then the delays and the divider.
    const uint32_t control = io_.read(reg::kPpControl, i);
    io_.write(reg::kPpControl, pp_control_write_value(ddi, control), i);
    const PanelRegisters::Pps& pps = panel_.pps[i];
    io_.write(reg::kPpOnDelays, pps.on_delays, i);
    io_.write(reg::kPpOffDelays, pps.off_delays, i);
    io_.write(reg::kPpDivisor, pps.divisor, i);
  }
  for (uint8_t i = 0; i < panel_.backlight_count; ++i) {
    const PanelRegisters::Backlight& b = panel_.backlight[i];
    io_.write(*b.r, b.value & ~b.enable_bits, b.index);
  }
}

// --- Interrupts across a loss

void IntelDisplayLegacyEngine::record_interrupts() {
  irq_ = InterruptState{};
  DisplayInterrupts* irq = config_.interrupts;
  if (irq == nullptr) return;
  irq_.hotplug_pins = irq->hotplug_pins();
  for (uint8_t pipe = 0; pipe < irq->pipes() && pipe < kMaxPipes; ++pipe) irq_.pipe_events[pipe] = irq->enabled_pipe_events(pipe);
  irq_.valid = true;
}

DisplayStatus IntelDisplayLegacyEngine::restore_interrupts_before_pipes() {
  DisplayInterrupts* irq = config_.interrupts;
  if (irq == nullptr) return DisplayStatus::Ok;
  irq->install();
  if (!irq_.valid || irq_.hotplug_pins == 0) return DisplayStatus::Ok;
  return irq->set_hotplug_pins(irq_.hotplug_pins);
}

DisplayStatus IntelDisplayLegacyEngine::restore_pipe_events() {
  DisplayInterrupts* irq = config_.interrupts;
  if (irq == nullptr || !irq_.valid) return DisplayStatus::Ok;
  DisplayStatus first = DisplayStatus::Ok;
  for (uint8_t pipe = 0; pipe < irq->pipes() && pipe < kMaxPipes; ++pipe) {
    const uint32_t missing = irq_.pipe_events[pipe] & ~irq->enabled_pipe_events(pipe);
    if (missing != 0) note(first, irq->enable_pipe_events(pipe, missing));
  }
  irq_ = InterruptState{};
  return first;
}

DisplayStatus IntelDisplayLegacyEngine::come_back(ArrayView<const ArrayView<const Rgb16>> gamma) {
  // Section 7.1 steps 9 to 11 for what ran before: interrupts and hotplug, then the modes with their watermarks, then the events.
  DisplayStatus first = DisplayStatus::Ok;
  note(first, restore_interrupts_before_pipes());
  note(first, config_.pipes->resume_pipes(gamma));
  note(first, restore_pipe_events());
  return first;
}

// --- Section 15.7

DisplayStatus IntelDisplayLegacyEngine::suspend() {
  if (!initialized_ || suspended_ || config_.pipes == nullptr) [[unlikely]] return DisplayStatus::WrongState;
  record_interrupts();
  save_panel_registers();   // before the outputs' disable steps set the duty cycle to 0
  const DisplayStatus status = config_.pipes->suspend_pipes();
  if (config_.interrupts) config_.interrupts->uninstall();
  suspended_ = true;
  return status;
}

DisplayStatus IntelDisplayLegacyEngine::resume(ArrayView<const ArrayView<const Rgb16>> gamma) {
  if (!suspended_) [[unlikely]] return DisplayStatus::WrongState;
  const DisplayStatus status = bring_up(false);
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  suspended_ = false;
  return come_back(gamma);
}

// --- Sections 14.1 and 15.6

DisplayStatus IntelDisplayLegacyEngine::recover_after_reset(DisplayReset reset, ArrayView<const ArrayView<const Rgb16>> gamma,
                                                            bool* reinitialized) {
  if (reinitialized) *reinitialized = false;
  if (!initialized_ || suspended_ || config_.pipes == nullptr) [[unlikely]] return DisplayStatus::WrongState;
  if (reset == DisplayReset::Gt && !gt_reset_clobbers_display(io_.platform())) return DisplayStatus::Ok;
  if (reinitialized) *reinitialized = true;
  record_interrupts();
  DisplayStatus first = config_.pipes->forget_pipes();
  // From here the engine is in the state suspend() leaves: a bring-up failure can be retried with resume().
  suspended_ = true;
  const DisplayStatus status = bring_up(false);
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  suspended_ = false;
  note(first, come_back(gamma));
  return first;
}

}  // namespace hardware::intel_display_legacy
